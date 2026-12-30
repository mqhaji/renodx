/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_XESS_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_XESS_RUNTIME_HPP_

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../d3d12.hpp"
#include "../provider_utils.hpp"
#include "../resolution.hpp"
#include "sdk/include/xess/xess_d3d12.h"

// Intel XeSS Super Resolution (XeSS-SR) through libxess.dll beside mgsvtpp.exe.
// Uses the same D3D12 bridge device, queue, prepared inputs, and output encoder
// as FSR and DLSS; the DLL owns its shaders, scratch memory, and history.
namespace mgsv::reconstruction::xess {

static std::atomic<bool> runtime_failed = false;
static std::atomic<bool> unsupported_device = false;

inline const char* UnavailableReason() {
  if (runtime_failed.load(std::memory_order_acquire)) {
    return "Intel XeSS could not run. Check ReShade.log for the reason, then restart the game.";
  }
  if (unsupported_device.load(std::memory_order_acquire)) {
    return "Intel XeSS is not supported on this GPU or driver (Shader Model 6.4+ required).";
  }
  if (providers::GetDllDirectory().empty()) {
    return "Could not locate the game folder for Intel XeSS.";
  }
  if (!providers::HasRequiredDlls({L"libxess.dll"})) {
    return "Add libxess.dll from Intel's XeSS SDK beside mgsvtpp.exe, then restart the game.";
  }
  return nullptr;
}

inline void OnMessage(const char* message, xess_logging_level_t level) {
  if (message == nullptr || level < XESS_LOGGING_LEVEL_WARNING) return;
  try {
    static std::shared_mutex mutex;
    static std::set<std::string> seen;
    std::string text(message);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
      text.pop_back();
    }
    {
      const std::unique_lock lock(mutex);
      if (seen.size() >= 32u || !seen.insert(text).second) return;
    }
    reshade::log::message(
        level == XESS_LOGGING_LEVEL_ERROR ? reshade::log::level::error : reshade::log::level::warning,
        ("MgsvTaa: XeSS: " + text).c_str());
  } catch (...) {
    return;  // Never unwind an allocation failure through the SDK.
  }
}

struct Library {
  HMODULE module = nullptr;
  decltype(&xessGetVersion) get_version = nullptr;
  decltype(&xessD3D12CreateContext) create_context = nullptr;
  decltype(&xessD3D12Init) init = nullptr;
  decltype(&xessD3D12Execute) execute = nullptr;
  decltype(&xessGetOptimalInputResolution) get_optimal_input_resolution = nullptr;
  decltype(&xessSetVelocityScale) set_velocity_scale = nullptr;
  decltype(&xessSetLoggingCallback) set_logging_callback = nullptr;
  decltype(&xessIsOptimalDriver) is_optimal_driver = nullptr;
  decltype(&xessDestroyContext) destroy_context = nullptr;

  Library() = default;
  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;
  Library(Library&&) = delete;
  Library& operator=(Library&&) = delete;

  void Load() {
    if (create_context != nullptr) return;
    if (module == nullptr) {
      module = LoadLibraryExW((providers::GetDllDirectory() / L"libxess.dll").c_str(), nullptr,
                              LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (module == nullptr) {
        throw std::runtime_error("Load libxess.dll: Windows error " + std::to_string(GetLastError()));
      }
    }
    const auto resolve = [this](auto** out, const char* name) {
      *out = reinterpret_cast<std::remove_pointer_t<decltype(out)>>(GetProcAddress(module, name));
      if (*out == nullptr) {
        throw std::runtime_error(std::string("libxess.dll is missing export ") + name);
      }
    };
    resolve(&get_version, "xessGetVersion");
    resolve(&destroy_context, "xessDestroyContext");
    resolve(&init, "xessD3D12Init");
    resolve(&execute, "xessD3D12Execute");
    resolve(&get_optimal_input_resolution, "xessGetOptimalInputResolution");
    resolve(&set_velocity_scale, "xessSetVelocityScale");
    resolve(&set_logging_callback, "xessSetLoggingCallback");
    resolve(&is_optimal_driver, "xessIsOptimalDriver");
    resolve(&create_context, "xessD3D12CreateContext");
  }

  void Reset() {
    if (module != nullptr) {
      FreeLibrary(module);
      module = nullptr;
    }
    get_version = nullptr;
    create_context = nullptr;
    init = nullptr;
    execute = nullptr;
    get_optimal_input_resolution = nullptr;
    set_velocity_scale = nullptr;
    set_logging_callback = nullptr;
    is_optimal_driver = nullptr;
    destroy_context = nullptr;
  }
};

static Library library;

struct Resources {
  xess_context_handle_t context = nullptr;
  ID3D12Device* device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> linear_output;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  uint32_t velocity_width = 0u;
  uint32_t velocity_height = 0u;
  xess_quality_settings_t quality = XESS_QUALITY_SETTING_AA;
  bool inited = false;
  bool initialized = false;
  bool recording_failed = false;
};

static Resources resources;

inline void CheckXess(xess_result_t result, const char* operation) {
  if (result < XESS_RESULT_SUCCESS) {
    throw std::runtime_error(std::string(operation) + ": XeSS API error " + std::to_string(static_cast<int>(result)));
  }
}

inline xess_quality_settings_t ToXessQuality(resolution::Quality quality) {
  switch (quality) {
    case resolution::Quality::QUALITY:           return XESS_QUALITY_SETTING_QUALITY;
    case resolution::Quality::BALANCED:          return XESS_QUALITY_SETTING_BALANCED;
    case resolution::Quality::PERFORMANCE:       return XESS_QUALITY_SETTING_PERFORMANCE;
    case resolution::Quality::ULTRA_PERFORMANCE: return XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
    default:                                     return XESS_QUALITY_SETTING_AA;
  }
}

inline void ReleaseContext() {
  if (resources.context == nullptr && resources.linear_output == nullptr && !resources.recording_failed) return;
  dx12::Drain();
  if (resources.context != nullptr && library.destroy_context != nullptr) {
    static_cast<void>(library.destroy_context(resources.context));
  }
  resources = {};
}

inline void Destroy() {
  if (library.module == nullptr && resources.context == nullptr) return;
  ReleaseContext();
  library.Reset();
  logging::Info("released XeSS context, output, and DLL references");
}

inline void InvalidateHistory() {
  resources.initialized = false;
}

inline void EnsureContext(ID3D12Device* device) {
  if (resources.context != nullptr && resources.device == device) return;
  ReleaseContext();
  library.Load();
  const xess_result_t created = library.create_context(device, &resources.context);
  if (created == XESS_RESULT_ERROR_UNSUPPORTED_DEVICE || created == XESS_RESULT_ERROR_UNSUPPORTED_DRIVER) {
    unsupported_device.store(true, std::memory_order_release);
    CheckXess(created, "Create XeSS context");
  }
  CheckXess(created, "Create XeSS context");
  resources.device = device;
  static_cast<void>(library.set_logging_callback(resources.context, XESS_LOGGING_LEVEL_WARNING, OnMessage));
  xess_version_t version = {};
  if (library.get_version(&version) == XESS_RESULT_SUCCESS) {
    logging::Info("created D3D12 XeSS context version=", version.major, ".", version.minor, ".", version.patch);
  }
  if (library.is_optimal_driver(resources.context) == XESS_RESULT_WARNING_OLD_DRIVER) {
    logging::Warn("Intel XeSS reports an older driver; performance or quality may be reduced");
  }
}

inline bool QueryOptimalRenderSize(ID3D11Device* device11, resolution::Quality quality, resolution::Size output, resolution::Size* render_out) {
  if (device11 == nullptr || render_out == nullptr || output.width == 0u || output.height == 0u) return false;
  if (UnavailableReason() != nullptr) return false;
  try {
    EnsureContext(dx12::GetBridge(device11).device12.Get());
    const xess_2d_t out_res = {.x = output.width, .y = output.height};
    xess_2d_t optimal = {};
    xess_2d_t min_res = {};
    xess_2d_t max_res = {};
    const xess_result_t queried = library.get_optimal_input_resolution(
        resources.context, &out_res, ToXessQuality(quality), &optimal, &min_res, &max_res);
    if (queried < XESS_RESULT_SUCCESS) return false;
    logging::Info("XeSS optimal input quality=", static_cast<uint32_t>(quality),
                  " optimal=", optimal.x, "x", optimal.y,
                  " min=", min_res.x, "x", min_res.y,
                  " max=", max_res.x, "x", max_res.y);
    // MGSV requires even render dimensions. Round to even, preferring the
    // valid [min, max] range when it contains an even size.
    const uint32_t max_w = std::min(max_res.x, output.width) & ~1u;
    const uint32_t max_h = std::min(max_res.y, output.height) & ~1u;
    const uint32_t min_w = (min_res.x + 1u) & ~1u;
    const uint32_t min_h = (min_res.y + 1u) & ~1u;
    const uint32_t width = (min_w <= max_w ? std::clamp(optimal.x & ~1u, min_w, max_w) : std::min((optimal.x + 1u) & ~1u, output.width & ~1u));
    const uint32_t height = (min_h <= max_h ? std::clamp(optimal.y & ~1u, min_h, max_h) : std::min((optimal.y + 1u) & ~1u, output.height & ~1u));
    if (width == 0u || height == 0u) return false;
    *render_out = {.width = width, .height = height};
    return true;
  } catch (const std::exception& error) {
    logging::Warn("Intel XeSS optimal render size query failed: ", error.what());
    if (!unsupported_device.load(std::memory_order_acquire)) {
      runtime_failed.store(true, std::memory_order_release);
    }
    return false;
  }
}

// Runs once per reconstructed scene. Loads libxess.dll on first use, then
// records XeSS-SR and the shared encoder into the scene's D3D12 submission.
inline bool Dispatch(const ValidatedFrameInputs& inputs) {
  if (const char* reason = UnavailableReason(); reason != nullptr) throw std::runtime_error(reason);

  const bool succeeded = dx12::Execute(inputs, !resources.initialized, [&](const dx12::Evaluation& evaluation) {
    EnsureContext(evaluation.device);
    const xess_quality_settings_t quality = ToXessQuality(resolution::Read().quality);
    if (!resources.inited || resources.recording_failed
        || resources.output_width != inputs.output.width || resources.output_height != inputs.output.height
        || resources.quality != quality) {
      dx12::Drain();
      const xess_d3d12_init_params_t init_params = {
          .outputResolution = {.x = inputs.output.width, .y = inputs.output.height},
          .qualitySetting = quality,
          .initFlags = XESS_INIT_FLAG_INVERTED_DEPTH,
      };
      resources.recording_failed = true;
      CheckXess(library.init(resources.context, &init_params), "Initialize XeSS");
      if (resources.linear_output == nullptr || resources.output_width != inputs.output.width || resources.output_height != inputs.output.height) {
        resources.linear_output = dx12::compute::CreateTexture(evaluation.device, inputs.output.width, inputs.output.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
      }
      resources.output_width = inputs.output.width;
      resources.output_height = inputs.output.height;
      resources.velocity_width = 0u;
      resources.velocity_height = 0u;
      resources.quality = quality;
      resources.inited = true;
      logging::Info("initialized D3D12 XeSS render=", inputs.render_width, "x", inputs.render_height,
                    " output=", inputs.output.width, "x", inputs.output.height,
                    " quality=", static_cast<uint32_t>(quality));
    }

    if (resources.velocity_width != inputs.render_width || resources.velocity_height != inputs.render_height) {
      CheckXess(library.set_velocity_scale(resources.context, static_cast<float>(inputs.render_width), static_cast<float>(inputs.render_height)),
                "Set XeSS velocity scale");
      resources.velocity_width = inputs.render_width;
      resources.velocity_height = inputs.render_height;
    }

    resources.recording_failed = true;
    dx12::compute::Transition(evaluation.commands, resources.linear_output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const xess_d3d12_execute_params_t execute_params = {
        .pColorTexture = evaluation.color,
        .pVelocityTexture = evaluation.motion,
        .pDepthTexture = evaluation.depth,
        .pOutputTexture = resources.linear_output.Get(),
        .jitterOffsetX = inputs.camera.jitter_uv_x * static_cast<float>(inputs.render_width),
        .jitterOffsetY = inputs.camera.jitter_uv_y * static_cast<float>(inputs.render_height),
        .exposureScale = evaluation.post_scene_exposure_scale,
        .resetHistory = (evaluation.reset ? 1u : 0u),
        .inputWidth = inputs.render_width,
        .inputHeight = inputs.render_height,
    };
    CheckXess(library.execute(resources.context, evaluation.commands, &execute_params), "Evaluate XeSS");
    dx12::compute::Transition(evaluation.commands, resources.linear_output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    dx12::Encode(evaluation, resources.linear_output.Get());
    dx12::compute::Transition(evaluation.commands, resources.linear_output.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  });
  if (succeeded) {
    resources.recording_failed = false;
    resources.initialized = true;
  }
  return succeeded;
}

}  // namespace mgsv::reconstruction::xess

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_XESS_RUNTIME_HPP_
