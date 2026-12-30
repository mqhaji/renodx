/*
 * Copyright (C) 2026 Carlos Lopez
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_DLSS_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_DLSS_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../engine/frame_state.hpp"
#include "../engine/game_frame.hpp"
#include "../reconstruction/dlss/sdk/streamline/include/sl.h"
#include "../reconstruction/dlss/sdk/streamline/include/sl_dlss_g.h"
#include "../reconstruction/dlss/streamline.hpp"
#include "../reconstruction/fsr/runtime.hpp"
#include "../reconstruction/presented_scene.hpp"
#include "../rendering/d3d12_bridge.hpp"
#include "generation.hpp"
#include "reflex.hpp"

// NVIDIA DLSS Frame Generation through Streamline, which it shares with the
// DLSS upscaler (reconstruction/dlss/streamline.hpp). Streamline's swap chain
// shows the game's frames and the frames it generates between them. For each
// Present the mod tags the scene's depth and motion and the final image
// without the UI and gives the camera, under the number of the engine's frame
// that Present shows. Streamline's generator needs Reflex, which reflex.hpp
// runs. The call order follows the Streamline host on RenoDX's dev branch.
namespace mgsv::presentation::dlss {

using rendering::d3d12_bridge::Check;
namespace streamline = reconstruction::dlss::streamline;

// How many frames the settings ask for between two of the game's, read at
// each Present.
inline std::atomic<uint32_t> generated_frames = 1u;
// How the settings ask DLSS to generate them (on, Auto or Dynamic), read at
// each Present.
inline std::atomic<sl::DLSSGMode> generation_mode = sl::DLSSGMode::eOn;

struct Telemetry {
  std::atomic<bool> started = false;
  std::atomic<bool> on = false;
  std::atomic<uint32_t> mode = 0u;
  std::atomic<uint32_t> status = 0u;
  std::atomic<uint32_t> frames_requested = 0u;
  std::atomic<uint32_t> frames_presented = 0u;
  std::atomic<uint32_t> frames_max = 0u;
  std::atomic<bool> dynamic_supported = false;
  std::atomic<bool> vsync_supported = false;
  std::atomic<uint32_t> min_size = 0u;
};
inline Telemetry telemetry;
// Probe switch for visualizing only DLSS-G interpolated frames.
inline std::atomic<bool> show_only_interpolated = false;
// Non-blocking error record written from Streamline's Present worker callback.
inline std::atomic<HRESULT> last_api_error = S_OK;
inline std::atomic<uint32_t> api_error_count = 0u;
inline void OnApiError(const sl::APIError& error) {
  last_api_error.store(error.hres, std::memory_order_relaxed);
  api_error_count.fetch_add(1u, std::memory_order_relaxed);
}

// Frame generation for one swap chain. The caller serializes every call,
// Present on the swap chain included.
struct Generator {
  // What the last options call set.
  struct Options {
    bool on = false;
    sl::DLSSGMode mode = sl::DLSSGMode::eOn;
    bool retain = false;
    bool show_only_interpolated = false;
    uint32_t frames = 1u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t buffers = 0u;
    DXGI_FORMAT color = DXGI_FORMAT_UNKNOWN;
    uint32_t render_width = 0u;
    uint32_t render_height = 0u;
    DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT motion = DXGI_FORMAT_UNKNOWN;

    bool operator==(const Options&) const = default;
  };

  PFun_slDLSSGSetOptions* set_options = nullptr;
  PFun_slDLSSGGetState* get_state = nullptr;

  // Whether this generator holds Streamline.
  bool started = false;
  // Streamline's stand-ins for the device, the presentation queue and the
  // factory. Only the calls Streamline has to see go through them: the
  // creation of the queue and of the swap chain.
  Microsoft::WRL::ComPtr<ID3D12Device> device_proxy;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_proxy;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory_proxy;

  // Whether the swap chain's Present follows this frame's Frame call.
  bool presenting = false;
  // The engine's frame whose tags Streamline holds; 0 for none.
  uint32_t tagged = 0u;
  // Last frame for which common constants were sent to viewport 0.
  uint32_t last_constants_frame = 0u;
  History history;
  Options options;
  bool options_set = false;
  bool capabilities_queried = false;
  // The most frames the GPU and driver generate between two of the game's; 0
  // until Streamline has said.
  uint32_t frames_limit = 0u;
  // Whether the GPU and driver run Dynamic Multi Frame Generation; false until
  // Streamline has said.
  bool dynamic_supported = false;
  // The smallest width or height NVIDIA generates frames for; 0 until
  // Streamline has said.
  uint32_t min_size = 0u;
  // Last API error count already logged.
  uint32_t logged_api_errors = 0u;
  // How often generation turned on or off.
  uint32_t changes = 0u;
  // Streamline found the swap chain too small; until it is resized.
  bool too_small = false;
  // Presents in a row with another status than OK.
  uint32_t failing_presents = 0u;
  // The game's presents with generation on, and the frames Streamline showed
  // for them, counted until the log has the result.
  uint32_t counted_presents = 0u;
  uint32_t counted_frames = 0u;

  Generator() = default;
  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;

  // Loads and starts Streamline on the device and creates the queue the swap
  // chain will present on through it. Returns the queue itself, not
  // Streamline's stand-in. Throws when the DLLs are missing or Streamline or
  // the GPU refuses, with the menu's note set when the player can act on it.
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> CreateQueue(ID3D12Device* device, const D3D12_COMMAND_QUEUE_DESC& description) {
    streamline::Acquire(device, true);
    started = true;
    if (const sl::Result supported = streamline::IsSupported(sl::kFeatureDLSS_G); supported != sl::Result::eOk) {
      switch (supported) {
        case sl::Result::eErrorOSDisabledHWS:
          unavailable_reason.store("DLSS Frame Generation needs hardware-accelerated GPU scheduling. Turn it on in Windows' graphics settings, then restart Windows.", std::memory_order_release);
          break;
        case sl::Result::eErrorOSOutOfDate:
          unavailable_reason.store("DLSS Frame Generation needs a newer version of Windows.", std::memory_order_release);
          break;
        case sl::Result::eErrorDriverOutOfDate:
          unavailable_reason.store("DLSS Frame Generation needs a newer NVIDIA driver.", std::memory_order_release);
          break;
        case sl::Result::eErrorNoSupportedAdapterFound:
        case sl::Result::eErrorAdapterNotSupported:
          unavailable_reason.store("This GPU does not run DLSS Frame Generation.", std::memory_order_release);
          break;
        default:
          break;
      }
      streamline::Check(supported, "Streamline's check that the GPU runs DLSS Frame Generation");
    }
    streamline::FindFeatureFunction(&set_options, sl::kFeatureDLSS_G, "slDLSSGSetOptions");
    streamline::FindFeatureFunction(&get_state, sl::kFeatureDLSS_G, "slDLSSGGetState");
    reflex::UseStreamline();

    // An upgrade puts Streamline's object in place of the one given and leaves
    // the caller holding it.
    void* upgraded = device;
    streamline::Check(streamline::host.upgrade_interface(&upgraded), "Upgrade the D3D12 device for Streamline");
    if (upgraded == device) throw std::runtime_error("Streamline gave no stand-in for the D3D12 device");
    device_proxy.Attach(static_cast<ID3D12Device*>(upgraded));
    Check(device_proxy->CreateCommandQueue(&description, IID_PPV_ARGS(&queue_proxy)), "Create the presentation queue through Streamline");
    void* native = nullptr;
    streamline::Check(streamline::host.get_native_interface(queue_proxy.Get(), &native), "Get the presentation queue from Streamline");
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    queue.Attach(static_cast<ID3D12CommandQueue*>(native));
    return queue;
  }

  // Creates Streamline's swap chain on the window, presenting on the queue
  // from CreateQueue. Throws when Streamline or DXGI refuses.
  Microsoft::WRL::ComPtr<IDXGISwapChain4> CreateSwapChain(IDXGIFactory2* factory, HWND window, const DXGI_SWAP_CHAIN_DESC1& output) {
    void* upgraded = factory;
    streamline::Check(streamline::host.upgrade_interface(&upgraded), "Upgrade the DXGI factory for Streamline");
    if (upgraded == factory) throw std::runtime_error("Streamline gave no stand-in for the DXGI factory");
    factory_proxy.Attach(static_cast<IDXGIFactory2*>(upgraded));
    Microsoft::WRL::ComPtr<IDXGISwapChain1> created;
    Check(factory_proxy->CreateSwapChainForHwnd(queue_proxy.Get(), window, &output, nullptr, nullptr, &created), "Create Streamline's swap chain");
    Microsoft::WRL::ComPtr<IDXGISwapChain4> swap_chain;
    Check(created.As(&swap_chain), "Query Streamline's swap chain");
    return swap_chain;
  }

  // Takes this frame's tags back, so Streamline releases the textures.
  sl::Result Withdraw() {
    const uint32_t frame = std::exchange(tagged, 0u);
    if (frame == 0u) return sl::Result::eOk;
    const std::array<sl::ResourceTag, 5> tags = {
        sl::ResourceTag(nullptr, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent),
    };
    return streamline::host.set_tag_for_frame(streamline::Frame(frame), sl::ViewportHandle(0u), tags.data(), static_cast<uint32_t>(tags.size()), nullptr);
  }

  // Applies the options when they differ from the last ones set. Streamline
  // acts on them at the next Present.
  void SetOptions(const Options& wanted) {
    if (options_set && wanted == options) return;
    sl::DLSSGOptions dlss_g_options;
    dlss_g_options.mode = (wanted.on ? wanted.mode : sl::DLSSGMode::eOff);
    dlss_g_options.numFramesToGenerate = wanted.frames;
    if (wanted.retain) {
      dlss_g_options.flags |= sl::DLSSGFlags::eRetainResourcesWhenOff;
    }
    if (wanted.show_only_interpolated) {
      dlss_g_options.flags |= sl::DLSSGFlags::eShowOnlyInterpolatedFrame;
    }
    dlss_g_options.numBackBuffers = wanted.buffers;
    dlss_g_options.mvecDepthWidth = wanted.render_width;
    dlss_g_options.mvecDepthHeight = wanted.render_height;
    dlss_g_options.colorWidth = wanted.width;
    dlss_g_options.colorHeight = wanted.height;
    dlss_g_options.colorBufferFormat = static_cast<uint32_t>(wanted.color);
    dlss_g_options.mvecBufferFormat = static_cast<uint32_t>(wanted.motion);
    dlss_g_options.depthBufferFormat = static_cast<uint32_t>(wanted.depth);
    dlss_g_options.hudLessBufferFormat = static_cast<uint32_t>(wanted.color);
    dlss_g_options.uiBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
    dlss_g_options.onErrorCallback = OnApiError;
    dlss_g_options.enableUserInterfaceRecomposition = sl::Boolean::eTrue;
    streamline::Check(set_options(sl::ViewportHandle(0u), dlss_g_options), "Set DLSS Frame Generation's options");
    options = wanted;
    options_set = true;
    telemetry.on.store(wanted.on, std::memory_order_relaxed);
    telemetry.mode.store(static_cast<uint32_t>(dlss_g_options.mode), std::memory_order_relaxed);
    telemetry.frames_requested.store(wanted.frames, std::memory_order_relaxed);
  }

  // The frames are still shown; generation ends.
  void Fail(const std::exception& error) {
    unavailable_reason.store(STOPPED, std::memory_order_release);
    showing.store(false, std::memory_order_relaxed);
    presented_frames.store(1u, std::memory_order_relaxed);
    telemetry.on.store(false, std::memory_order_relaxed);
    telemetry.frames_presented.store(0u, std::memory_order_relaxed);
    reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: DLSS frame generation failed and is off until the game restarts: ") + error.what()).c_str());
    static_cast<void>(set_options(sl::ViewportHandle(0u), sl::DLSSGOptions()));
    options_set = false;
    static_cast<void>(Withdraw());
    presenting = false;
  }

  // Runs at each Present of the game, before the swap chain's. Tells
  // Streamline whether the frame takes part in generation: it does when a
  // scene came with it. `frame` is the snapshotted engine frame ID. `hud_less`
  // is the frame without the UI and `ui` the UI as Streamline blends it; they
  // and the scene's textures are in the COMMON state.
  void Frame(IDXGISwapChain4* swap_chain, uint32_t frame, const std::optional<reconstruction::PresentedScene>& scene, ID3D12Resource* hud_less, ID3D12Resource* ui) {
    if (!started || unavailable_reason.load(std::memory_order_relaxed) != nullptr) return;
    ++history.frame;
    const bool wanted = generate.load(std::memory_order_relaxed);
    if (frame == 0u) return;
    try {
      // Populate device capabilities before Frame 1's SetOptions so MFG
      // multiplier and Dynamic mode are set correctly on the first frame.
      if (!capabilities_queried) {
        sl::DLSSGState state;
        if (get_state(sl::ViewportHandle(0u), state, nullptr) == sl::Result::eOk) {
          frames_limit = state.numFramesToGenerateMax;
          dynamic_supported = (state.bIsDynamicMFGSupported == sl::Boolean::eTrue);
          min_size = state.minWidthOrHeight;
          telemetry.frames_max.store(frames_limit, std::memory_order_relaxed);
          telemetry.dynamic_supported.store(dynamic_supported, std::memory_order_relaxed);
          telemetry.vsync_supported.store(state.bIsVsyncSupportAvailable == sl::Boolean::eTrue, std::memory_order_relaxed);
          telemetry.min_size.store(min_size, std::memory_order_relaxed);
          capabilities_queried = true;
        }
      }
      DXGI_SWAP_CHAIN_DESC1 output;
      Check(swap_chain->GetDesc1(&output), "Get Streamline's swap chain's description");
      const auto engine_state = engine::frame_state::Get();
      const bool inactive_state = engine_state.valid && (engine_state.loading || engine_state.faded_out);
      // A frame without a scene (a replayed list, a loading screen), loading
      // or held-black fade, one that started before Reflex ran, or a window
      // below NVIDIA's minimum size pauses generation and keeps its memory;
      // the setting turned off frees it.
      const bool on = wanted && !inactive_state && reflex::RanFor(frame) && scene.has_value() && hud_less != nullptr && ui != nullptr && std::min(output.Width, output.Height) >= min_size && !too_small;
      Options next = options;
      next.on = on;
      // Streamline refuses Dynamic where the GPU or driver lacks it; NVIDIA's
      // guide offers Auto there instead.
      next.mode = generation_mode.load(std::memory_order_relaxed);
      if (next.mode == sl::DLSSGMode::eDynamic && !dynamic_supported) next.mode = sl::DLSSGMode::eAuto;
      next.retain = wanted;
      next.show_only_interpolated = show_only_interpolated.load(std::memory_order_relaxed);
      next.frames = std::clamp(generated_frames.load(std::memory_order_relaxed), 1u, std::max(frames_limit, 1u));
      telemetry.started.store(started, std::memory_order_relaxed);
      next.width = output.Width;
      next.height = output.Height;
      next.buffers = output.BufferCount;
      next.color = output.Format;
      // The back buffer's tag carries no texture, only the part of it frames
      // are generated in; Streamline warns at a Present that comes without it.
      const sl::Extent display = {.width = output.Width, .height = output.Height};
      const sl::ResourceTag back_buffer(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &display);
      tagged = frame;
      streamline::Check(streamline::host.set_tag_for_frame(streamline::Frame(frame), sl::ViewportHandle(0u), &back_buffer, 1u, nullptr), "Tag the back buffer's extent for Streamline");
      if (on) {
        const auto& camera = scene->camera;
        const auto step = history.Advance(camera);
        if (frame != last_constants_frame) {
          streamline::Check(streamline::host.set_constants(streamline::MakeConstants(camera, scene->width, scene->height, step.restart != nullptr), streamline::Frame(frame), sl::ViewportHandle(0u)), "Give Streamline the camera");
          last_constants_frame = frame;
        }

        // Streamline reads the tagged textures inside the swap chain's Present
        // and keeps the presentation queue waiting until it has.
        sl::Resource depth(sl::ResourceType::eTex2d, scene->depth.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
        sl::Resource motion(sl::ResourceType::eTex2d, scene->motion.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
        sl::Resource image(sl::ResourceType::eTex2d, hud_less, static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
        sl::Resource ui_image(sl::ResourceType::eTex2d, ui, static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON));
        const sl::Extent render = {.width = scene->width, .height = scene->height};
        const std::array<sl::ResourceTag, 4> tags = {
            sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &render),
            sl::ResourceTag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &render),
            sl::ResourceTag(&image, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &display),
            sl::ResourceTag(&ui_image, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent, &display),
        };
        streamline::Check(streamline::host.set_tag_for_frame(streamline::Frame(frame), sl::ViewportHandle(0u), tags.data(), static_cast<uint32_t>(tags.size()), nullptr), "Tag the frame's textures for Streamline");
        next.render_width = scene->width;
        next.render_height = scene->height;
        next.depth = scene->depth->GetDesc().Format;
        next.motion = scene->motion->GetDesc().Format;
      }
      const bool was_on = options_set && options.on;
      SetOptions(next);
      // The log shows how a session starts, not every change.
      if (was_on != on && ++changes <= 16u) {
        reshade::log::message(reshade::log::level::info,
                              (std::string("MgsvPresent: frame generation ") + (on ? "on" : "off") + " at frame " + std::to_string(history.frame)
                               + (changes == 16u ? "; later changes are not logged." : "."))
                                  .c_str());
        counted_presents = 0u;
        counted_frames = 0u;
      }
      presenting = true;
    } catch (const std::exception& error) {
      Fail(error);
    }
  }

  // Runs after the swap chain's Present returned, before the queue's signal
  // that lets D3D11 draw into the tagged textures again.
  void Presented(ID3D12CommandQueue* queue) {
    if (!std::exchange(presenting, false)) return;
    try {
      sl::DLSSGState state;
      streamline::Check(get_state(sl::ViewportHandle(0u), state, nullptr), "Get DLSS Frame Generation's state");
      // The header asks for this wait before another queue changes the tagged
      // textures; the D3D11 device waits for this queue.
      if (auto* fence = static_cast<ID3D12Fence*>(state.inputsProcessingCompletionFence); fence != nullptr) {
        Check(queue->Wait(fence, state.lastPresentInputsProcessingCompletionFenceValue), "Wait for DLSS Frame Generation's inputs");
      }
      streamline::Check(Withdraw(), "Withdraw the frame's tags from Streamline");
      frames_limit = state.numFramesToGenerateMax;
      dynamic_supported = (state.bIsDynamicMFGSupported == sl::Boolean::eTrue);
      min_size = state.minWidthOrHeight;
      telemetry.status.store(static_cast<uint32_t>(state.status), std::memory_order_relaxed);
      telemetry.frames_presented.store(state.numFramesActuallyPresented, std::memory_order_relaxed);
      telemetry.frames_max.store(state.numFramesToGenerateMax, std::memory_order_relaxed);
      telemetry.dynamic_supported.store(dynamic_supported, std::memory_order_relaxed);
      telemetry.vsync_supported.store(state.bIsVsyncSupportAvailable == sl::Boolean::eTrue, std::memory_order_relaxed);
      telemetry.min_size.store(min_size, std::memory_order_relaxed);
      // Auto and Dynamic can show the game's frame alone.
      const uint32_t total_frames = (options.on && state.numFramesActuallyPresented > 1u) ? state.numFramesActuallyPresented : 1u;
      showing.store(total_frames > 1u, std::memory_order_relaxed);
      presented_frames.store(total_frames, std::memory_order_relaxed);
      // NVIDIA's guide asks to turn generation off at any status but OK. A
      // swap chain too small pauses it until a resize. Another status can
      // last a frame or two after Reflex or generation changes; one that
      // lasts a second stops generation for the session.
      if (options.on && (state.status & sl::DLSSGStatus::eFailResolutionTooLow)) {
        too_small = true;
        reshade::log::message(reshade::log::level::warning, "MgsvPresent: DLSS Frame Generation found the window too small; generation pauses until it is resized.");
      } else if (options.on && state.status != sl::DLSSGStatus::eOk) {
        const std::string status = "Streamline reports status " + std::to_string(static_cast<uint32_t>(state.status))
                                   + " (2: Reflex not detected, 4: HDR format not supported, 8: invalid constants, 16: GetCurrentBackBufferIndex not called)";
        if (++failing_presents == 1u) {
          reshade::log::message(reshade::log::level::warning, ("MgsvPresent: " + status).c_str());
        }
        if (failing_presents >= 60u) throw std::runtime_error(status);
      } else {
        failing_presents = 0u;
      }
      if (const uint32_t errors = api_error_count.load(std::memory_order_relaxed); errors != logged_api_errors) {
        logged_api_errors = errors;
        reshade::log::message(reshade::log::level::warning, ("MgsvPresent: Streamline async Present API error HRESULT " + std::to_string(last_api_error.load(std::memory_order_relaxed))).c_str());
      }
      // A Present that succeeds does not show that frames are generated; the
      // count of shown frames does.
      if (options.on && counted_presents < 120u) {
        counted_frames += state.numFramesActuallyPresented;
        if (++counted_presents == 120u) {
          reshade::log::message(reshade::log::level::info, ("MgsvPresent: DLSS showed " + std::to_string(counted_frames) + " frames for 120 of the game's.").c_str());
        }
      }
    } catch (const std::exception& error) {
      Fail(error);
    }
  }

  // Turns generation off and takes the tags back, before the swap chain is
  // resized or released. The next frame with a scene turns it on again.
  void Stop() {
    presenting = false;
    too_small = false;
    failing_presents = 0u;
    showing.store(false, std::memory_order_relaxed);
    presented_frames.store(1u, std::memory_order_relaxed);
    history.prepared = false;
    last_constants_frame = 0u;
    if (!started || !options_set) return;
    try {
      streamline::Check(Withdraw(), "Withdraw the frame's tags from Streamline");
      Options off = options;
      off.on = false;
      off.retain = false;
      SetOptions(off);
    } catch (const std::exception& error) {
      Fail(error);
    }
  }

  // After the last reference to the swap chain is released, and before the
  // device is.
  void Shutdown() {
    if (!std::exchange(started, false)) return;
    showing.store(false, std::memory_order_relaxed);
    presented_frames.store(1u, std::memory_order_relaxed);
    telemetry.started.store(false, std::memory_order_relaxed);
    telemetry.on.store(false, std::memory_order_relaxed);
    telemetry.frames_presented.store(0u, std::memory_order_relaxed);
    reflex::Stop();
    streamline::Release(true);
    factory_proxy.Reset();
    queue_proxy.Reset();
    device_proxy.Reset();
  }
};

}  // namespace mgsv::presentation::dlss

#endif  // RENODX_GAMES_MGSV_PRESENTATION_DLSS_HPP_
