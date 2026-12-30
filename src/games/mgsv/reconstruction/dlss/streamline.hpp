/*
 * Copyright (C) 2026 Carlos Lopez
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_DLSS_STREAMLINE_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_DLSS_STREAMLINE_HPP_

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include <d3d12.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../rendering/camera_state.hpp"
#include "../provider_utils.hpp"
#include "sdk/streamline/include/sl.h"

static_assert(SL_VERSION_MAJOR == 2 && SL_VERSION_MINOR == 14 && SL_VERSION_PATCH == 16);

// NVIDIA's Streamline from the DLLs beside mgsvtpp.exe, shared by the DLSS
// upscaler and DLSS Frame Generation on the D3D12 bridge's device. Streamline
// starts once for the process: whichever starts it first decides which features
// load, and it shuts down when both have released it. sl.interposer.dll is never
// unloaded.
namespace mgsv::reconstruction::dlss::streamline {

// How NGX knows the mod.
inline constexpr const char* PROJECT_ID = "98dbfc11-0026-4cd1-b573-168ceb4c7bb5";
inline constexpr const char* ENGINE_VERSION = "MGSV-RenoDX-1";

inline void Check(sl::Result result, const char* operation) {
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
    reshade::log::message(type == sl::LogType::eError ? reshade::log::level::error : reshade::log::level::warning, ("MgsvStreamline: " + line).c_str());
  } catch (...) {
    return;  // Never unwind an allocation failure through Streamline.
  }
}

struct Host {
  std::shared_mutex mutex;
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
  PFun_slEvaluateFeature* evaluate_feature = nullptr;
  PFun_slFreeResources* free_resources = nullptr;
  // sl.common's handlers for its swap chain's Present, called while frame
  // generation holds no swap chain of Streamline's.
  HRESULT (*present_hook)(IDXGISwapChain*, UINT, UINT, bool&) = nullptr;
  HRESULT (*after_present_hook)(UINT) = nullptr;
  // The plugin folder's path, kept for as long as Streamline may read it.
  std::filesystem::path directory;
  const wchar_t* plugin_directory = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  // How many of the two features hold Streamline, whether it loaded frame
  // generation's features, and whether frame generation holds it.
  uint32_t users = 0u;
  bool frame_generation = false;
  bool generating = false;
};
inline Host host;

// Starts Streamline on `device`, or joins it there when it runs. With
// `frame_generation` it loads DLSS Frame Generation, Reflex and PCL besides the
// upscaler; the stand-in asks for them when it creates its output, before
// reconstruction's first Present, so then it starts first.
// Throws when Streamline cannot start; a failed call holds nothing.
inline void Acquire(ID3D12Device* device, bool frame_generation) {
  const std::unique_lock lock(host.mutex);
  if (host.users != 0u) {
    if (host.device.Get() != device) throw std::runtime_error("Streamline runs on another D3D12 device");
    if (frame_generation && !host.frame_generation) throw std::runtime_error("Streamline started without frame generation");
    host.generating = host.generating || frame_generation;
    ++host.users;
    return;
  }
  host.directory = providers::GetDllDirectory();
  host.plugin_directory = host.directory.c_str();
  if (host.module == nullptr) {
    host.module = LoadLibraryExW((host.directory / L"sl.interposer.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  }
  if (host.module == nullptr) throw std::runtime_error("sl.interposer.dll could not be loaded");
  const auto find = [](auto** function, const char* name) {
    *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(GetProcAddress(host.module, name));
    if (*function == nullptr) throw std::runtime_error(std::string("sl.interposer.dll has no ") + name);
  };
  find(&host.init, "slInit");
  find(&host.shutdown, "slShutdown");
  find(&host.set_device, "slSetD3DDevice");
  find(&host.upgrade_interface, "slUpgradeInterface");
  find(&host.get_native_interface, "slGetNativeInterface");
  find(&host.is_feature_supported, "slIsFeatureSupported");
  find(&host.get_feature_function, "slGetFeatureFunction");
  find(&host.get_new_frame_token, "slGetNewFrameToken");
  find(&host.set_constants, "slSetConstants");
  find(&host.set_tag_for_frame, "slSetTagForFrame");
  find(&host.evaluate_feature, "slEvaluateFeature");
  find(&host.free_resources, "slFreeResources");

  // Frame generation loads the upscaler only when its DLLs are there, as the
  // upscaler requires before it joins.
  std::vector<sl::Feature> features;
  if (!frame_generation || (std::filesystem::exists(host.directory / L"sl.dlss.dll") && std::filesystem::exists(host.directory / L"nvngx_dlss.dll"))) {
    features.push_back(sl::kFeatureDLSS);
  }
  if (frame_generation) {
    features.insert(features.end(), {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL});
  }
  sl::Preferences preferences;
  preferences.pathsToPlugins = &host.plugin_directory;
  preferences.numPathsToPlugins = 1u;
  preferences.logMessageCallback = OnMessage;
  // The host upgrades the interfaces Streamline has to see, tags resources
  // for a frame, and takes no plugin updates from NVIDIA's servers.
  preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
  preferences.featuresToLoad = features.data();
  preferences.numFeaturesToLoad = static_cast<uint32_t>(features.size());
  preferences.engine = sl::EngineType::eCustom;
  preferences.engineVersion = ENGINE_VERSION;
  preferences.projectId = PROJECT_ID;
  preferences.renderAPI = sl::RenderAPI::eD3D12;
  Check(host.init(preferences, sl::kSDKVersion), "Start Streamline");
  if (const sl::Result result = host.set_device(device); result != sl::Result::eOk) {
    static_cast<void>(host.shutdown());
    Check(result, "Give Streamline the D3D12 device");
  }
  // Streamline's bookkeeping, such as freeing what it released a few frames
  // before, runs in its swap chain's Present. Without frame generation none
  // presents, so the game's Presents go to sl.common's handlers for it.
  if (HMODULE common = GetModuleHandleW(L"sl.common.dll"); common != nullptr) {
    using GetPluginFunction = void*(const char*);
    if (auto* get = reinterpret_cast<GetPluginFunction*>(GetProcAddress(common, "slGetPluginFunction")); get != nullptr) {
      host.present_hook = reinterpret_cast<decltype(host.present_hook)>(get("slHookPresent"));
      host.after_present_hook = reinterpret_cast<decltype(host.after_present_hook)>(get("slHookAfterPresent"));
    }
  }
  host.device = device;
  host.frame_generation = frame_generation;
  host.generating = frame_generation;
  host.users = 1u;
}

// After the last use of what the feature recorded, and before the device is
// released. Frame generation releases after its swap chain.
inline void Release(bool frame_generation) {
  const std::unique_lock lock(host.mutex);
  if (host.users == 0u) return;
  host.generating = host.generating && !frame_generation;
  if (--host.users != 0u) return;
  host.present_hook = nullptr;
  host.after_present_hook = nullptr;
  if (const sl::Result result = host.shutdown(); result != sl::Result::eOk) {
    reshade::log::message(reshade::log::level::warning, ("MgsvStreamline: Streamline's shutdown failed with result " + std::to_string(static_cast<int>(result)) + ".").c_str());
  }
  host.device.Reset();
}

// At each Present of the game, before it.
inline void Present(IDXGISwapChain* swap_chain) {
  const std::shared_lock lock(host.mutex);
  if (host.generating || host.present_hook == nullptr || host.after_present_hook == nullptr) return;
  bool skip = false;
  static_cast<void>(host.present_hook(swap_chain, 0u, 0u, skip));
  static_cast<void>(host.after_present_hook(0u));
}

// Streamline's check that the adapter of the device it runs on supports
// `feature`.
inline sl::Result IsSupported(sl::Feature feature) {
  LUID adapter_id = host.device->GetAdapterLuid();
  sl::AdapterInfo adapter;
  adapter.deviceLUID = reinterpret_cast<uint8_t*>(&adapter_id);
  adapter.deviceLUIDSizeInBytes = sizeof(adapter_id);
  return host.is_feature_supported(feature, adapter);
}

// Finds one of a loaded feature's functions.
template <typename Function>
void FindFeatureFunction(Function** function, sl::Feature feature, const char* name) {
  void* found = nullptr;
  Check(host.get_feature_function(feature, name, found), name);
  *function = reinterpret_cast<Function*>(found);
  if (*function == nullptr) throw std::runtime_error(std::string("Streamline has no ") + name);
}

// The token of the engine's frame `frame` (engine/game_frame.hpp), which both
// features and Reflex use for it. Streamline keeps only a few tokens, so each
// is used at once.
inline const sl::FrameToken& Frame(uint32_t frame) {
  sl::FrameToken* token = nullptr;
  Check(host.get_new_frame_token(token, &frame), "Get a frame token from Streamline");
  if (token == nullptr) throw std::runtime_error("Streamline gave no frame token");
  return *token;
}

// The camera of a scene of `width` x `height` render pixels: its place, the
// projection and the reprojection to the scene before, jitter in render
// pixels, and motion in UV units without jitter. The history starts again at
// `reset` or when the scene does not reproject to the one before.
inline sl::Constants MakeConstants(const rendering::camera_state::CameraFrame& camera, uint32_t width, uint32_t height, bool reset) {
  // Streamline multiplies a row vector by a matrix stored row by row; the
  // mod's matrices multiply a column vector, so each is transposed.
  const auto transposed = [](const rendering::camera_state::Matrix4d& matrix) {
    sl::float4x4 result;
    for (uint32_t row = 0u; row < 4u; ++row) {
      result.setRow(row, sl::float4(static_cast<float>(matrix.m[0][row]), static_cast<float>(matrix.m[1][row]), static_cast<float>(matrix.m[2][row]), static_cast<float>(matrix.m[3][row])));
    }
    return result;
  };
  rendering::camera_state::Matrix4d identity;
  rendering::camera_state::Matrix4d clip_to_previous;
  for (uint32_t row = 0u; row < 4u; ++row) {
    identity.m[row][row] = 1.;
    for (uint32_t column = 0u; column < 4u; ++column) {
      clip_to_previous.m[row][column] = static_cast<double>(camera.current_to_previous_clip[(row * 4u) + column]);
    }
  }
  auto view_to_clip = rendering::camera_state::LoadColumnMajorMatrix(camera.projection.data());
  // MGSV mirrors X in its projection (projection[0] < 0), and GetPose negates
  // cameraRight to form a screen-right orthonormal basis. Flip column 0 so
  // cameraViewToClip and clipToCameraView match that basis while leaving
  // clipToPrevClip unchanged.
  if (camera.projection[0] < 0.f) {
    for (uint32_t row = 0u; row < 4u; ++row) {
      view_to_clip.m[row][0] = -view_to_clip.m[row][0];
    }
  }
  rendering::camera_state::Matrix4d clip_to_view;
  rendering::camera_state::Matrix4d previous_to_clip;
  if (!rendering::camera_state::Invert(view_to_clip, clip_to_view)) throw std::runtime_error("the camera's projection has no inverse");
  // Without a camera before this one the record holds no matrix.
  const bool reprojects = camera.camera_reprojection_valid && rendering::camera_state::Invert(clip_to_previous, previous_to_clip);
  const auto lens = rendering::camera_state::GetLens(camera);
  const auto pose = rendering::camera_state::GetPose(camera);
  sl::Constants constants;
  constants.cameraViewToClip = transposed(view_to_clip);
  constants.clipToCameraView = transposed(clip_to_view);
  constants.clipToLensClip = transposed(identity);
  constants.clipToPrevClip = transposed(reprojects ? clip_to_previous : identity);
  constants.prevClipToClip = transposed(reprojects ? previous_to_clip : identity);
  constants.jitterOffset = sl::float2(camera.jitter_uv_x * static_cast<float>(width), camera.jitter_uv_y * static_cast<float>(height));
  constants.mvecScale = sl::float2(1.f, 1.f);
  constants.cameraPinholeOffset = sl::float2(0.f, 0.f);
  constants.cameraPos = sl::float3(pose.position[0], pose.position[1], pose.position[2]);
  constants.cameraUp = sl::float3(pose.up[0], pose.up[1], pose.up[2]);
  constants.cameraRight = sl::float3(pose.right[0], pose.right[1], pose.right[2]);
  constants.cameraFwd = sl::float3(pose.forward[0], pose.forward[1], pose.forward[2]);
  constants.cameraNear = lens.near_distance;
  constants.cameraFar = lens.far_distance;
  constants.cameraFOV = lens.vertical_fov;
  constants.cameraAspectRatio = static_cast<float>(width) / static_cast<float>(height);
  constants.depthInverted = sl::Boolean::eTrue;
  constants.cameraMotionIncluded = sl::Boolean::eTrue;
  constants.motionVectors3D = sl::Boolean::eFalse;
  constants.reset = ((reset || !reprojects) ? sl::Boolean::eTrue : sl::Boolean::eFalse);
  return constants;
}

}  // namespace mgsv::reconstruction::dlss::streamline

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_DLSS_STREAMLINE_HPP_
