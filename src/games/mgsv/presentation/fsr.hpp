/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_FSR_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_FSR_HPP_

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <exception>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../reconstruction/fsr/runtime.hpp"
#include "../reconstruction/fsr/sdk/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#include "../reconstruction/fsr/sdk/framegeneration/include/ffx_framegeneration.h"
#include "../reconstruction/presented_scene.hpp"
#include "../rendering/d3d12_bridge.hpp"
#include "../rendering/d3d12_compute.hpp"
#include "generation.hpp"

// AMD FSR Frame Generation through AMD's signed DLLs beside mgsvtpp.exe. AMD's
// swap chain shows the game's frames and the frames it generates between them,
// and paces both. At each Present the generator takes the scene's depth and
// motion, and the final image without the UI, which tells it where the UI is.
namespace mgsv::presentation::fsr {

using reconstruction::fsr::CheckFsr;

// The debug view the settings select, read at each Present.
inline std::atomic<uint32_t> debug_flags = 0u;  // FfxApiDispatchFramegenerationFlags.

// The SDK's debug checker repeats a complaint every frame, so each text is
// logged once. It can call from one of the SDK's threads.
inline void OnMessage(uint32_t type, const wchar_t* message) {
  try {
    static std::shared_mutex mutex;
    static std::set<std::wstring> seen;
    {
      const std::unique_lock lock(mutex);
      if (seen.size() >= 32u || !seen.insert(message).second) return;
    }
    std::string text(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0u, message, -1, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0u, message, -1, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
    reshade::log::message(type == FFX_API_MESSAGE_TYPE_ERROR ? reshade::log::level::error : reshade::log::level::warning, ("MgsvPresent: FSR: " + text).c_str());
  } catch (...) {
    return;  // Never unwind an allocation failure through the SDK.
  }
}

// One swap chain of AMD's and the generator that feeds it. The caller
// serializes every call, Present on the swap chain included, as the SDK asks.
// The DLLs stay loaded until the process ends: the swap chain lives that long.
struct Generator {
  reconstruction::fsr::Library library;
  ffxContext swap_chain_context = nullptr;
  ffxContext context = nullptr;
  // The SDK may keep pointers into a creation descriptor until its context is
  // destroyed, so both chains stay at stable addresses.
  IDXGISwapChain4* created_swap_chain = nullptr;
  DXGI_SWAP_CHAIN_DESC1 swap_chain_description = {};
  ffxCreateContextDescFrameGenerationSwapChainVersionDX12 swap_chain_version = {};
  ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 swap_chain_creation = {};
  ffxCreateBackendDX12Desc backend = {};
  ffxCreateContextDescFrameGenerationVersion version = {};
  ffxCreateContextDescFrameGeneration description = {};
  // The SDK starts its history again when a frame's number does not follow
  // the last one it was given.
  History history;
  // What the last configure call set, and how often it changed.
  bool generating = false;
  uint32_t changes = 0u;
  // History restarts logged while a debug view is on.
  uint32_t logged_resets = 0u;

  Generator() = default;
  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;

  // Creates AMD's swap chain on the window; `queue` is the one whose work fills
  // the back buffers. Throws when the DLLs are missing or the SDK refuses.
  Microsoft::WRL::ComPtr<IDXGISwapChain4> CreateSwapChain(IDXGIFactory* factory, ID3D12CommandQueue* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1& output) {
    library.Load(L"amd_fidelityfx_framegeneration_dx12.dll");
    created_swap_chain = nullptr;
    swap_chain_description = output;
    swap_chain_version = {
        .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12},
        .version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION,
    };
    swap_chain_creation = {
        .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12, .pNext = &swap_chain_version.header},
        .swapchain = &created_swap_chain,
        .hwnd = window,
        .desc = &swap_chain_description,
        .fullscreenDesc = nullptr,
        .dxgiFactory = factory,
        .gameQueue = queue,
    };
    CheckFsr(library.create(&swap_chain_context, &swap_chain_creation.header, nullptr), "Create the FSR swap chain");
    Microsoft::WRL::ComPtr<IDXGISwapChain4> swap_chain;
    swap_chain.Attach(std::exchange(created_swap_chain, nullptr));
    if (swap_chain == nullptr) throw std::runtime_error("Create the FSR swap chain returned none");
    return swap_chain;
  }

  // Tells the swap chain to stop generating.
  ffxReturnCode_t Disable(IDXGISwapChain4* swap_chain) {
    const ffxConfigureDescFrameGeneration configuration = {
        .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION},
        .swapChain = swap_chain,
        .frameGenerationEnabled = false,
        .frameID = history.frame,
    };
    return library.configure(&context, &configuration.header);
  }

  // Frees the generator, before its swap chain is resized or released and
  // before a generator for another size replaces it. First the swap chain
  // waits for the frames given to it: the queue ran the generator's commands
  // for them.
  void Stop(IDXGISwapChain4* swap_chain) {
    showing.store(false, std::memory_order_relaxed);
    presented_frames.store(1u, std::memory_order_relaxed);
    if (context == nullptr) return;
    const ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait = {.header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12}};
    CheckFsr(library.dispatch(&swap_chain_context, &wait.header), "Wait for the FSR swap chain's frames");
    CheckFsr(Disable(swap_chain), "Turn off FSR frame generation");
    CheckFsr(library.destroy(&context, nullptr), "Destroy FSR frame generation");
    context = nullptr;
  }

  // Before the last reference to the swap chain is released.
  void Release(IDXGISwapChain4* swap_chain) {
    Stop(swap_chain);
    if (swap_chain_context != nullptr) {
      CheckFsr(library.destroy(&swap_chain_context, nullptr), "Destroy the FSR swap chain context");
      swap_chain_context = nullptr;
    }
  }

  // Runs at each Present of the game, on the list that executes before it.
  // Tells the SDK whether this frame takes part in generation: it does when a
  // scene came with it. Then records the generator's preparation from the
  // scene. `hud_less` is the frame without the UI, in the COMMON state.
  void Frame(ID3D12Device* device, ID3D12GraphicsCommandList* commands, IDXGISwapChain4* swap_chain, const std::optional<reconstruction::PresentedScene>& scene, ID3D12Resource* hud_less, bool hdr) {
    if (swap_chain_context == nullptr || unavailable_reason.load(std::memory_order_relaxed) != nullptr) return;
    ++history.frame;
    const bool wanted = scene.has_value() && generate.load(std::memory_order_relaxed);
    const uint32_t views = debug_flags.load(std::memory_order_relaxed);
    bool inputs_readable = false;
    try {
      DXGI_SWAP_CHAIN_DESC1 output;
      rendering::d3d12_bridge::Check(swap_chain->GetDesc1(&output), "Get the FSR swap chain's description");
      if (wanted) {
        const uint32_t flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED
                               | (hdr ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE) : 0u)
                               | (views != 0u ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_DEBUG_CHECKING) : 0u);
        const uint32_t format = ffxApiGetSurfaceFormatDX12(output.Format);
        if (context == nullptr || description.flags != flags || description.backBufferFormat != format
            || description.displaySize.width != output.Width || description.displaySize.height != output.Height) {
          Stop(swap_chain);
          backend = {
              .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12},
              .device = device,
          };
          version = {
              .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, .pNext = &backend.header},
              .version = FFX_FRAMEGENERATION_VERSION,
          };
          // The scene's render size changes with the upscaling quality; the
          // output size is its upper limit.
          description = {
              .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, .pNext = &version.header},
              .flags = flags,
              .displaySize = {.width = output.Width, .height = output.Height},
              .maxRenderSize = {.width = output.Width, .height = output.Height},
              .backBufferFormat = format,
          };
          // No version override: AMD chooses the newest generator the GPU runs.
          CheckFsr(library.create(&context, &description.header, nullptr), "Create FSR frame generation");
          const ffxConfigureDescGlobalDebug messages = {
              .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG},
              .fpMessage = OnMessage,
              .debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS,
          };
          CheckFsr(library.configure(&context, &messages.header), "Route FSR's messages to the log");
          ffxQueryGetProviderVersion provider = {.header = {.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION}};
          const auto queried = library.query(&context, &provider.header);
          reshade::log::message(reshade::log::level::info,
                                (std::string("MgsvPresent: created FSR frame generation, provider ")
                                 + (queried == FFX_API_RETURN_OK && provider.versionName != nullptr ? provider.versionName : "unknown")
                                 + ", " + std::to_string(output.Width) + " x " + std::to_string(output.Height) + (hdr ? ", HDR." : ", SDR."))
                                    .c_str());
          history.prepared = false;
        }
      }
      if (context == nullptr) return;

      const ffxConfigureDescFrameGeneration configuration = {
          .header = {.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION},
          .swapChain = swap_chain,
          // The swap chain calls this inside its Present to generate the frame.
          .frameGenerationCallback = [](ffxDispatchDescFrameGeneration* dispatch, void* generator) {
            auto* self = static_cast<Generator*>(generator);
            return self->library.dispatch(&self->context, &dispatch->header);
          },
          .frameGenerationCallbackUserContext = this,
          .frameGenerationEnabled = wanted,
          .allowAsyncWorkloads = false,
          .HUDLessColor = (wanted && hud_less != nullptr ? ffxApiGetResourceDX12(hud_less, FFX_API_RESOURCE_STATE_COMMON) : FfxApiResource{}),
          .flags = views,
          .generationRect = {.left = 0, .top = 0, .width = static_cast<int32_t>(output.Width), .height = static_cast<int32_t>(output.Height)},
          .frameID = history.frame,
      };
      CheckFsr(library.configure(&context, &configuration.header), "Configure FSR frame generation");
      showing.store(wanted, std::memory_order_relaxed);
      presented_frames.store(wanted ? 2u : 1u, std::memory_order_relaxed);
      // A frame without a scene (a replayed list, a loading screen) turns
      // generation off; the log shows how a session starts, not every change.
      if (std::exchange(generating, wanted) != wanted && ++changes <= 16u) {
        reshade::log::message(reshade::log::level::info,
                              (std::string("MgsvPresent: frame generation ") + (wanted ? "on" : "off") + " at frame " + std::to_string(history.frame)
                               + (changes == 16u ? "; later changes are not logged." : "."))
                                  .c_str());
      }
      if (!wanted) return;

      const auto lens = rendering::camera_state::GetLens(scene->camera);
      const auto step = history.Advance(scene->camera);
      if (step.restart != nullptr && views != 0u && ++logged_resets <= 64u) {
        reshade::log::message(reshade::log::level::info,
                              (std::string("MgsvPresent: the generator's history starts again at frame ") + std::to_string(history.frame) + ": " + step.restart).c_str());
      }
      const ffxDispatchDescFrameGenerationPrepareV2 preparation = {
          .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2},
          .frameID = history.frame,
          .flags = views,
          .commandList = commands,
          .renderSize = {.width = scene->width, .height = scene->height},
          // The values the FSR upscaler takes for the same scene.
          .jitterOffset = {.x = scene->camera.jitter_uv_x * static_cast<float>(scene->width), .y = scene->camera.jitter_uv_y * static_cast<float>(scene->height)},
          .motionVectorScale = {.x = static_cast<float>(scene->width), .y = static_cast<float>(scene->height)},
          .frameTimeDelta = step.frame_ms,
          .reset = step.restart != nullptr,
          .cameraNear = lens.near_distance,
          .cameraFar = lens.far_distance,
          .cameraFovAngleVertical = lens.vertical_fov,
          .viewSpaceToMetersFactor = 1.f,
          .depth = ffxApiGetResourceDX12(scene->depth.Get()),
          .motionVectors = ffxApiGetResourceDX12(scene->motion.Get()),
          .cameraPosition = {step.pose.position[0], step.pose.position[1], step.pose.position[2]},
          .cameraUp = {step.pose.up[0], step.pose.up[1], step.pose.up[2]},
          .cameraRight = {step.pose.right[0], step.pose.right[1], step.pose.right[2]},
          .cameraForward = {step.pose.forward[0], step.pose.forward[1], step.pose.forward[2]},
      };
      for (auto* input : {scene->depth.Get(), scene->motion.Get()}) {
        rendering::d3d12_compute::Transition(commands, input, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      }
      inputs_readable = true;
      CheckFsr(library.dispatch(&context, &preparation.header), "Prepare FSR frame generation");
    } catch (const std::exception& error) {
      // The frames are still shown; only generation ends. The generator stays
      // until the swap chain is released: the list may hold its commands.
      unavailable_reason.store(STOPPED, std::memory_order_release);
      showing.store(false, std::memory_order_relaxed);
      presented_frames.store(1u, std::memory_order_relaxed);
      reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: FSR frame generation failed and is off until the game restarts: ") + error.what()).c_str());
      if (context != nullptr) {
        static_cast<void>(Disable(swap_chain));
      }
    }
    // Shared textures are in the COMMON state whenever D3D11 resumes.
    if (inputs_readable) {
      for (auto* input : {scene->depth.Get(), scene->motion.Get()}) {
        rendering::d3d12_compute::Transition(commands, input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
      }
    }
  }
};

}  // namespace mgsv::presentation::fsr

#endif  // RENODX_GAMES_MGSV_PRESENTATION_FSR_HPP_
