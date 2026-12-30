#pragma once

/* NVIDIA DLSS through Streamline (streamline.hpp): discovery, capability
   probing, model selection, and D3D12 dispatch. Nothing is inspected or loaded
   until DLSS is requested; the probe and Streamline's start then run at
   Present. Each evaluation records into the shared D3D12 command list,
   followed by the shared output encoder. */

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi.h>
#include <winver.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../engine/game_frame.hpp"
#include "../../rendering/camera_state.hpp"
#include "../d3d12.hpp"
#include "../frame_inputs.hpp"
#include "../logging.hpp"
#include "../resolution.hpp"
#include "model.hpp"
#include "sdk/streamline/include/sl.h"
#include "sdk/streamline/include/sl_dlss.h"
#include "streamline.hpp"

#if defined(_WIN64)
#pragma comment(lib, "version.lib")
#endif

namespace mgsv::reconstruction::dlss {

inline constexpr uint32_t NVIDIA_VENDOR_ID = 0x10DEu;
// Frame generation keeps viewport 0, so each keeps its own constants and its
// own rule for when history starts again.
inline constexpr uint32_t VIEWPORT = 1u;

enum class Availability : uint8_t {
  UNCHECKED,
  ELIGIBLE,
  AVAILABLE,
  ADAPTER_QUERY_FAILED,
  DLL_MISSING,
  GPU_UNSUPPORTED,
  DRIVER_OUTDATED,
  INITIALIZATION_FAILED,
};

struct Resources {
  // Non-owning identity, cleared at device destruction; guarded by the submission execution lock.
  reshade::api::device* adapter_device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D11Device> probed_device;
  PFun_slDLSSGetOptimalSettings* get_optimal_settings = nullptr;
  PFun_slDLSSSetOptions* set_options = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> linear_output;
  uint32_t render_width = 0u;
  uint32_t render_height = 0u;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  Model feature_model = Model::DEFAULT;
  resolution::Quality feature_quality = resolution::Quality::NATIVE_AA;
  // Whether this mod holds Streamline, and whether Streamline holds a DLSS
  // feature for the viewport.
  bool streamline_held = false;
  bool feature_created = false;
  bool probe_complete = false;
  bool history_initialized = false;
  // The frame of the last evaluation and last common-constants upload.
  uint32_t evaluated_frame = 0u;
  uint32_t last_constants_frame = 0u;
};

inline Resources resources = {};
inline std::atomic<uint32_t> snippet_version = 0u;
inline std::atomic<Availability> availability = Availability::UNCHECKED;
inline std::atomic<Model> selected_model = DEFAULT_MODEL;
inline std::array<std::atomic<uint32_t>, resolution::QUALITY_LABELS.size()> rejected_models;
inline std::atomic<bool> fatal_failure_pending = false;
inline std::atomic<bool> activation_requested = false;
inline std::atomic<bool> runtime_ready = false;
inline std::atomic<uint64_t> history_resets = 0u;
inline std::atomic<const char*> last_reset_reason = nullptr;

inline void CheckAdapter(reshade::api::device* device) {
  if (device == nullptr || resources.adapter_device != nullptr) return;
  resources.adapter_device = device;
  uint32_t vendor_id = 0u;
  if (!device->get_property(reshade::api::device_properties::vendor_id, &vendor_id)) {
    availability.store(Availability::ADAPTER_QUERY_FAILED, std::memory_order_release);
    logging::Warn("DLSS adapter vendor query failed; no DLL inspection or Streamline start");
    return;
  }
  availability.store(
      device->get_api() == reshade::api::device_api::d3d11 && vendor_id == NVIDIA_VENDOR_ID
          ? Availability::ELIGIBLE
          : Availability::GPU_UNSUPPORTED,
      std::memory_order_release);
  logging::Info("DLSS adapter gate vendor=", logging::Hex{vendor_id},
                "; DLL inspection and Streamline deferred until DLSS is requested");
}

inline uint32_t ReadDllVersion(const std::filesystem::path& path) {
  DWORD unused = 0u;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
  if (size == 0u) return 0u;
  std::vector<uint8_t> version_data(size);
  if (GetFileVersionInfoW(path.c_str(), 0u, size, version_data.data()) == FALSE) return 0u;
  VS_FIXEDFILEINFO* information = nullptr;
  UINT information_size = 0u;
  if (VerQueryValueW(
          version_data.data(),
          L"\\",
          reinterpret_cast<void**>(&information),
          &information_size)
          == FALSE
      || information == nullptr
      || information_size < sizeof(*information)) {
    return 0u;
  }
  const uint32_t major = HIWORD(information->dwFileVersionMS);
  const uint32_t minor = LOWORD(information->dwFileVersionMS) & 0xFFu;
  const uint32_t patch = HIWORD(information->dwFileVersionLS) & 0xFFu;
  return (major << 16u) | (minor << 8u) | patch;
}

inline uint32_t VersionMajor() {
  return snippet_version.load(std::memory_order_acquire) >> 16u;
}

inline uint32_t VersionMinor() {
  return (snippet_version.load(std::memory_order_acquire) >> 8u) & 0xFFu;
}

inline uint32_t VersionPatch() {
  return snippet_version.load(std::memory_order_acquire) & 0xFFu;
}

inline bool IsModelAvailable(Model model) {
  // Streamline passes the preset to the feature DLL, which offers no list of
  // the presets it accepts. Filter by the DLL's generation instead.
  if (model == Model::DEFAULT) return true;
  if ((rejected_models[static_cast<size_t>(resolution::Read().quality)].load(std::memory_order_acquire)
       & (1u << static_cast<uint32_t>(model)))
      != 0u) return false;

  const uint32_t major = VersionMajor();
  // Preserve the saved hint without inspecting the DLL before a DLSS request.
  if (major == 0u) return true;
  if (major >= 310u) {
    if (model == Model::L || model == Model::M) return major > 310u || VersionMinor() >= 7u;
    return true;
  }
  if (major == 3u && VersionMinor() >= 10u) {
    if (model == Model::L || model == Model::M) return VersionPatch() >= 7u;
    return true;
  }
  if (major >= 2u) return model == Model::E || model == Model::F;
  return false;
}

inline Model NormalizeModel(float value) {
  const auto requested = std::find_if(
      MODEL_OPTIONS.begin(),
      MODEL_OPTIONS.end(),
      [value](const ModelOption& option) { return value == static_cast<float>(option.model); });
  if (requested != MODEL_OPTIONS.end() && IsModelAvailable(requested->model)) return requested->model;
  if (IsModelAvailable(DEFAULT_MODEL)) return DEFAULT_MODEL;
  const auto fallback = std::find_if(
      MODEL_OPTIONS.begin(),
      MODEL_OPTIONS.end(),
      [](const ModelOption& option) { return IsModelAvailable(option.model); });
  return fallback == MODEL_OPTIONS.end() ? Model::DEFAULT : fallback->model;
}

inline void SetModel(Model model) {
  selected_model.store(model, std::memory_order_release);
}

inline Model GetModel() {
  return selected_model.load(std::memory_order_acquire);
}

inline const char* UnavailableReason() {
  switch (availability.load(std::memory_order_acquire)) {
    case Availability::ADAPTER_QUERY_FAILED:
      return "The rendering adapter vendor could not be identified. DLSS has not been initialized.";
    case Availability::DLL_MISSING:
      return "Add sl.interposer.dll, sl.common.dll and sl.dlss.dll from NVIDIA's Streamline SDK and nvngx_dlss.dll beside mgsvtpp.exe, then restart the game.";
    case Availability::GPU_UNSUPPORTED:
      return "DLSS is not supported on this rendering device. An NVIDIA GPU with DLSS support is required.";
    case Availability::DRIVER_OUTDATED:
      return "The NVIDIA driver does not meet the DLSS requirement.";
    case Availability::INITIALIZATION_FAILED:
      return "NVIDIA DLSS initialization or runtime failed. Check ReShade.log, the driver and DLSS DLL; restart to retry.";
    case Availability::ELIGIBLE:
    case Availability::AVAILABLE:
      return nullptr;
    case Availability::UNCHECKED:
    default:
      return "The game rendering adapter has not been identified yet.";
  }
}

inline bool ActivationPending() {
  const auto status = availability.load(std::memory_order_acquire);
  return status == Availability::UNCHECKED || status == Availability::ELIGIBLE
         || (status == Availability::AVAILABLE && !runtime_ready.load(std::memory_order_acquire));
}

inline bool ConsumeFatalFailure() {
  return fatal_failure_pending.exchange(false, std::memory_order_acq_rel);
}

inline void QueueFatalFailure() {
  runtime_ready.store(false, std::memory_order_release);
  availability.store(Availability::INITIALIZATION_FAILED, std::memory_order_release);
  fatal_failure_pending.store(true, std::memory_order_release);
}

// Frees the feature's GPU memory and the output while Streamline stays
// started, so switching back needs a new feature but no new probe.
inline bool ReleaseFeatureResources() {
  if (!resources.feature_created && resources.linear_output == nullptr) return true;
  dx12::Drain();
  if (resources.feature_created) {
    // A viewport an evaluation failed to create has nothing to free.
    if (const sl::Result result = streamline::host.free_resources(sl::kFeatureDLSS, sl::ViewportHandle(VIEWPORT)); result != sl::Result::eOk && result != sl::Result::eErrorInvalidParameter) {
      logging::Warn("NVIDIA DLSS feature release failed; retaining resources result=", static_cast<int>(result));
      QueueFatalFailure();
      return false;
    }
    resources.feature_created = false;
  }
  resources.linear_output.Reset();
  resources.render_width = 0u;
  resources.render_height = 0u;
  resources.output_width = 0u;
  resources.output_height = 0u;
  resources.feature_model = Model::DEFAULT;
  resources.history_initialized = false;
  resources.last_constants_frame = 0u;
  return true;
}

inline bool Shutdown(bool reset_probe = true) {
  runtime_ready.store(false, std::memory_order_release);
  if (!ReleaseFeatureResources()) return false;
  if (std::exchange(resources.streamline_held, false)) {
    streamline::Release(false);
  }
  resources.get_optimal_settings = nullptr;
  resources.set_options = nullptr;
  resources.device.Reset();
  if (reset_probe) {
    resources.adapter_device = nullptr;
    resources.probed_device.Reset();
    resources.probe_complete = false;
    activation_requested.store(false, std::memory_order_release);
    fatal_failure_pending.store(false, std::memory_order_release);
    snippet_version.store(0u, std::memory_order_release);
    for (auto& rejected : rejected_models) rejected.store(0u, std::memory_order_release);
    availability.store(Availability::UNCHECKED, std::memory_order_release);
  }
  return true;
}

inline bool ProbeDevice(reshade::api::device* device) {
  // Serviced only from Present after selection, never from a draw or vendor check.
  if (!activation_requested.load(std::memory_order_acquire)
      || device == nullptr || device != resources.adapter_device) return false;

  auto* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (native_device == nullptr) {
    availability.store(Availability::INITIALIZATION_FAILED, std::memory_order_release);
    return false;
  }
  if (resources.probe_complete) {
    if (resources.probed_device.Get() != native_device) return false;
    return availability.load(std::memory_order_acquire) == Availability::AVAILABLE;
  }
  if (availability.load(std::memory_order_acquire) != Availability::ELIGIBLE) return false;
  resources.probed_device = native_device;
  resources.probe_complete = true;

  const auto& directory = fsr::GetDllDirectory();
  const bool installed = !directory.empty() && std::ranges::all_of(std::initializer_list<const wchar_t*>{L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss.dll", L"nvngx_dlss.dll"}, [&directory](const wchar_t* file) {
    std::error_code error;
    return std::filesystem::is_regular_file(directory / file, error);
  });
  if (!installed) {
    availability.store(Availability::DLL_MISSING, std::memory_order_release);
    return false;
  }

  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC adapter_description = {};
  const bool has_adapter = SUCCEEDED(native_device->QueryInterface(IID_PPV_ARGS(&dxgi_device)))
                           && SUCCEEDED(dxgi_device->GetAdapter(&adapter))
                           && SUCCEEDED(adapter->GetDesc(&adapter_description));
  if (!has_adapter || adapter_description.VendorId != NVIDIA_VENDOR_ID) {
    availability.store(Availability::GPU_UNSUPPORTED, std::memory_order_release);
    return false;
  }

  snippet_version.store(ReadDllVersion(directory / L"nvngx_dlss.dll"), std::memory_order_release);
  try {
    resources.device = dx12::GetBridge(native_device).device12;
    streamline::Acquire(resources.device.Get(), false);
    resources.streamline_held = true;
    if (const sl::Result supported = streamline::IsSupported(sl::kFeatureDLSS); supported != sl::Result::eOk) {
      Availability failure = Availability::INITIALIZATION_FAILED;
      switch (supported) {
        case sl::Result::eErrorDriverOutOfDate:
          failure = Availability::DRIVER_OUTDATED;
          break;
        case sl::Result::eErrorOSOutOfDate:
        case sl::Result::eErrorNoSupportedAdapterFound:
        case sl::Result::eErrorAdapterNotSupported:
          failure = Availability::GPU_UNSUPPORTED;
          break;
        default:
          break;
      }
      logging::Warn("Streamline reports NVIDIA DLSS unsupported result=", static_cast<int>(supported));
      Shutdown(false);
      availability.store(failure, std::memory_order_release);
      return false;
    }
    streamline::FindFeatureFunction(&resources.get_optimal_settings, sl::kFeatureDLSS, "slDLSSGetOptimalSettings");
    streamline::FindFeatureFunction(&resources.set_options, sl::kFeatureDLSS, "slDLSSSetOptions");
  } catch (const std::exception& error) {
    logging::Warn("NVIDIA DLSS could not start Streamline: ", error.what());
    Shutdown(false);
    availability.store(Availability::INITIALIZATION_FAILED, std::memory_order_release);
    return false;
  }

  availability.store(Availability::AVAILABLE, std::memory_order_release);
  logging::Info("NVIDIA DLSS available through Streamline dll_version=", VersionMajor(), ".", VersionMinor(), ".", VersionPatch());
  return true;
}

inline void Destroy(reshade::api::device* device) {
  if (resources.probed_device == nullptr && resources.device == nullptr && !resources.streamline_held) return;
  if (device != nullptr
      && resources.device != nullptr
      && reinterpret_cast<ID3D11Device*>(device->get_native()) != resources.probed_device.Get()) {  // NOLINT(performance-no-int-to-ptr)
    return;
  }
  if (!Shutdown()) {
    throw std::runtime_error("NVIDIA DLSS could not release its resources");
  }
  logging::Info("released NVIDIA DLSS feature and output; Streamline released");
}

inline void InvalidateHistory() {
  resources.history_initialized = false;
}

// The options for `quality` at an output size, with `model`'s preset for
// every mode.
inline sl::DLSSOptions MakeOptions(resolution::Quality quality, uint32_t output_width, uint32_t output_height, Model model) {
  sl::DLSSOptions options;
  switch (quality) {
    case resolution::Quality::QUALITY:           options.mode = sl::DLSSMode::eMaxQuality; break;
    case resolution::Quality::BALANCED:          options.mode = sl::DLSSMode::eBalanced; break;
    case resolution::Quality::PERFORMANCE:       options.mode = sl::DLSSMode::eMaxPerformance; break;
    case resolution::Quality::ULTRA_PERFORMANCE: options.mode = sl::DLSSMode::eUltraPerformance; break;
    default:                                     options.mode = sl::DLSSMode::eDLAA; break;
  }
  options.outputWidth = output_width;
  options.outputHeight = output_height;
  const auto preset = static_cast<sl::DLSSPreset>(model);
  options.dlaaPreset = preset;
  options.qualityPreset = preset;
  options.balancedPreset = preset;
  options.performancePreset = preset;
  options.ultraPerformancePreset = preset;
  options.ultraQualityPreset = preset;
  options.colorBuffersHDR = sl::Boolean::eTrue;
  options.useAutoExposure = sl::Boolean::eFalse;
  options.preExposure = 1.f;
  options.exposureScale = 1.f;
  return options;
}

// Runs once per reconstructed scene inside the scene's single D3D12
// submission. Streamline records DLSS into that list, and the encoder follows
// it to write the shared output texture.
inline bool Dispatch(const ValidatedFrameInputs& inputs) {
  const bool succeeded = dx12::Execute(inputs, !resources.history_initialized, [&](const dx12::Evaluation& evaluation) {
    if (!runtime_ready.load(std::memory_order_acquire) || !resources.streamline_held || inputs.device != resources.adapter_device) {
      throw std::runtime_error("NVIDIA DLSS is not ready");
    }
    const auto quality = resolution::Read().quality;
    const Model model = NormalizeModel(static_cast<float>(GetModel()));
    SetModel(model);
    // Streamline creates the feature at its next evaluation after a change.
    const bool create = resources.linear_output == nullptr
                        || resources.render_width != inputs.render_width || resources.render_height != inputs.render_height
                        || resources.output_width != inputs.output.width || resources.output_height != inputs.output.height
                        || resources.feature_model != model || resources.feature_quality != quality;
    if (create) {
      if (!ReleaseFeatureResources()) throw std::runtime_error("NVIDIA DLSS feature release failed");
      resources.linear_output = dx12::compute::CreateTexture(resources.device.Get(), inputs.output.width, inputs.output.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
      streamline::Check(resources.set_options(sl::ViewportHandle(VIEWPORT), MakeOptions(quality, inputs.output.width, inputs.output.height, model)), "Set DLSS's options");
      resources.render_width = inputs.render_width;
      resources.render_height = inputs.render_height;
      resources.output_width = inputs.output.width;
      resources.output_height = inputs.output.height;
      resources.feature_model = model;
      resources.feature_quality = quality;
    }
    // The engine's frame whose lists run now; without the frame stage hooks,
    // each evaluation is a frame.
    uint32_t frame = engine::game_frame::Submitted();
    if (frame == 0u) {
      frame = resources.evaluated_frame + 1u;
    }
    resources.evaluated_frame = frame;
    if (evaluation.reset) {
      history_resets.fetch_add(1u, std::memory_order_relaxed);
      if (!resources.history_initialized && last_reset_reason.load(std::memory_order_relaxed) == nullptr) {
        last_reset_reason.store("history uninitialized", std::memory_order_relaxed);
      }
    }
    if (frame != resources.last_constants_frame) {
      const sl::Constants constants = streamline::MakeConstants(inputs.camera, inputs.render_width, inputs.render_height, evaluation.reset);
      streamline::Check(streamline::host.set_constants(constants, streamline::Frame(frame), sl::ViewportHandle(VIEWPORT)), "Give DLSS the camera");
      resources.last_constants_frame = frame;
    }

    dx12::compute::Transition(evaluation.commands, resources.linear_output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // Tags given to the evaluation hold only for it. The states are the ones
    // the textures are in; Streamline returns each to its state.
    sl::Resource color(sl::ResourceType::eTex2d, evaluation.color, static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
    sl::Resource motion(sl::ResourceType::eTex2d, evaluation.motion, static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
    sl::Resource depth(sl::ResourceType::eTex2d, evaluation.depth, static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
    sl::Resource exposure(sl::ResourceType::eTex2d, evaluation.exposure, static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
    sl::Resource output(sl::ResourceType::eTex2d, resources.linear_output.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    const sl::Extent render = {.width = inputs.render_width, .height = inputs.render_height};
    const sl::Extent exposure_extent = {.width = 1u, .height = 1u};
    const sl::ViewportHandle viewport(VIEWPORT);
    const std::array<sl::ResourceTag, 5> tags = {
        sl::ResourceTag(&color, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &render),
        sl::ResourceTag(&output, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate),
        sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &render),
        sl::ResourceTag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &render),
        sl::ResourceTag(&exposure, sl::kBufferTypeExposure, sl::ResourceLifecycle::eValidUntilEvaluate, &exposure_extent),
    };
    // Streamline takes the list as nonconstant.
    std::array<const sl::BaseStructure*, 6> evaluate_inputs = {&viewport, tags.data(), &tags[1], &tags[2], &tags[3], &tags[4]};
    // Streamline warns after a successful evaluation while VRAM is over budget.
    const auto evaluate = [&] {
      const sl::Result result = streamline::host.evaluate_feature(sl::kFeatureDLSS, streamline::Frame(frame), evaluate_inputs.data(), static_cast<uint32_t>(evaluate_inputs.size()), evaluation.commands);
      return result == sl::Result::eWarnOutOfVRAM ? sl::Result::eOk : result;
    };
    sl::Result result = evaluate();
    // A feature DLL that refuses the preset fails the feature's creation.
    if (result != sl::Result::eOk && create && model != Model::DEFAULT) {
      rejected_models[static_cast<size_t>(quality)].fetch_or(1u << static_cast<uint32_t>(model), std::memory_order_acq_rel);
      streamline::Check(resources.set_options(sl::ViewportHandle(VIEWPORT), MakeOptions(quality, inputs.output.width, inputs.output.height, Model::DEFAULT)), "Set DLSS's options");
      result = evaluate();
      if (result == sl::Result::eOk) {
        resources.feature_model = Model::DEFAULT;
        SetModel(Model::DEFAULT);
        logging::Warn("requested NVIDIA DLSS model unavailable; using DLL default");
      }
    }
    resources.feature_created = true;
    if (result != sl::Result::eOk) {
      QueueFatalFailure();
      throw std::runtime_error("D3D12 DLSS evaluation failed: " + std::to_string(static_cast<int>(result)));
    }
    if (create) {
      logging::Info("NVIDIA DLSS feature created render=", inputs.render_width, "x", inputs.render_height,
                    " output=", inputs.output.width, "x", inputs.output.height,
                    " model=", FindModelOption(resources.feature_model)->label);
    }
    dx12::compute::Transition(evaluation.commands, resources.linear_output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    dx12::Encode(evaluation, resources.linear_output.Get());
    dx12::compute::Transition(evaluation.commands, resources.linear_output.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  });
  if (succeeded) {
    if (!resources.history_initialized) {
      logging::Info("D3D12 DLSS accumulation started render=", inputs.render_width, "x", inputs.render_height,
                    " output=", inputs.output.width, "x", inputs.output.height);
    }
    resources.history_initialized = true;
  }
  return succeeded;
}

}  // namespace mgsv::reconstruction::dlss
