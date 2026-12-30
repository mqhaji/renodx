/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_XESS_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_XESS_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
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

#include "../engine/frame_state.hpp"
#include "../engine/game_frame.hpp"
#include "../reconstruction/presented_scene.hpp"
#include "../reconstruction/provider_utils.hpp"
#include "../reconstruction/xess/sdk/include/xell/xell_d3d12.h"
#include "../reconstruction/xess/sdk/include/xess_fg/xefg_swapchain_d3d12.h"
#include "../reconstruction/xess/sdk/include/xess_fg/xefg_swapchain_debug.h"
#include "generation.hpp"

// Intel XeSS Frame Generation (XeSS-FG) and Xe Low Latency (XeLL) through
// libxess_fg.dll and libxell.dll beside mgsvtpp.exe. XeSS-FG wraps the D3D12
// swap chain and requires XeLL to run instead of NVIDIA Reflex.
namespace mgsv::presentation::xess {

inline std::atomic<uint32_t> generated_frames = 1u;
inline std::atomic<uint32_t> max_interpolated_frames = 1u;
inline std::atomic<bool> show_only_interpolated = false;
inline std::atomic<bool> ui_composition_enabled = true;
inline std::atomic<uint32_t> low_latency_wanted = 1u;

inline bool KeptOn() {
  return startup_provider.load(std::memory_order_acquire) == Provider::INTEL_XESS && generate.load(std::memory_order_relaxed)
         && unavailable_reason.load(std::memory_order_acquire) == nullptr;
}

namespace internal {

inline void LogDeduped(const char* prefix, bool is_error, const char* message) {
  if (message == nullptr) return;
  try {
    static std::shared_mutex mutex;
    static std::set<std::string> seen;
    std::string text(message);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
      text.pop_back();
    }
    std::string key = std::string(prefix) + text;
    {
      const std::unique_lock lock(mutex);
      if (seen.size() >= 64u || !seen.insert(key).second) return;
    }
    reshade::log::message(
        is_error ? reshade::log::level::error : reshade::log::level::warning,
        key.c_str());
  } catch (...) {
    return;  // Never unwind an allocation failure through Intel's DLLs.
  }
}

inline void OnXellMessage(const char* message, xell_logging_level_t level) {
  if (level < XELL_LOGGING_LEVEL_WARNING) return;
  LogDeduped("MgsvPresent: XeLL: ", level == XELL_LOGGING_LEVEL_ERROR, message);
}

inline void OnXefgMessage(const char* message, xefg_swapchain_logging_level_t level, void* /*user_data*/) {
  if (level < XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING) return;
  LogDeduped("MgsvPresent: XeSS-FG: ", level == XEFG_SWAPCHAIN_LOGGING_LEVEL_ERROR, message);
}

struct Libraries {
  HMODULE xell_module = nullptr;
  HMODULE xefg_module = nullptr;

  decltype(&xellD3D12CreateContext) xell_create_context = nullptr;
  decltype(&xellDestroyContext) xell_destroy_context = nullptr;
  decltype(&xellSetSleepMode) xell_set_sleep_mode = nullptr;
  decltype(&xellSleep) xell_sleep = nullptr;
  decltype(&xellAddMarkerData) xell_add_marker_data = nullptr;
  decltype(&xellGetVersion) xell_get_version = nullptr;
  decltype(&xellSetLoggingCallback) xell_set_logging_callback = nullptr;

  decltype(&xefgSwapChainD3D12CreateContext) xefg_create_context = nullptr;
  decltype(&xefgSwapChainD3D12InitFromSwapChainDesc) xefg_init_from_desc = nullptr;
  decltype(&xefgSwapChainD3D12GetSwapChainPtr) xefg_get_swap_chain_ptr = nullptr;
  decltype(&xefgSwapChainD3D12TagFrameResource) xefg_tag_resource = nullptr;
  decltype(&xefgSwapChainD3D12GetInitializationParameters) xefg_get_init_params = nullptr;
  decltype(&xefgSwapChainTagFrameConstants) xefg_tag_constants = nullptr;
  decltype(&xefgSwapChainSetEnabled) xefg_set_enabled = nullptr;
  decltype(&xefgSwapChainSetPresentId) xefg_set_present_id = nullptr;
  decltype(&xefgSwapChainGetLastPresentStatus) xefg_get_last_present_status = nullptr;
  decltype(&xefgSwapChainSetLoggingCallback) xefg_set_logging_callback = nullptr;
  decltype(&xefgSwapChainDestroy) xefg_destroy = nullptr;
  decltype(&xefgSwapChainSetLatencyReduction) xefg_set_latency_reduction = nullptr;
  decltype(&xefgSwapChainGetVersion) xefg_get_version = nullptr;
  decltype(&xefgSwapChainSetNumInterpolatedFrames) xefg_set_num_interpolated = nullptr;
  decltype(&xefgSwapChainSetUiCompositionState) xefg_set_ui_composition = nullptr;
  decltype(&xefgSwapChainEnableDebugFeature) xefg_enable_debug_feature = nullptr;

  void Load() {
    if (xefg_create_context != nullptr && xell_create_context != nullptr) return;
    const auto& directory = reconstruction::providers::GetDllDirectory();
    if (xell_module == nullptr) {
      xell_module = LoadLibraryExW((directory / L"libxell.dll").c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (xell_module == nullptr) {
        throw std::runtime_error("Load libxell.dll: Windows error " + std::to_string(GetLastError()));
      }
    }
    if (xefg_module == nullptr) {
      xefg_module = LoadLibraryExW((directory / L"libxess_fg.dll").c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (xefg_module == nullptr) {
        throw std::runtime_error("Load libxess_fg.dll: Windows error " + std::to_string(GetLastError()));
      }
    }
    const auto resolve = [](HMODULE module, auto** out, const char* name) {
      *out = reinterpret_cast<std::remove_pointer_t<decltype(out)>>(GetProcAddress(module, name));
      if (*out == nullptr) {
        throw std::runtime_error(std::string("Missing Intel XeSS export ") + name);
      }
    };
    resolve(xell_module, &xell_destroy_context, "xellDestroyContext");
    resolve(xell_module, &xell_set_sleep_mode, "xellSetSleepMode");
    resolve(xell_module, &xell_sleep, "xellSleep");
    resolve(xell_module, &xell_add_marker_data, "xellAddMarkerData");
    resolve(xell_module, &xell_get_version, "xellGetVersion");
    resolve(xell_module, &xell_set_logging_callback, "xellSetLoggingCallback");
    resolve(xell_module, &xell_create_context, "xellD3D12CreateContext");

    resolve(xefg_module, &xefg_init_from_desc, "xefgSwapChainD3D12InitFromSwapChainDesc");
    resolve(xefg_module, &xefg_get_swap_chain_ptr, "xefgSwapChainD3D12GetSwapChainPtr");
    resolve(xefg_module, &xefg_tag_resource, "xefgSwapChainD3D12TagFrameResource");
    resolve(xefg_module, &xefg_get_init_params, "xefgSwapChainD3D12GetInitializationParameters");
    resolve(xefg_module, &xefg_tag_constants, "xefgSwapChainTagFrameConstants");
    resolve(xefg_module, &xefg_set_enabled, "xefgSwapChainSetEnabled");
    resolve(xefg_module, &xefg_set_present_id, "xefgSwapChainSetPresentId");
    resolve(xefg_module, &xefg_get_last_present_status, "xefgSwapChainGetLastPresentStatus");
    resolve(xefg_module, &xefg_set_logging_callback, "xefgSwapChainSetLoggingCallback");
    resolve(xefg_module, &xefg_destroy, "xefgSwapChainDestroy");
    resolve(xefg_module, &xefg_set_latency_reduction, "xefgSwapChainSetLatencyReduction");
    resolve(xefg_module, &xefg_get_version, "xefgSwapChainGetVersion");
    resolve(xefg_module, &xefg_set_num_interpolated, "xefgSwapChainSetNumInterpolatedFrames");
    resolve(xefg_module, &xefg_set_ui_composition, "xefgSwapChainSetUiCompositionState");
    resolve(xefg_module, &xefg_enable_debug_feature, "xefgSwapChainEnableDebugFeature");
    resolve(xefg_module, &xefg_create_context, "xefgSwapChainD3D12CreateContext");
  }
};

struct XellState {
  std::shared_mutex mutex;
  xell_context_handle_t context = nullptr;
  decltype(&xellSleep) sleep = nullptr;
  decltype(&xellAddMarkerData) add_marker = nullptr;
};
inline XellState xell_state;

inline void CheckXell(xell_result_t result, const char* operation) {
  if (result != XELL_RESULT_SUCCESS) {
    throw std::runtime_error(std::string(operation) + " failed with XeLL result " + std::to_string(static_cast<int>(result)));
  }
}

inline void CheckXefg(xefg_swapchain_result_t result, const char* operation) {
  if (static_cast<int>(result) < 0) {
    throw std::runtime_error(std::string(operation) + " failed with XeSS-FG result " + std::to_string(static_cast<int>(result)));
  }
}

}  // namespace internal

// Game frame stage hook callback for XeLL sleep and markers. Inactive while
// XeSS-FG has no live XeLL context.
inline void OnStage(engine::game_frame::Stage stage, uint32_t frame) {
  if (frame == 0u) return;
  const std::shared_lock lock(internal::xell_state.mutex);
  if (internal::xell_state.context == nullptr) return;
  if (stage == engine::game_frame::Stage::START) {
    static_cast<void>(internal::xell_state.sleep(internal::xell_state.context, frame));
    static_cast<void>(internal::xell_state.add_marker(internal::xell_state.context, frame, XELL_SIMULATION_START));
  } else if (stage == engine::game_frame::Stage::BUILD_END) {
    static_cast<void>(internal::xell_state.add_marker(internal::xell_state.context, frame, XELL_SIMULATION_END));
  } else if (stage == engine::game_frame::Stage::KICK) {
    static_cast<void>(internal::xell_state.add_marker(internal::xell_state.context, frame, XELL_RENDERSUBMIT_START));
  }
}

inline const char* UnavailableReason() {
  const std::shared_lock lock(internal::xell_state.mutex);
  if (internal::xell_state.context != nullptr) return nullptr;
  return "Intel XeLL could not start. Check ReShade.log and libxell.dll.";
}

struct Generator {
  internal::Libraries libraries;
  xell_context_handle_t xell_context = nullptr;
  xefg_swapchain_handle_t xefg_context = nullptr;
  History history;
  bool started = false;
  bool enabled = false;
  bool xell_enabled = false;
  bool ui_composition = false;
  bool show_only_interp = false;
  uint32_t max_frames = 1u;
  uint32_t applied_frames = 1u;
  uint32_t active_present_id = 0u;
  uint32_t fallback_frame = 0u;
  uint32_t changes = 0u;
  uint32_t failing_presents = 0u;
  uint32_t counted_presents = 0u;
  uint32_t counted_frames = 0u;

  Generator() = default;
  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;

  Microsoft::WRL::ComPtr<IDXGISwapChain4> CreateSwapChain(
      ID3D12Device* device,
      IDXGIFactory2* factory,
      ID3D12CommandQueue* queue,
      HWND window,
      const DXGI_SWAP_CHAIN_DESC1& output) {
    libraries.Load();
    try {
      internal::CheckXell(libraries.xell_create_context(device, &xell_context), "Create the XeLL context");
      static_cast<void>(libraries.xell_set_logging_callback(xell_context, XELL_LOGGING_LEVEL_WARNING, internal::OnXellMessage));
      const xell_sleep_params_t sleep_params = {
          .minimumIntervalUs = 0u,
          .bLowLatencyMode = 1u,
          .bLowLatencyBoost = 0u,
          .reserved = 0u,
      };
      internal::CheckXell(libraries.xell_set_sleep_mode(xell_context, &sleep_params), "Enable XeLL low latency");
      xell_version_t xell_version = {};
      if (libraries.xell_get_version(&xell_version) == XELL_RESULT_SUCCESS) {
        reshade::log::message(reshade::log::level::info,
                              ("MgsvPresent: XeLL ready, version "
                               + std::to_string(xell_version.major) + "."
                               + std::to_string(xell_version.minor) + "."
                               + std::to_string(xell_version.patch) + ".")
                                  .c_str());
      }

      internal::CheckXefg(libraries.xefg_create_context(device, &xefg_context), "Create the XeSS-FG context");
      static_cast<void>(libraries.xefg_set_logging_callback(xefg_context, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, internal::OnXefgMessage, nullptr));
      xefg_swapchain_version_t xefg_version = {};
      if (libraries.xefg_get_version(&xefg_version) == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
        reshade::log::message(reshade::log::level::info,
                              ("MgsvPresent: XeSS-FG ready, version "
                               + std::to_string(xefg_version.major) + "."
                               + std::to_string(xefg_version.minor) + "."
                               + std::to_string(xefg_version.patch) + ".")
                                  .c_str());
      }
      internal::CheckXefg(libraries.xefg_set_latency_reduction(xefg_context, xell_context), "Connect XeLL to XeSS-FG");

      const xefg_swapchain_d3d12_init_params_t init_params = {
          .pApplicationSwapChain = nullptr,
          .initFlags = XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH,
          .maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES,
          .uiMode = XEFG_SWAPCHAIN_UI_MODE_AUTO,
      };
      internal::CheckXefg(
          libraries.xefg_init_from_desc(xefg_context, window, &output, nullptr, queue, factory, &init_params),
          "Initialize XeSS-FG's swap chain");

      xefg_swapchain_d3d12_init_params_t applied = {};
      if (libraries.xefg_get_init_params(xefg_context, &applied) == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
        max_frames = std::max(1u, applied.maxInterpolatedFrames);
      } else {
        max_frames = 1u;
      }
      applied_frames = max_frames;
      max_interpolated_frames.store(max_frames, std::memory_order_relaxed);

      Microsoft::WRL::ComPtr<IDXGISwapChain4> swap_chain;
      internal::CheckXefg(libraries.xefg_get_swap_chain_ptr(xefg_context, IID_PPV_ARGS(&swap_chain)), "Query XeSS-FG's swap chain");

      {
        const std::unique_lock lock(internal::xell_state.mutex);
        internal::xell_state.context = xell_context;
        internal::xell_state.sleep = libraries.xell_sleep;
        internal::xell_state.add_marker = libraries.xell_add_marker_data;
      }
      enabled = false;
      xell_enabled = true;
      ui_composition = false;
      show_only_interp = false;
      started = true;
      reshade::log::message(reshade::log::level::info,
                            ("MgsvPresent: XeSS-FG max interpolated frames=" + std::to_string(max_frames) + ".").c_str());
      return swap_chain;
    } catch (...) {
      Shutdown();
      throw;
    }
  }

  [[nodiscard]] bool NeedsXellModeChange() const {
    if (!started || xell_context == nullptr || libraries.xell_set_sleep_mode == nullptr) return false;
    const bool want_on = KeptOn() || low_latency_wanted.load(std::memory_order_relaxed) != 0u;
    return want_on != xell_enabled;
  }

  // Caller must idle the GPU queue before calling xellSetSleepMode.
  void ApplyXellMode() {
    if (!started || xell_context == nullptr || libraries.xell_set_sleep_mode == nullptr) return;
    const bool want_on = KeptOn() || low_latency_wanted.load(std::memory_order_relaxed) != 0u;
    if (want_on == xell_enabled) return;
    const xell_sleep_params_t sleep_params = {
        .minimumIntervalUs = 0u,
        .bLowLatencyMode = (want_on ? 1u : 0u),
        .bLowLatencyBoost = 0u,
        .reserved = 0u,
    };
    if (const xell_result_t result = libraries.xell_set_sleep_mode(xell_context, &sleep_params); result == XELL_RESULT_SUCCESS) {
      xell_enabled = want_on;
    } else {
      reshade::log::message(reshade::log::level::warning,
                            ("MgsvPresent: xellSetSleepMode failed with result " + std::to_string(static_cast<int>(result)) + ".").c_str());
    }
  }

  void Frame(IDXGISwapChain4* swap_chain, uint32_t frame, const std::optional<reconstruction::PresentedScene>& scene, ID3D12Resource* hud_less) {
    if (!started || xefg_context == nullptr || unavailable_reason.load(std::memory_order_relaxed) != nullptr) return;
    ++history.frame;
    const uint32_t present_id = (frame != 0u ? frame : ++fallback_frame);
    active_present_id = present_id;
    try {
      DXGI_SWAP_CHAIN_DESC1 output;
      if (FAILED(swap_chain->GetDesc1(&output))) throw std::runtime_error("Get XeSS-FG swap chain description failed");
      const auto engine_state = engine::frame_state::Get();
      const bool inactive_state = engine_state.valid && (engine_state.loading || engine_state.faded_out);
      const bool on = generate.load(std::memory_order_relaxed) && !inactive_state && scene.has_value() && hud_less != nullptr;

      const bool want_ui_comp = ui_composition_enabled.load(std::memory_order_relaxed);
      if (want_ui_comp != ui_composition) {
        internal::CheckXefg(
            libraries.xefg_set_ui_composition(
                xefg_context,
                want_ui_comp ? XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED : XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED),
            "Set XeSS-FG UI composition state");
        ui_composition = want_ui_comp;
      }

      const bool want_show_only = show_only_interpolated.load(std::memory_order_relaxed);
      if (want_show_only != show_only_interp) {
        internal::CheckXefg(
            libraries.xefg_enable_debug_feature(xefg_context, XEFG_SWAPCHAIN_DEBUG_FEATURE_SHOW_ONLY_INTERPOLATION, want_show_only ? 1u : 0u, nullptr),
            "Set XeSS-FG interpolated-only debug view");
        show_only_interp = want_show_only;
      }

      if (on) {
        const uint32_t wanted_frames = std::clamp(generated_frames.load(std::memory_order_relaxed), 1u, max_frames);
        if (wanted_frames != applied_frames) {
          internal::CheckXefg(libraries.xefg_set_num_interpolated(xefg_context, wanted_frames), "Set XeSS-FG interpolated frame count");
          applied_frames = wanted_frames;
        }
      }

      if (on != enabled) {
        internal::CheckXefg(libraries.xefg_set_enabled(xefg_context, on ? 1u : 0u), "Set XeSS-FG enabled state");
        enabled = on;
        if (++changes <= 16u) {
          reshade::log::message(reshade::log::level::info,
                                (std::string("MgsvPresent: frame generation ") + (on ? "on" : "off") + " at frame " + std::to_string(history.frame)
                                 + (changes == 16u ? "; later changes are not logged." : "."))
                                    .c_str());
        }
        counted_presents = 0u;
        counted_frames = 0u;
      }

      if (on) {
        const auto& camera = scene->camera;
        const auto step = history.Advance(camera);

        // MGSV stores column-major matrices and mirrors X when projection[0] < 0.
        // Transpose to DirectX row-major and un-mirror X to match a right-handed basis.
        const bool mirror_x = camera.projection[0] < 0.f;
        xefg_swapchain_frame_constant_data_t constants = {};
        for (uint32_t row = 0u; row < 4u; ++row) {
          for (uint32_t column = 0u; column < 4u; ++column) {
            float view_value = camera.view[(row * 4u) + column];
            float proj_value = camera.projection[(row * 4u) + column];
            if (mirror_x && row == 0u) {
              proj_value = -proj_value;
            }
            if (mirror_x && column == 0u) {
              view_value = -view_value;
            }
            constants.viewMatrix[(row * 4u) + column] = view_value;
            constants.projectionMatrix[(row * 4u) + column] = proj_value;
          }
        }
        constants.jitterOffsetX = camera.jitter_uv_x * static_cast<float>(scene->width);
        constants.jitterOffsetY = camera.jitter_uv_y * static_cast<float>(scene->height);
        constants.motionVectorScaleX = static_cast<float>(scene->width);
        constants.motionVectorScaleY = static_cast<float>(scene->height);
        constants.resetHistory = (step.restart != nullptr ? 1u : 0u);
        constants.frameRenderTime = (step.restart != nullptr ? 0.f : step.frame_ms);
        internal::CheckXefg(libraries.xefg_tag_constants(xefg_context, present_id, &constants), "Tag XeSS-FG frame constants");

        const xefg_swapchain_d3d12_resource_data_t depth_tag = {
            .type = XEFG_SWAPCHAIN_RES_DEPTH,
            .validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT,
            .resourceBase = {.x = 0u, .y = 0u},
            .resourceSize = {.x = scene->width, .y = scene->height},
            .pResource = scene->depth.Get(),
            .incomingState = D3D12_RESOURCE_STATE_COMMON,
        };
        const xefg_swapchain_d3d12_resource_data_t motion_tag = {
            .type = XEFG_SWAPCHAIN_RES_MOTION_VECTOR,
            .validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT,
            .resourceBase = {.x = 0u, .y = 0u},
            .resourceSize = {.x = scene->width, .y = scene->height},
            .pResource = scene->motion.Get(),
            .incomingState = D3D12_RESOURCE_STATE_COMMON,
        };
        const xefg_swapchain_d3d12_resource_data_t hud_less_tag = {
            .type = XEFG_SWAPCHAIN_RES_HUDLESS_COLOR,
            .validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT,
            .resourceBase = {.x = 0u, .y = 0u},
            .resourceSize = {.x = output.Width, .y = output.Height},
            .pResource = hud_less,
            .incomingState = D3D12_RESOURCE_STATE_COMMON,
        };
        internal::CheckXefg(libraries.xefg_tag_resource(xefg_context, nullptr, present_id, &depth_tag), "Tag XeSS-FG depth");
        internal::CheckXefg(libraries.xefg_tag_resource(xefg_context, nullptr, present_id, &motion_tag), "Tag XeSS-FG motion vectors");
        internal::CheckXefg(libraries.xefg_tag_resource(xefg_context, nullptr, present_id, &hud_less_tag), "Tag XeSS-FG HUD-less color");
      }

      internal::CheckXefg(libraries.xefg_set_present_id(xefg_context, present_id), "Set XeSS-FG present ID");
    } catch (const std::exception& error) {
      unavailable_reason.store(STOPPED, std::memory_order_release);
      showing.store(false, std::memory_order_relaxed);
      presented_frames.store(1u, std::memory_order_relaxed);
      reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: XeSS frame generation failed and is off until the game restarts: ") + error.what()).c_str());
      Stop();
    }
  }

  void MarkPresent(xell_latency_marker_type_t marker) const {
    if (active_present_id == 0u) return;
    const std::shared_lock lock(internal::xell_state.mutex);
    if (internal::xell_state.context == nullptr) return;
    if (marker == XELL_PRESENT_START) {
      static_cast<void>(internal::xell_state.add_marker(internal::xell_state.context, active_present_id, XELL_RENDERSUBMIT_END));
    }
    static_cast<void>(internal::xell_state.add_marker(internal::xell_state.context, active_present_id, marker));
  }

  void Presented() {
    if (!started || xefg_context == nullptr || !enabled) return;
    xefg_swapchain_present_status_t status = {};
    if (libraries.xefg_get_last_present_status(xefg_context, &status) < XEFG_SWAPCHAIN_RESULT_SUCCESS) return;
    if (static_cast<int>(status.frameGenResult) < 0) {
      showing.store(false, std::memory_order_relaxed);
      presented_frames.store(1u, std::memory_order_relaxed);
      if (++failing_presents >= 60u) {
        unavailable_reason.store(STOPPED, std::memory_order_release);
        reshade::log::message(reshade::log::level::error,
                              ("MgsvPresent: XeSS-FG failed 60 presents in a row (last result "
                               + std::to_string(static_cast<int>(status.frameGenResult))
                               + "); turning off until restart.")
                                  .c_str());
        Stop();
      }
      return;
    }
    failing_presents = 0u;
    const bool is_on = status.isFrameGenEnabled != 0u;
    const uint32_t shown = (is_on ? std::max(1u, status.framesPresented) : 1u);
    showing.store(is_on && shown > 1u, std::memory_order_relaxed);
    presented_frames.store(shown, std::memory_order_relaxed);
    if (is_on && changes <= 16u) {
      counted_frames += shown;
      if (++counted_presents == 120u) {
        reshade::log::message(reshade::log::level::info,
                              ("MgsvPresent: XeSS showed " + std::to_string(counted_frames) + " frames for 120 of the game's.").c_str());
        counted_presents = 0u;
        counted_frames = 0u;
      }
    }
  }

  void Stop() {
    showing.store(false, std::memory_order_relaxed);
    presented_frames.store(1u, std::memory_order_relaxed);
    if (xefg_context != nullptr && enabled && libraries.xefg_set_enabled != nullptr) {
      static_cast<void>(libraries.xefg_set_enabled(xefg_context, 0u));
    }
    enabled = false;
    history.prepared = false;
  }

  // Must run only after all references to the proxy swap chain and back buffers
  // have been released. Destroys XeSS-FG before XeLL as required by Intel's SDK.
  void Shutdown() {
    Stop();
    if (xefg_context != nullptr && libraries.xefg_destroy != nullptr) {
      const auto result = libraries.xefg_destroy(xefg_context);
      if (static_cast<int>(result) < 0) {
        reshade::log::message(reshade::log::level::warning,
                              ("MgsvPresent: xefgSwapChainDestroy failed with result " + std::to_string(static_cast<int>(result)) + ".").c_str());
      }
      xefg_context = nullptr;
    }
    {
      const std::unique_lock lock(internal::xell_state.mutex);
      internal::xell_state.context = nullptr;
      internal::xell_state.sleep = nullptr;
      internal::xell_state.add_marker = nullptr;
    }
    if (xell_context != nullptr && libraries.xell_destroy_context != nullptr) {
      const xell_sleep_params_t off = {};
      static_cast<void>(libraries.xell_set_sleep_mode(xell_context, &off));
      static_cast<void>(libraries.xell_destroy_context(xell_context));
      xell_context = nullptr;
    }
    xell_enabled = false;
    started = false;
    active_present_id = 0u;
  }
};

}  // namespace mgsv::presentation::xess

#endif  // RENODX_GAMES_MGSV_PRESENTATION_XESS_HPP_
