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
#include <cstring>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../reconstruction/camera_state.hpp"
#include "../reconstruction/dlss/runtime.hpp"
#include "../reconstruction/fsr/runtime.hpp"
#include "../rendering/d3d12_bridge.hpp"
#include "generation.hpp"
#include "scene.hpp"
#include "sdk/streamline/include/sl.h"
#include "sdk/streamline/include/sl_dlss_g.h"
#include "sdk/streamline/include/sl_pcl.h"
#include "sdk/streamline/include/sl_reflex.h"

static_assert(SL_VERSION_MAJOR == 2 && SL_VERSION_MINOR == 14 && SL_VERSION_PATCH == 16);

// NVIDIA DLSS Frame Generation through NVIDIA's Streamline DLLs beside
// mgsvtpp.exe. Streamline's swap chain shows the game's frames and the frames
// it generates between them. For each Present the mod tags the scene's depth
// and motion and the final image without the UI, gives the camera, and marks
// the frame's stages for Reflex, which Streamline's generator requires; Reflex
// then also holds the game back before each frame so less time passes between
// input and display. The call order follows the Streamline host on RenoDX's
// dev branch.
namespace mgsv::presentation::dlss {

using rendering::d3d12_bridge::Check;

// How many frames the settings ask for between two of the game's, read at
// each Present.
inline std::atomic<uint32_t> generated_frames = 1u;

inline void CheckStreamline(sl::Result result, const char* operation) {
  if (result != sl::Result::eOk) throw std::runtime_error(std::string(operation) + " failed with Streamline result " + std::to_string(static_cast<int>(result)));
}

// Streamline's warnings and errors go to ReShade's log, each text once.
// Streamline can call from one of its threads.
inline void OnMessage(sl::LogType type, const char* message) {
  if (type == sl::LogType::eInfo || message == nullptr) return;
  try {
    // A line starts with its time, "[streamline]" and its level; the rest is
    // the same each time the message repeats.
    const char* text = message;
    while (*text == '[') {
      const char* end = std::strchr(text, ']');
      if (end == nullptr) break;
      text = end + 1;
    }
    std::string line(text);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
      line.pop_back();
    }
    static std::shared_mutex mutex;
    static std::set<std::string> seen;
    {
      const std::unique_lock lock(mutex);
      if (seen.size() >= 64u || !seen.insert(line).second) return;
    }
    reshade::log::message(type == sl::LogType::eError ? reshade::log::level::error : reshade::log::level::warning, ("MgsvPresent: Streamline: " + line).c_str());
  } catch (...) {
    return;  // Never unwind an allocation failure through Streamline.
  }
}

// Streamline for one swap chain. The caller serializes every call, Present on
// the swap chain included. sl.interposer.dll is never unloaded.
struct Generator {
  // What the last options call set.
  struct Options {
    bool on = false;
    bool retain = false;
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

  HMODULE module = nullptr;
  PFun_slInit* init = nullptr;
  PFun_slShutdown* shutdown = nullptr;
  PFun_slSetD3DDevice* set_device = nullptr;
  PFun_slUpgradeInterface* upgrade_interface = nullptr;
  PFun_slGetNativeInterface* get_native_interface = nullptr;
  PFun_slIsFeatureSupported* is_feature_supported = nullptr;
  PFun_slGetFeatureFunction* get_feature_function = nullptr;
  PFun_slGetNewFrameToken* get_new_frame_token = nullptr;
  PFun_slSetConstants* set_constants = nullptr;
  PFun_slSetTagForFrame* set_tag_for_frame = nullptr;
  PFun_slDLSSGSetOptions* set_options = nullptr;
  PFun_slDLSSGGetState* get_state = nullptr;
  PFun_slReflexSetOptions* set_reflex_options = nullptr;
  PFun_slReflexSleep* reflex_sleep = nullptr;
  PFun_slPCLSetMarker* set_marker = nullptr;

  // The plugin folder's path, kept for as long as Streamline may read it.
  std::filesystem::path directory;
  const wchar_t* plugin_directory = nullptr;
  // Set from slInit to slShutdown.
  bool started = false;
  // Streamline's stand-ins for the device, the presentation queue and the
  // factory. Only the calls Streamline has to see go through them: the
  // creation of the queue and of the swap chain.
  Microsoft::WRL::ComPtr<ID3D12Device> device_proxy;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_proxy;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory_proxy;

  // The frame being rendered, from the end of the Present before it; its
  // number is the count of the game's presents in `history`.
  sl::FrameToken* token = nullptr;
  // Which of the frame's stages have been marked.
  bool simulating = false;
  bool presenting = false;
  // Whether Streamline holds this frame's tags.
  bool tagged = false;
  History history;
  Options options;
  bool options_set = false;
  bool reflex = false;
  bool reflex_set = false;
  // The most frames the GPU and driver generate between two of the game's; 0
  // until Streamline has said.
  uint32_t frames_limit = 0u;
  // The smallest width or height NVIDIA generates frames for; 0 until
  // Streamline has said.
  uint32_t min_size = 0u;
  // How often generation turned on or off, and the statuses other than OK
  // already logged.
  uint32_t changes = 0u;
  uint32_t reported_statuses = 0u;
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
    directory = reconstruction::fsr::GetDllDirectory();
    plugin_directory = directory.c_str();
    if (module == nullptr) {
      module = LoadLibraryExW((directory / L"sl.interposer.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (module == nullptr) throw std::runtime_error("sl.interposer.dll could not be loaded");
    const auto find = [this](auto** function, const char* name) {
      *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(GetProcAddress(module, name));
      if (*function == nullptr) throw std::runtime_error(std::string("sl.interposer.dll has no ") + name);
    };
    find(&init, "slInit");
    find(&shutdown, "slShutdown");
    find(&set_device, "slSetD3DDevice");
    find(&upgrade_interface, "slUpgradeInterface");
    find(&get_native_interface, "slGetNativeInterface");
    find(&is_feature_supported, "slIsFeatureSupported");
    find(&get_feature_function, "slGetFeatureFunction");
    find(&get_new_frame_token, "slGetNewFrameToken");
    find(&set_constants, "slSetConstants");
    find(&set_tag_for_frame, "slSetTagForFrame");

    static constexpr std::array<sl::Feature, 3> FEATURES = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    sl::Preferences preferences;
    preferences.pathsToPlugins = &plugin_directory;
    preferences.numPathsToPlugins = 1u;
    preferences.logMessageCallback = OnMessage;
    // The host upgrades the interfaces Streamline has to see, tags resources
    // for a frame, and takes no plugin updates from NVIDIA's servers.
    preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    preferences.featuresToLoad = FEATURES.data();
    preferences.numFeaturesToLoad = static_cast<uint32_t>(FEATURES.size());
    preferences.engine = sl::EngineType::eCustom;
    // The names NGX already knows the mod's DLSS upscaler by.
    preferences.engineVersion = reconstruction::dlss::ENGINE_VERSION;
    preferences.projectId = reconstruction::dlss::PROJECT_ID;
    preferences.renderAPI = sl::RenderAPI::eD3D12;
    CheckStreamline(init(preferences, sl::kSDKVersion), "Start Streamline");
    started = true;
    CheckStreamline(set_device(device), "Give Streamline the D3D12 device");

    LUID adapter_id = device->GetAdapterLuid();
    sl::AdapterInfo adapter;
    adapter.deviceLUID = reinterpret_cast<uint8_t*>(&adapter_id);
    adapter.deviceLUIDSizeInBytes = sizeof(adapter_id);
    if (const sl::Result supported = is_feature_supported(sl::kFeatureDLSS_G, adapter); supported != sl::Result::eOk) {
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
      CheckStreamline(supported, "Streamline's check that the GPU runs DLSS Frame Generation");
    }
    const auto find_feature = [this](auto** function, sl::Feature feature, const char* name) {
      void* found = nullptr;
      CheckStreamline(get_feature_function(feature, name, found), name);
      *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(found);
      if (*function == nullptr) throw std::runtime_error(std::string("Streamline has no ") + name);
    };
    find_feature(&set_options, sl::kFeatureDLSS_G, "slDLSSGSetOptions");
    find_feature(&get_state, sl::kFeatureDLSS_G, "slDLSSGGetState");
    find_feature(&set_reflex_options, sl::kFeatureReflex, "slReflexSetOptions");
    find_feature(&reflex_sleep, sl::kFeatureReflex, "slReflexSleep");
    find_feature(&set_marker, sl::kFeaturePCL, "slPCLSetMarker");

    // An upgrade puts Streamline's object in place of the one given and leaves
    // the caller holding it.
    void* upgraded = device;
    CheckStreamline(upgrade_interface(&upgraded), "Upgrade the D3D12 device for Streamline");
    if (upgraded == device) throw std::runtime_error("Streamline gave no stand-in for the D3D12 device");
    device_proxy.Attach(static_cast<ID3D12Device*>(upgraded));
    Check(device_proxy->CreateCommandQueue(&description, IID_PPV_ARGS(&queue_proxy)), "Create the presentation queue through Streamline");
    void* native = nullptr;
    CheckStreamline(get_native_interface(queue_proxy.Get(), &native), "Get the presentation queue from Streamline");
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    queue.Attach(static_cast<ID3D12CommandQueue*>(native));
    return queue;
  }

  // Creates Streamline's swap chain on the window, presenting on the queue
  // from CreateQueue. Throws when Streamline or DXGI refuses.
  Microsoft::WRL::ComPtr<IDXGISwapChain4> CreateSwapChain(IDXGIFactory2* factory, HWND window, const DXGI_SWAP_CHAIN_DESC1& output) {
    void* upgraded = factory;
    CheckStreamline(upgrade_interface(&upgraded), "Upgrade the DXGI factory for Streamline");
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
    if (!std::exchange(tagged, false) || token == nullptr) return sl::Result::eOk;
    const std::array<sl::ResourceTag, 5> tags = {
        sl::ResourceTag(nullptr, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent),
    };
    return set_tag_for_frame(*token, sl::ViewportHandle(0u), tags.data(), static_cast<uint32_t>(tags.size()), nullptr);
  }

  // Applies the options when they differ from the last ones set. Streamline
  // acts on them at the next Present.
  void SetOptions(const Options& wanted) {
    if (options_set && wanted == options) return;
    sl::DLSSGOptions streamline;
    streamline.mode = (wanted.on ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff);
    streamline.numFramesToGenerate = wanted.frames;
    if (wanted.retain) {
      streamline.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    }
    streamline.numBackBuffers = wanted.buffers;
    streamline.mvecDepthWidth = wanted.render_width;
    streamline.mvecDepthHeight = wanted.render_height;
    streamline.colorWidth = wanted.width;
    streamline.colorHeight = wanted.height;
    streamline.colorBufferFormat = static_cast<uint32_t>(wanted.color);
    streamline.mvecBufferFormat = static_cast<uint32_t>(wanted.motion);
    streamline.depthBufferFormat = static_cast<uint32_t>(wanted.depth);
    streamline.hudLessBufferFormat = static_cast<uint32_t>(wanted.color);
    streamline.uiBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
    streamline.enableUserInterfaceRecomposition = sl::Boolean::eTrue;
    CheckStreamline(set_options(sl::ViewportHandle(0u), streamline), "Set DLSS Frame Generation's options");
    options = wanted;
    options_set = true;
  }

  // The frames are still shown. Generation ends, and Reflex with it: nothing
  // marks the frames from here on.
  void Fail(const std::exception& error) {
    unavailable_reason.store(STOPPED, std::memory_order_release);
    reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: DLSS frame generation failed and is off until the game restarts: ") + error.what()).c_str());
    static_cast<void>(set_options(sl::ViewportHandle(0u), sl::DLSSGOptions()));
    options_set = false;
    static_cast<void>(set_reflex_options(sl::ReflexOptions()));
    static_cast<void>(Withdraw());
    presenting = false;
  }

  // Runs at each Present of the game, before the swap chain's. Marks the end
  // of the frame's rendering and tells Streamline whether the frame takes part
  // in generation: it does when a scene came with it. `hud_less` is the frame
  // without the UI and `ui` the UI as Streamline blends it; they and the
  // scene's textures are in the COMMON state.
  void Frame(IDXGISwapChain4* swap_chain, const std::optional<Scene>& scene, ID3D12Resource* hud_less, ID3D12Resource* ui) {
    if (!started || unavailable_reason.load(std::memory_order_relaxed) != nullptr) return;
    ++history.frame;
    const bool wanted = generate.load(std::memory_order_relaxed);
    try {
      if (token == nullptr) {
        NextFrame(history.frame);
      }
      const auto mark = [this](sl::PCLMarker marker) { CheckStreamline(set_marker(marker, *token), "Mark a frame's stage for Streamline"); };
      if (std::exchange(simulating, false)) {
        mark(sl::PCLMarker::eSimulationEnd);
      }
      mark(sl::PCLMarker::eRenderSubmitStart);
      // Streamline's generator does not run without Reflex.
      if (!reflex_set || reflex != wanted) {
        sl::ReflexOptions reflex_options;
        reflex_options.mode = (wanted ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff);
        CheckStreamline(set_reflex_options(reflex_options), "Set Reflex's options");
        reflex = wanted;
        reflex_set = true;
      }
      DXGI_SWAP_CHAIN_DESC1 output;
      Check(swap_chain->GetDesc1(&output), "Get Streamline's swap chain's description");
      // A frame without a scene (a replayed list, a loading screen) or a window
      // below NVIDIA's minimum size pauses generation and keeps its memory; the
      // setting turned off frees it.
      const bool on = wanted && scene.has_value() && hud_less != nullptr && ui != nullptr && std::min(output.Width, output.Height) >= min_size;
      Options next = options;
      next.on = on;
      next.retain = wanted;
      next.frames = std::clamp(generated_frames.load(std::memory_order_relaxed), 1u, std::max(frames_limit, 1u));
      next.width = output.Width;
      next.height = output.Height;
      next.buffers = output.BufferCount;
      next.color = output.Format;
      // The back buffer's tag carries no texture, only the part of it frames
      // are generated in; Streamline warns at a Present that comes without it.
      const sl::Extent display = {.width = output.Width, .height = output.Height};
      const sl::ResourceTag back_buffer(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &display);
      tagged = true;
      CheckStreamline(set_tag_for_frame(*token, sl::ViewportHandle(0u), &back_buffer, 1u, nullptr), "Tag the back buffer's extent for Streamline");
      if (on) {
        const auto& camera = scene->camera;
        const auto lens = reconstruction::fsr::GetLens(camera);
        const auto step = history.Advance(camera, lens.vertical_fov);
        // Streamline multiplies a row vector by a matrix stored row by row;
        // the mod's matrices multiply a column vector, so each is transposed.
        const auto transposed = [](const reconstruction::camera_state::Matrix4d& matrix) {
          sl::float4x4 result;
          for (uint32_t row = 0u; row < 4u; ++row) {
            result.setRow(row, sl::float4(static_cast<float>(matrix.m[0][row]), static_cast<float>(matrix.m[1][row]), static_cast<float>(matrix.m[2][row]), static_cast<float>(matrix.m[3][row])));
          }
          return result;
        };
        reconstruction::camera_state::Matrix4d identity;
        reconstruction::camera_state::Matrix4d clip_to_previous;
        for (uint32_t row = 0u; row < 4u; ++row) {
          identity.m[row][row] = 1.;
          for (uint32_t column = 0u; column < 4u; ++column) {
            clip_to_previous.m[row][column] = static_cast<double>(camera.current_to_previous_clip[(row * 4u) + column]);
          }
        }
        const auto view_to_clip = reconstruction::camera_state::LoadColumnMajorMatrix(camera.projection.data());
        reconstruction::camera_state::Matrix4d clip_to_view;
        reconstruction::camera_state::Matrix4d previous_to_clip;
        if (!reconstruction::camera_state::Invert(view_to_clip, clip_to_view)) throw std::runtime_error("the camera's projection has no inverse");
        // Without a camera before this one the record holds no matrix.
        const bool reprojects = camera.camera_reprojection_valid && reconstruction::camera_state::Invert(clip_to_previous, previous_to_clip);
        sl::Constants constants;
        constants.cameraViewToClip = transposed(view_to_clip);
        constants.clipToCameraView = transposed(clip_to_view);
        constants.clipToLensClip = transposed(identity);
        constants.clipToPrevClip = transposed(reprojects ? clip_to_previous : identity);
        constants.prevClipToClip = transposed(reprojects ? previous_to_clip : identity);
        // Jitter in render pixels; the motion is in UV units, without jitter.
        constants.jitterOffset = sl::float2(camera.jitter_uv_x * static_cast<float>(scene->width), camera.jitter_uv_y * static_cast<float>(scene->height));
        constants.mvecScale = sl::float2(1.f, 1.f);
        constants.cameraPinholeOffset = sl::float2(0.f, 0.f);
        constants.cameraPos = sl::float3(step.position[0], step.position[1], step.position[2]);
        constants.cameraUp = sl::float3(step.up[0], step.up[1], step.up[2]);
        constants.cameraRight = sl::float3(step.right[0], step.right[1], step.right[2]);
        constants.cameraFwd = sl::float3(step.forward[0], step.forward[1], step.forward[2]);
        constants.cameraNear = lens.near_distance;
        constants.cameraFar = lens.far_distance;
        constants.cameraFOV = lens.vertical_fov;
        constants.cameraAspectRatio = static_cast<float>(scene->width) / static_cast<float>(scene->height);
        constants.depthInverted = sl::Boolean::eTrue;
        constants.cameraMotionIncluded = sl::Boolean::eTrue;
        constants.motionVectors3D = sl::Boolean::eFalse;
        constants.reset = ((step.restart != nullptr || !reprojects) ? sl::Boolean::eTrue : sl::Boolean::eFalse);
        CheckStreamline(set_constants(constants, *token, sl::ViewportHandle(0u)), "Give Streamline the camera");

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
        CheckStreamline(set_tag_for_frame(*token, sl::ViewportHandle(0u), tags.data(), static_cast<uint32_t>(tags.size()), nullptr), "Tag the frame's textures for Streamline");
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
      mark(sl::PCLMarker::eRenderSubmitEnd);
      mark(sl::PCLMarker::ePresentStart);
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
      CheckStreamline(set_marker(sl::PCLMarker::ePresentEnd, *token), "Mark a frame's stage for Streamline");
      sl::DLSSGState state;
      CheckStreamline(get_state(sl::ViewportHandle(0u), state, nullptr), "Get DLSS Frame Generation's state");
      // The header asks for this wait before another queue changes the tagged
      // textures; the D3D11 device waits for this queue.
      if (auto* fence = static_cast<ID3D12Fence*>(state.inputsProcessingCompletionFence); fence != nullptr) {
        Check(queue->Wait(fence, state.lastPresentInputsProcessingCompletionFenceValue), "Wait for DLSS Frame Generation's inputs");
      }
      CheckStreamline(Withdraw(), "Withdraw the frame's tags from Streamline");
      frames_limit = state.numFramesToGenerateMax;
      min_size = state.minWidthOrHeight;
      // Each status is logged once. Streamline generates nothing while it
      // lasts and goes on when it clears.
      if (const auto status = static_cast<uint32_t>(state.status); options.on && (status & ~reported_statuses) != 0u) {
        reported_statuses |= status;
        reshade::log::message(reshade::log::level::warning, ("MgsvPresent: DLSS Frame Generation reports status " + std::to_string(status) + " at frame " + std::to_string(history.frame) + ".").c_str());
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

  // Starts the next frame after a Present: Reflex holds the game back here,
  // before the game reads input and simulates.
  void Sleep() {
    if (!started || unavailable_reason.load(std::memory_order_relaxed) != nullptr) return;
    try {
      NextFrame(history.frame + 1u);
      CheckStreamline(reflex_sleep(*token), "Reflex's sleep");
      CheckStreamline(set_marker(sl::PCLMarker::eSimulationStart, *token), "Mark a frame's stage for Streamline");
      simulating = true;
    } catch (const std::exception& error) {
      Fail(error);
    }
  }

  // Takes the token of the frame the game presents next.
  void NextFrame(uint64_t frame) {
    token = nullptr;
    const auto index = static_cast<uint32_t>(frame);
    CheckStreamline(get_new_frame_token(token, &index), "Get a frame token from Streamline");
    if (token == nullptr) throw std::runtime_error("Streamline gave no frame token");
  }

  // Turns generation off and takes the tags back, before the swap chain is
  // resized or released. The next frame with a scene turns it on again.
  void Stop() {
    presenting = false;
    history.prepared = false;
    if (!started || !options_set) return;
    try {
      CheckStreamline(Withdraw(), "Withdraw the frame's tags from Streamline");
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
    token = nullptr;
    if (const sl::Result result = shutdown(); result != sl::Result::eOk) {
      reshade::log::message(reshade::log::level::warning, ("MgsvPresent: Streamline's shutdown failed with result " + std::to_string(static_cast<int>(result)) + ".").c_str());
    }
    factory_proxy.Reset();
    queue_proxy.Reset();
    device_proxy.Reset();
  }
};

}  // namespace mgsv::presentation::dlss

#endif  // RENODX_GAMES_MGSV_PRESENTATION_DLSS_HPP_
