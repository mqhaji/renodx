// SPDX-License-Identifier: MIT
#ifndef MGSV_REFLECTIONS_RUNTIME_HPP_
#define MGSV_REFLECTIONS_RUNTIME_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <d3d11_1.h>
#include <d3d12.h>
#include <embed/shaders.h>
#include <wrl/client.h>
#include <include/reshade.hpp>

#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/nrd.hpp"
#include "../../rendering/producer_records.hpp"
#include "../../rendering/submission.hpp"
#include "../../sky/runtime.hpp"
#include "../environment_specular.hpp"
#include "../indirect_lighting_mode.hpp"
#include "probe_api.hpp"

// Enhanced reflections. The rays run before the game composes the frame, in
// the diffuse chain's D3D12 submission, which calls Prepare, Record and Finish
// (indirect/runtime.hpp): its hand-off pass writes each pixel's reflection
// material and motion, then depth mips, the GGX trace of this frame's depth
// against the previous frame's lit scene, NRD denoising and the resolve into
// the shared result follow. At the native reflection composite, BeginComposite
// schedules a D3D11 pass just before the draw. It records this frame's scene
// for the next frame's rays and marks the pixels that take the result, which
// the composite then reads.
namespace mgsv::lighting::reflections {

namespace bridge_api = rendering::d3d12_bridge;
namespace compute = rendering::d3d12_compute;
using compute::Check;
using compute::ImageView;

// The reflection passes bind the diffuse chain's geometry (b0) and camera
// history (b1), leave b2 to that chain, and add their constants (b3).
inline constexpr UINT CONSTANT_BUFFERS = 4u;

struct alignas(16) Constants {
  std::array<uint32_t, 2> size = {};
  uint32_t sample = 0u;
  uint32_t maximum_mip = 0u;
  float environment_occlusion_strength = 1.f;
  uint32_t flags = 0u;
  std::array<float, 2> padding = {};
  std::array<float, 3> hit_distance_parameters = {};  // Filled from the SDK's REBLUR defaults.
  float padding2 = 0.f;
  // Three rows of a 3x4 matrix; the fourth column is unused.
  std::array<float, 12> view_to_world = {};
};
static_assert(sizeof(Constants) == probe::CONSTANT_BYTES);

// The images this frame's passes share with D3D11 besides their own inputs:
// the result the resolve writes, the environment composition exported in the
// previous frame, the environment the light draws captured in this one, and
// the sky environment map with its level texel.
struct SharedImages {
  std::shared_ptr<specular_result::Target> result;
  std::array<bridge_api::SharedImage, 2> outputs;
  bridge_api::SharedImage environment;
  std::shared_ptr<environment_specular::Target> capture;
  bridge_api::SharedImage captured;
  sky::EnvironmentImages sky_environment;
};

// The D3D11 scene-record shader and every D3D12 stage, kept as one set. A probe
// reload either creates the entire set or leaves the current set intact.
struct Pipelines {
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> record_scene;
  compute::Pipeline mips;
  compute::Pipeline trace;
  compute::Pipeline resolve;
  compute::Pipeline integrate;

  void Create(ID3D11Device* device11, ID3D12Device* device12,
              const std::array<std::vector<uint8_t>, probe::PASS_COUNT>& shaders = {}) {
    const std::array<std::span<const uint8_t>, probe::PASS_COUNT> embedded = {
        __record_reflection_scene, __reflection_mips, __sssr_trace, __sssr_resolve, __sssr_brdf};
    std::array<std::span<const uint8_t>, probe::PASS_COUNT> code;
    for (size_t index = 0u; index < code.size(); ++index) {
      code[index] = (shaders[index].empty() ? embedded[index] : std::span<const uint8_t>(shaders[index]));
    }
    Check(device11->CreateComputeShader(code[0].data(), code[0].size(), nullptr, &record_scene), "Create reflection scene record");
    mips.Create(device12, code[1], 2u, 2u, CONSTANT_BUFFERS);
    trace.Create(device12, code[2], 12u, 4u, CONSTANT_BUFFERS);
    resolve.Create(device12, code[3], 6u, 2u, CONSTANT_BUFFERS);
    integrate.Create(device12, code[4], 0u, 1u, 0u);
  }
};

// Probe requests and status. The probe callbacks below only queue requests;
// Prepare applies them for the next reflection submission.
struct ReloadState {
  std::shared_mutex mutex;
  std::array<std::vector<uint8_t>, probe::PASS_COUNT> shaders;
  probe::Status status;
};
static ReloadState reload;
static std::atomic_bool reload_pending = false;
static std::atomic_bool denoiser_settings_pending = false;
static std::atomic_bool camera_capture_pending = false;
static std::atomic<uint64_t> nrd_submissions = 0u;
static std::atomic<uint64_t> nrd_restarts = 0u;

inline void ReadProbeStatus(probe::Status* status) {
  const std::shared_lock lock(reload.mutex);
  *status = reload.status;
  status->nrd_submissions = nrd_submissions.load(std::memory_order_relaxed);
  status->nrd_restarts = nrd_restarts.load(std::memory_order_relaxed);
}

inline bool QueueProbeReload(const probe::Request* request, probe::Status* status) {
  const std::unique_lock lock(reload.mutex);
  *status = reload.status;
  if (request->expected_revision != reload.status.revision || reload.status.pending) return false;
  try {
    std::array<std::vector<uint8_t>, probe::PASS_COUNT> shaders;
    if (!request->restore) {
      for (size_t index = 0u; index < shaders.size(); ++index) {
        const auto& code = request->shaders[index];
        if (code.data == nullptr || code.size < 32u || code.size > 16u * 1024u * 1024u) return false;
        shaders[index].assign(code.data, code.data + code.size);
      }
    }
    reload.shaders = std::move(shaders);
    ++reload.status.revision;
    reload.status.pending = true;
    reload.status.error = {};
    *status = reload.status;
    reload_pending.store(true, std::memory_order_release);
    return true;
  } catch (...) {
    // Allocation failure must not unwind through another addon's C++ runtime.
    return false;
  }
}

inline bool QueueDenoiserSettings(probe::DenoiserMode mode, probe::Status* status) {
  if (mode >= probe::DenoiserMode::COUNT) return false;
  const std::unique_lock lock(reload.mutex);
  reload.status.denoiser_mode = mode;
  ++reload.status.denoiser_revision;
  *status = reload.status;
  denoiser_settings_pending.store(true, std::memory_order_release);
  return true;
}

inline bool QueueCameraCapture(uint32_t frames, probe::Status* status) {
  if (frames == 0u || frames > probe::MAX_CAMERA_SNAPSHOTS) return false;
  const std::unique_lock lock(reload.mutex);
  if (camera_capture_pending.load(std::memory_order_relaxed)) return false;
  ++reload.status.camera_revision;
  reload.status.camera_requested = frames;
  reload.status.camera_count = 0u;
  *status = reload.status;
  camera_capture_pending.store(true, std::memory_order_release);
  return true;
}

inline void UseProbe(bool attach) {
  if (attach) {
    probe::shared.RegisterModule();
    if (probe::shared.data == nullptr) return;
    const std::unique_lock lock(probe::shared.data->mutex);
    probe::shared.data->request = QueueProbeReload;
    probe::shared.data->read = ReadProbeStatus;
    probe::shared.data->configure_denoiser = QueueDenoiserSettings;
    probe::shared.data->capture_camera = QueueCameraCapture;
  } else if (probe::shared.data != nullptr) {
    {
      const std::unique_lock lock(probe::shared.data->mutex);
      probe::shared.data->request = nullptr;
      probe::shared.data->read = nullptr;
      probe::shared.data->configure_denoiser = nullptr;
      probe::shared.data->capture_camera = nullptr;
    }
    probe::shared.UnregisterModule();
  }
}

// What the diffuse chain's hand-off prepared for one frame; the late pass at
// the reflection composite reads it.
struct PreparedFrame {
  // The frame's camera; invalid until a hand-off prepared reflections.
  reconstruction::camera_state::CameraFrame camera;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
  // The copy of the scatter's geometry constants and its bound range.
  Microsoft::WRL::ComPtr<ID3D11Buffer> geometry;
  UINT geometry_first = 0u;
  UINT geometry_count = 0u;
  std::weak_ptr<specular_result::Target> result;
  // Whether the result holds this frame's reflections.
  bool traced = false;
};

// One frame's values, set by Prepare for Record and Finish.
struct Work {
  Constants constants;
  nrd::CommonSettings denoising;
  reconstruction::camera_state::CameraFrame camera;
  float occlusion_strength = 1.f;
  int debug_view = 0;
  bool consecutive = false;
  bool use_denoiser = false;
  std::optional<probe::CameraSnapshot> camera_capture;
};

struct Runtime {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  // Descriptors do not hold COM references. Each bridge slot keeps the shared
  // images its work used alive until the slot's GPU work completes, even after
  // a native resize replaces them.
  std::array<SharedImages, bridge_api::Bridge::MAX_IN_FLIGHT> retained;
  SharedImages shared;
  // What the hand-off pass writes: view normal and roughness, F0 and
  // reflection rate, and motion with the previous view depth.
  std::array<compute::SharedInput, 3> inputs;
  // The scene the late pass records for the next frame's rays.
  compute::SharedInput scene;
  Pipelines pipelines;
  Microsoft::WRL::ComPtr<ID3D12Resource> brdf;
  // Bound in place of the sky environment map and its level while they are
  // unavailable; the trace does not read them then.
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> sky_placeholders;
  // Each depth mip cell's farthest surface; level 0 is never written or read.
  Microsoft::WRL::ComPtr<ID3D12Resource> farthest_depth;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> raw;
  Microsoft::WRL::ComPtr<ID3D12Resource> filtered;
  // NRD's packed world normal and roughness, and view depth.
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> guides;
  std::unique_ptr<rendering::denoising::Runtime> denoiser;
  PreparedFrame frame;
  Work work;
  // The camera of the last traced frame, and of the frame the scene record holds.
  reconstruction::camera_state::CameraFrame previous_camera;
  reconstruction::camera_state::CameraFrame scene_camera;
  std::weak_ptr<specular_result::Target> previous_result;
  uint32_t denoised_frame = 0u;
  uint64_t denoiser_revision = 0u;
  bool report_denoiser_submission = false;
  float previous_occlusion_strength = -1.f;
  bool denoiser_attempted = false;
  bool denoiser_usable = false;
  bool history_valid = false;
  // Set by an error while preparing or recording; reflections stay off until
  // the device ends.
  bool failed = false;
  std::array<uint32_t, 2> size = {};
  bool pipelines_ready = false;
  bool brdf_ready = false;
  uint64_t probe_revision = 0u;
  bool report_probe_submission = false;
};

// The submission execution lock keeps the lighting chain, the late pass and
// reconstruction from running at the same time.
static Runtime runtime;

// Report changes, including missing native inputs, without writing every frame.
inline void Report(const char* message, reshade::log::level level = reshade::log::level::warning) {
  static std::atomic<const char*> previous = nullptr;
  static std::atomic<uint32_t> reports = 0u;
  if (previous.exchange(message) != message && reports.fetch_add(1u) < 32u) {
    reshade::log::message(level, message);
  }
}

// The shader view of the scene depth that the late pass reads, made once per
// depth texture. It is kept here rather than on the texture,
// where the view would keep its own resource alive. The previous texture is
// released when it is replaced.
struct SceneDepthView {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;  // Null when the texture cannot be read.
};
inline SceneDepthView scene_depth_view;

inline void Destroy() {
  bridge_api::Drain();
  runtime = {};
  {
    const std::unique_lock lock(scene_depth_view.mutex);
    scene_depth_view.resource.Reset();
    scene_depth_view.view.Reset();
  }
  nrd_submissions.store(0u, std::memory_order_relaxed);
  nrd_restarts.store(0u, std::memory_order_relaxed);
  const std::unique_lock lock(reload.mutex);
  reload.status.active_revision = 0u;
  reload.status.submitted_revision = 0u;
  reload.status.live = false;
  reload.status.denoiser_submitted_revision = 0u;
  camera_capture_pending.store(false, std::memory_order_release);
  reload.status.camera_requested = reload.status.camera_count = 0u;
  denoiser_settings_pending.store(reload.status.denoiser_revision != 0u, std::memory_order_release);
}

// What the diffuse chain knows about the frame it hands to D3D12.
struct Scene {
  reshade::api::device* device = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  // The environment capture of this frame's light draws, with the G-buffer
  // views they read; null when there is none.
  std::shared_ptr<environment_specular::Target> environment;
  ID3D11ShaderResourceView* specular = nullptr;
  ID3D11ShaderResourceView* depth = nullptr;
  // The copy of the scatter's geometry constants; null when the chain reads
  // the game's buffer, which a later draw can overwrite.
  ID3D11Buffer* geometry = nullptr;
  UINT geometry_first = 0u;
  UINT geometry_count = 0u;
  reconstruction::camera_state::CameraFrame camera;
  // The camera the chain's motion leads to: the previous frame's.
  reconstruction::camera_state::CameraFrame previous;
  bool camera_valid = false;
  // Whether previous is the frame before this one, so motion leads to it.
  bool previous_valid = false;
  uint32_t sample = 0u;
  std::array<float, 2> jitter = {};
  std::array<float, 16> current_to_previous_clip = {};
  // The shared depth with its mip chain.
  ID3D12Resource* depth_pyramid = nullptr;
};

// What the hand-off pass binds for the reflections.
struct HandOff {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> palette;
  ID3D11ShaderResourceView* captured_environment = nullptr;
  std::array<ID3D11UnorderedAccessView*, 3> outputs = {};
};

// Gets this frame's reflection passes ready for the diffuse chain's
// submission. False when they cannot run; the composite then keeps the game's
// environment light.
inline bool Prepare(bridge_api::Bridge* bridge, const Scene& scene, HandOff* hand_off) {
  runtime.frame = {};
  // Logged when the reason changes. Report would alternate between this and
  // the composite's message on every frame and use up its limit.
  const auto unavailable = [](const char* reason) {
    static std::atomic<const char*> reported = nullptr;
    if (reported.exchange(reason) != reason) reshade::log::message(reshade::log::level::warning, reason);
    return false;
  };
  if (scene.environment == nullptr || scene.environment->shared == nullptr || scene.environment->material == nullptr || scene.geometry == nullptr) {
    return unavailable("MgsvReflections: missing environment capture or geometry constants; retaining environment lighting");
  }
  // The late pass matches its scene to this frame by the camera record.
  if (!scene.camera_valid) {
    return unavailable("MgsvReflections: no camera record for the scene; retaining environment lighting");
  }
  Microsoft::WRL::ComPtr<ID3D11Resource> specular;
  scene.specular->GetResource(&specular);
  uint64_t palette_generation = 0u;
  UINT bytes = sizeof(palette_generation);
  if (FAILED(specular->GetPrivateData(temporal_inputs::MATERIAL_PALETTE_GENERATION_GUID, &bytes, &palette_generation))
      || palette_generation != scene.environment->generation) {
    return unavailable("MgsvReflections: material palette does not match the scene; retaining environment lighting");
  }
  bytes = sizeof(ID3D11ShaderResourceView*);
  specular->GetPrivateData(temporal_inputs::MATERIAL_PALETTE_GUID, &bytes, hand_off->palette.ReleaseAndGetAddressOf());
  if (hand_off->palette == nullptr) {
    return unavailable("MgsvReflections: missing material palette; retaining environment lighting");
  }
  Microsoft::WRL::ComPtr<ID3D11Resource> material;
  scene.environment->material->GetResource(&material);
  const auto result = specular_result::Read(scene.device, material.Get());
  if (result == nullptr || result->width != scene.width || result->height != scene.height) {
    return unavailable("MgsvReflections: missing shared output");
  }
  // Allocate on the first scene or a resize. Other frames reuse the pipelines,
  // shared inputs, descriptors, and private ray outputs.
  if (runtime.device != bridge->device12) {
    // The bridge drains its queue before releasing an old device. A new device
    // cannot use descriptors or images from the previous one, so start over.
    runtime = {};
    runtime.device = bridge->device12;
    const std::unique_lock lock(reload.mutex);
    reload.status.active_revision = 0u;
    reload.status.submitted_revision = 0u;
    reload.status.live = false;
    reload.status.denoiser_submitted_revision = 0u;
    denoiser_settings_pending.store(reload.status.denoiser_revision != 0u, std::memory_order_release);
  }
  if (runtime.failed) return false;
  if (!runtime.pipelines_ready) {
    runtime.pipelines.Create(bridge->device11.Get(), bridge->device12.Get());
    runtime.brdf = compute::CreateTexture(bridge->device12.Get(), 128u, 128u, DXGI_FORMAT_R16G16B16A16_FLOAT);
    for (auto& placeholder : runtime.sky_placeholders) {
      placeholder = compute::CreateTexture(bridge->device12.Get(), 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    runtime.pipelines_ready = true;
  }
  if (reload_pending.exchange(false, std::memory_order_acquire)) {
    const std::unique_lock lock(reload.mutex);
    try {
      Pipelines replacement;
      replacement.Create(bridge->device11.Get(), bridge->device12.Get(), reload.shaders);
      // A probe reload may stall once: drain before releasing the old
      // pipelines or rebuilding the BRDF table. Normal frames never wait on the
      // CPU, read files, or compile shaders.
      bridge_api::Drain();
      runtime.pipelines = std::move(replacement);
      runtime.brdf_ready = false;
      runtime.history_valid = false;
      runtime.probe_revision = reload.status.revision;
      runtime.report_probe_submission = true;
      reload.status.active_revision = reload.status.revision;
      reload.status.live = !reload.shaders[0].empty();
      reshade::log::message(reshade::log::level::info, "MgsvReflections: probe shader set installed");
    } catch (const std::exception& error) {
      std::copy_n(error.what(), std::min(std::char_traits<char>::length(error.what()), reload.status.error.size() - 1u), reload.status.error.data());
      reshade::log::message(reshade::log::level::warning, "MgsvReflections: probe reload failed; current shaders retained");
    }
    reload.status.pending = false;
    reload.shaders = {};
  }
  const UINT mip_count = scene.depth_pyramid->GetDesc().MipLevels;
  if (runtime.size != std::array<uint32_t, 2>{scene.width, scene.height}) {
    bridge_api::Drain();
    auto* device12 = bridge->device12.Get();
    for (auto& input : runtime.inputs) {
      input = compute::CreateSharedInput(bridge, scene.width, scene.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    runtime.scene = compute::CreateSharedInput(bridge, scene.width, scene.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    runtime.farthest_depth = compute::CreateTexture(device12, scene.width, scene.height, DXGI_FORMAT_R32_FLOAT, static_cast<UINT16>(mip_count));
    for (auto& texture : runtime.raw) {
      texture = compute::CreateTexture(device12, scene.width, scene.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    runtime.filtered = compute::CreateTexture(device12, scene.width, scene.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    runtime.guides[0] = compute::CreateTexture(device12, scene.width, scene.height, DXGI_FORMAT_R10G10B10A2_UNORM);
    runtime.guides[1] = compute::CreateTexture(device12, scene.width, scene.height, DXGI_FORMAT_R32_FLOAT);
    runtime.size = {scene.width, scene.height};
    runtime.history_valid = false;
    runtime.scene_camera = {};
  }
  // Import the images shared with D3D11 before recording, so a failed import
  // cannot leave a pass half recorded.
  if (runtime.shared.result != result) {
    SharedImages shared = {.result = result};
    for (size_t index = 0u; index < shared.outputs.size(); ++index) {
      const auto& image = result->images[index];
      D3D11_TEXTURE2D_DESC description = {};
      image.texture->GetDesc(&description);
      shared.outputs[index] = bridge_api::SharedImage(bridge->device11.Get(), bridge->device12.Get(), image.texture.Get(), description,
                                                      D3D11_BIND_UNORDERED_ACCESS, image.shared.get(), &bridge->statistics.image_imports);
      if (!shared.outputs[index].direct) throw std::runtime_error("Reflection output must be directly shared");
    }
    D3D11_TEXTURE2D_DESC description = {};
    result->environment.texture->GetDesc(&description);
    shared.environment = bridge_api::SharedImage(bridge->device11.Get(), bridge->device12.Get(), result->environment.texture.Get(), description,
                                                 D3D11_BIND_SHADER_RESOURCE, result->environment.shared.get(), &bridge->statistics.image_imports);
    if (!shared.environment.direct) throw std::runtime_error("Reflection environment must be directly shared");
    shared.capture = std::move(runtime.shared.capture);
    shared.captured = std::move(runtime.shared.captured);
    runtime.shared = std::move(shared);
  }
  if (runtime.shared.capture != scene.environment) {
    D3D11_TEXTURE2D_DESC description = {};
    scene.environment->texture->GetDesc(&description);
    runtime.shared.captured = bridge_api::SharedImage(bridge->device11.Get(), bridge->device12.Get(), scene.environment->texture.Get(), description,
                                                      D3D11_BIND_SHADER_RESOURCE, scene.environment->shared.get(), &bridge->statistics.image_imports);
    if (!runtime.shared.captured.direct) throw std::runtime_error("Environment capture must be directly shared");
    runtime.shared.capture = scene.environment;
  }
  runtime.shared.sky_environment = sky::ReadEnvironment();
  // Create NRD once; Enhanced indirect lighting runs only when its DLL loads. If
  // creation fails, log a warning once and use the raw, undenoised estimate
  // instead of retrying every frame.
  if (!runtime.denoiser_attempted) {
    runtime.denoiser_attempted = true;
    try {
      auto denoiser = std::make_unique<rendering::denoising::Runtime>();
      denoiser->Create(bridge->device12.Get(), nrd::Denoiser::REBLUR_SPECULAR, rendering::denoising::DefaultSettings());
      runtime.denoiser = std::move(denoiser);
      runtime.denoiser_usable = true;
    } catch (const std::exception& error) {
      reshade::log::message(reshade::log::level::warning, error.what());
    }
  }
  if (runtime.denoiser_usable && runtime.denoiser->size != runtime.size) {
    try {
      runtime.denoiser->Resize(bridge->device12.Get(), scene.width, scene.height);
    } catch (const std::exception& error) {
      runtime.denoiser_usable = false;
      reshade::log::message(reshade::log::level::warning, error.what());
    }
  }
  if (runtime.denoiser_usable && denoiser_settings_pending.exchange(false, std::memory_order_acquire)) {
    probe::Status requested;
    ReadProbeStatus(&requested);
    nrd::ReblurSettings settings = rendering::denoising::DefaultSettings();
    switch (requested.denoiser_mode) {
      case probe::DenoiserMode::DEFAULT:
      case probe::DenoiserMode::NO_STABILIZATION:  // The default since the stabilization pass was dropped.
        break;
      case probe::DenoiserMode::SPATIAL_ONLY:
        settings.maxAccumulatedFrameNum = 0u;
        settings.maxFastAccumulatedFrameNum = 0u;
        settings.historyFixFrameNum = 0u;
        break;
      case probe::DenoiserMode::TRACKING_PREPASS_ONLY:
        settings.usePrepassOnlyForSpecularMotionEstimation = true;
        break;
      case probe::DenoiserMode::SHORT_HISTORY:
        settings.maxAccumulatedFrameNum = 6u;
        settings.maxFastAccumulatedFrameNum = 1u;
        settings.historyFixFrameNum = 0u;
        break;
      default:
        throw std::runtime_error("Invalid probe denoiser mode");
    }
    try {
      runtime.denoiser->Configure(settings);
      runtime.denoiser_revision = requested.denoiser_revision;
      runtime.report_denoiser_submission = true;
      reshade::log::message(reshade::log::level::info, "MgsvReflections: probe denoiser settings applied; history restarted");
    } catch (const std::exception& error) {
      runtime.denoiser_usable = false;
      reshade::log::message(reshade::log::level::warning, error.what());
    }
    runtime.history_valid = false;
    // These are diagnostic requests, not saved settings. The settings reach
    // the GPU as per-submission constants, so changing them needs no queue drain.
  }

  auto& work = runtime.work;
  work = {.camera = scene.camera,
          .occlusion_strength = material_inputs::controls->specular_occlusion_strength,
          .debug_view = static_cast<int>(material_inputs::controls->indirect_lighting_debug_view)};
  const auto& camera = scene.camera;
  // The previous frame's scene record and environment can be read when the
  // late pass recorded them for the camera the chain's motion leads to.
  const bool previous_scene = scene.previous_valid && runtime.scene_camera.valid
                              && runtime.scene_camera.reservation == scene.previous.reservation
                              && runtime.scene_camera.owner_generation == scene.previous.owner_generation
                              && runtime.previous_result.lock() == result;
  // NRD's history continues from the last traced frame when that was the
  // previous frame.
  work.consecutive = scene.previous_valid && runtime.history_valid
                     && runtime.previous_camera.reservation == scene.previous.reservation
                     && runtime.previous_camera.owner_generation == scene.previous.owner_generation
                     && runtime.previous_camera.reset_generation == scene.previous.reset_generation
                     && runtime.previous_result.lock() == result
                     && work.occlusion_strength == runtime.previous_occlusion_strength;
  work.use_denoiser = runtime.denoiser_usable;
  work.constants = {.size = runtime.size,
                    .sample = scene.sample,
                    .maximum_mip = mip_count - 1u,
                    .environment_occlusion_strength = work.occlusion_strength,
                    .flags = (work.debug_view == 17 && work.use_denoiser ? 2u : 0u) | (previous_scene ? 4u : 0u)
                             | (runtime.shared.sky_environment.map != nullptr ? 8u : 0u) | (work.debug_view == 19 ? 16u : 0u)};
  const nrd::ReblurSettings denoiser_settings = rendering::denoising::DefaultSettings();
  work.constants.hit_distance_parameters = {denoiser_settings.hitDistanceParameters.A, denoiser_settings.hitDistanceParameters.B, denoiser_settings.hitDistanceParameters.C};
  // The view rotation's transpose: camera.view is column-major, so its first
  // three columns, read as rows, are the inverse rotation's rows.
  for (uint32_t row = 0u; row < 3u; ++row) {
    std::copy_n(camera.view.begin() + (row * 4u), 3u, work.constants.view_to_world.begin() + (row * 4u));
  }
  rendering::denoising::SetCameras(&work.denoising, camera, work.consecutive ? runtime.previous_camera : camera, runtime.size);
  for (size_t axis = 0u; axis < 2u; ++axis) {
    work.denoising.resourceSize[axis] = work.denoising.resourceSizePrev[axis] = work.denoising.rectSize[axis] = work.denoising.rectSizePrev[axis] = static_cast<uint16_t>(runtime.size[axis]);
  }
  work.denoising.frameIndex = runtime.denoised_frame;
  work.denoising.enableValidation = (work.constants.flags & 2u) != 0u;
  work.denoising.accumulationMode = work.consecutive ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::CLEAR_AND_RESTART;
  if (work.use_denoiser && camera_capture_pending.load(std::memory_order_acquire)) {
    // A bounded CPU snapshot with no GPU readback. Its scene sample matches it
    // with the scene constants the hand-off pass copies on the GPU.
    auto& capture = work.camera_capture.emplace();
    capture.scene = camera.scene;
    capture.owner_generation = camera.owner_generation;
    capture.reservation = camera.reservation;
    capture.publication = camera.publication_sequence;
    capture.sample = scene.sample;
    capture.size = runtime.size;
    capture.jitter = scene.jitter;
    capture.source_projection = camera.projection;
    capture.source_view = camera.view;
    const auto& previous = (work.consecutive ? runtime.previous_camera : camera);
    capture.source_previous_projection = previous.projection;
    capture.source_previous_view = previous.view;
    capture.native_previous_projection = camera.native_previous_projection;
    capture.native_previous_view = camera.native_previous_view;
    capture.native_history_available = camera.native_history_available;
    std::ranges::copy(work.denoising.viewToClipMatrix, capture.nrd_projection.begin());
    std::ranges::copy(work.denoising.worldToViewMatrix, capture.nrd_view.begin());
    std::ranges::copy(work.denoising.viewToClipMatrixPrev, capture.nrd_previous_projection.begin());
    std::ranges::copy(work.denoising.worldToViewMatrixPrev, capture.nrd_previous_view.begin());
    capture.current_to_previous_clip = scene.current_to_previous_clip;
  }
  hand_off->captured_environment = scene.environment->srv.Get();
  for (size_t index = 0u; index < hand_off->outputs.size(); ++index) {
    hand_off->outputs[index] = runtime.inputs[index].uav.Get();
  }
  runtime.frame = {.camera = camera,
                   .depth = scene.depth,
                   .geometry = scene.geometry,
                   .geometry_first = scene.geometry_first,
                   .geometry_count = scene.geometry_count,
                   .result = result};
  return true;
}

// Records the reflection passes prepared for this frame into the diffuse
// chain's command list. buffers holds that chain's constant addresses; noise
// is its 32 stacked noise layers.
inline void Record(bridge_api::Bridge* bridge, const bridge_api::Dispatch& dispatch, compute::Frame* arena,
                   std::span<const D3D12_GPU_VIRTUAL_ADDRESS> buffers, ID3D12Resource* depth, ID3D12Resource* noise) {
  auto& work = runtime.work;
  auto& shared = runtime.retained[dispatch.slot_index];
  shared = runtime.shared;
  const std::array<D3D12_GPU_VIRTUAL_ADDRESS, CONSTANT_BUFFERS> constants = {buffers[0], buffers[1], 0u, arena->Upload(&work.constants, sizeof(work.constants))};
  const auto pass = [&](const compute::Pipeline& pipeline, std::span<const ImageView> inputs, std::span<const ImageView> outputs, UINT width, UINT height) {
    compute::DispatchPass(bridge->device12.Get(), dispatch.commands, arena, pipeline, constants, inputs, outputs, width, height);
  };
  if (!runtime.brdf_ready) {
    const std::array<ImageView, 1> outputs = {{{.resource = runtime.brdf.Get()}}};
    compute::DispatchPass(bridge->device12.Get(), dispatch.commands, arena, runtime.pipelines.integrate, {}, {}, outputs, 128u, 128u);
  }
  const UINT mip_count = work.constants.maximum_mip + 1u;
  for (UINT mip = 1u; mip < mip_count; ++mip) {
    const std::array<ImageView, 2> srvs = {{{.resource = depth, .mip = mip - 1u}, {.resource = runtime.farthest_depth.Get(), .mip = mip - 1u}}};
    const std::array<ImageView, 2> uavs = {{{.resource = depth, .mip = mip}, {.resource = runtime.farthest_depth.Get(), .mip = mip}}};
    pass(runtime.pipelines.mips, srvs, uavs, std::max(runtime.size[0] >> mip, 1u), std::max(runtime.size[1] >> mip, 1u));
  }
  dispatch.Mark("reflection depth mips");
  const bool sky_environment = shared.sky_environment.map != nullptr;
  const std::array<ImageView, 12> trace_inputs = {{
      {.resource = depth, .mip = 0u, .mips = mip_count},
      {.resource = runtime.scene.image.resource.Get()},
      {.resource = runtime.inputs[0].image.resource.Get()},
      {.resource = runtime.inputs[1].image.resource.Get()},
      {.resource = runtime.brdf.Get()},
      {.resource = noise},
      {.resource = shared.environment.resource.Get()},
      {.resource = runtime.farthest_depth.Get(), .mip = 0u, .mips = mip_count},
      {.resource = runtime.inputs[2].image.resource.Get()},
      {.resource = shared.captured.resource.Get()},
      {.resource = sky_environment ? shared.sky_environment.map.Get() : runtime.sky_placeholders[0].Get(), .mip = 0u, .mips = sky_environment ? sky::ENVIRONMENT_MIPS : 1u},
      {.resource = sky_environment ? shared.sky_environment.level.Get() : runtime.sky_placeholders[1].Get()},
  }};
  const std::array<ImageView, 4> trace_outputs = {{{.resource = runtime.raw[0].Get()}, {.resource = runtime.raw[1].Get()}, {.resource = runtime.guides[0].Get()}, {.resource = runtime.guides[1].Get()}}};
  pass(runtime.pipelines.trace, trace_inputs, trace_outputs, runtime.size[0], runtime.size[1]);
  dispatch.Mark("reflection trace");
  if (work.use_denoiser) {
    std::array<ID3D12Resource*, rendering::denoising::Runtime::RESOURCE_COUNT> resources = {};
    resources[static_cast<size_t>(nrd::ResourceType::IN_MV)] = runtime.inputs[2].image.resource.Get();
    resources[static_cast<size_t>(nrd::ResourceType::IN_NORMAL_ROUGHNESS)] = runtime.guides[0].Get();
    resources[static_cast<size_t>(nrd::ResourceType::IN_VIEWZ)] = runtime.guides[1].Get();
    resources[static_cast<size_t>(nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST)] = runtime.raw[0].Get();
    resources[static_cast<size_t>(nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST)] = runtime.filtered.Get();
    if (work.denoising.enableValidation) resources[static_cast<size_t>(nrd::ResourceType::OUT_VALIDATION)] = shared.outputs[1].resource.Get();
    const auto captured_bytes = runtime.denoiser->Record(bridge->device12.Get(), dispatch.commands, arena, work.denoising, resources,
                                                         work.camera_capture ? std::as_writable_bytes(std::span(work.camera_capture->sdk_constants)) : std::span<std::byte>{},
                                                         dispatch.timing);
    if (work.camera_capture) {
      work.camera_capture->sdk_constant_bytes = captured_bytes;
    }
  }
  const std::array<ImageView, 6> resolve_inputs = {{
      {.resource = work.use_denoiser && work.debug_view != 16 ? runtime.filtered.Get() : runtime.raw[0].Get()},
      {.resource = runtime.raw[1].Get()},
      {.resource = runtime.inputs[0].image.resource.Get()},
      {.resource = runtime.inputs[1].image.resource.Get()},
      {.resource = depth},
      {.resource = runtime.brdf.Get()},
  }};
  const std::array<ImageView, 2> resolve_outputs = {{{.resource = shared.outputs[0].resource.Get()}, {.resource = shared.outputs[1].resource.Get()}}};
  pass(runtime.pipelines.resolve, resolve_inputs, resolve_outputs, runtime.size[0], runtime.size[1]);
  dispatch.Mark("reflection resolve");
}

// After the diffuse chain's submission: traced says whether this frame's
// reflection passes were recorded and submitted, failed whether preparing or
// recording them raised an error. An error ends the reflections: it would
// repeat every frame and take the diffuse submission with it, and after a
// partially recorded NRD sequence its pool state cannot be trusted. The
// allocations stay until the device ends.
inline void Finish(bool traced, bool failed) {
  auto& work = runtime.work;
  if (failed) {
    runtime.failed = true;
  }
  if (!traced) {
    runtime.history_valid = false;
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::warning, "MgsvReflections: submission unavailable; using native environment lighting");
    }
    return;
  }
  runtime.frame.traced = true;
  runtime.history_valid = work.use_denoiser;
  runtime.previous_camera = work.camera;
  runtime.previous_result = runtime.shared.result;
  runtime.previous_occlusion_strength = work.occlusion_strength;
  if (work.camera_capture) {
    const std::unique_lock lock(reload.mutex);
    if (reload.status.camera_count < reload.status.camera_requested) {
      reload.status.cameras[reload.status.camera_count++] = *work.camera_capture;
      camera_capture_pending.store(reload.status.camera_count < reload.status.camera_requested, std::memory_order_release);
    }
  }
  if (work.use_denoiser) {
    ++runtime.denoised_frame;
    nrd_submissions.fetch_add(1u, std::memory_order_relaxed);
    if (!work.consecutive) nrd_restarts.fetch_add(1u, std::memory_order_relaxed);
    if (runtime.report_denoiser_submission) {
      const std::unique_lock lock(reload.mutex);
      reload.status.denoiser_submitted_revision = runtime.denoiser_revision;
      runtime.report_denoiser_submission = false;
    }
  }
  if (runtime.report_probe_submission) {
    const std::unique_lock lock(reload.mutex);
    reload.status.submitted_revision = runtime.probe_revision;
    runtime.report_probe_submission = false;
  }
  runtime.brdf_ready = true;
  Report(work.use_denoiser ? "MgsvReflections: GGX reflections traced before composition and denoised with NRD"
                           : "MgsvReflections: raw GGX reflections submitted; NRD unavailable",
         reshade::log::level::info);
}

struct __declspec(uuid("1EE8B040-9DA4-48C3-B2F7-072AC1B4E522")) CompositeState {
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 4> previous;
  bool active = false;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) { cmd_list->create_private_data<CompositeState>(); }
inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) { cmd_list->destroy_private_data<CompositeState>(); }
inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* state = cmd_list->get_private_data<CompositeState>()) *state = {};
}

// Runs at the native reflection composite, which still writes the scene. Insert
// the late pass just before it, after sky and forward lighting have drawn, and
// bind the result at t18-t21 for the composite to read.
inline bool BeginComposite(reshade::api::command_list* cmd_list) {
  if (!UsesEnhancedIndirectLighting()) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> material;
  context->PSGetShaderResources(0u, 1u, &source);
  context->PSGetShaderResources(2u, 1u, &material);
  Microsoft::WRL::ComPtr<ID3D11Resource> material_resource;
  if (material != nullptr) material->GetResource(&material_resource);
  auto result = specular_result::Read(cmd_list->get_device(), material_resource.Get());
  // The late scene must cover the same pixel grid as the G-buffer.
  if (source != nullptr && result != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    D3D11_TEXTURE2D_DESC description = {};
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
    source->GetResource(&resource);
    source->GetDesc(&view);
    if (SUCCEEDED(resource.As(&texture))) texture->GetDesc(&description);
    if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0u
        || description.Width != result->width || description.Height != result->height
        || description.SampleDesc.Count != 1u || description.ArraySize != 1u
        || (view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && view.Format != DXGI_FORMAT_R32G32B32A32_FLOAT)) {
      source.Reset();
      Report("MgsvReflections: late scene format or pixel grid does not match the G-buffer");
    }
  }
  auto* state = cmd_list->get_private_data<CompositeState>();
  if (state == nullptr) return true;
  std::array<ID3D11ShaderResourceView*, 4> outputs = {};
  if (result != nullptr) {
    // Bound readiness tells the composite this view's native trace was
    // canceled. If the late scene is unusable, readiness stays unavailable and
    // the scene is left unchanged instead of exposing the canceled trace.
    outputs[3] = result->ready.srv.Get();
  }
  if (source != nullptr && result != nullptr) {
    outputs = {result->images[0].srv.Get(), result->images[1].srv.Get(), result->environment.srv.Get(), result->ready.srv.Get()};
    // The depth bound to this draw is the scene depth: the G-buffer depth the
    // engine copies after composition, made nearer by every forward draw since
    // that wrote depth. The late pass compares the two to find pixels a forward
    // layer covers. Without a readable view it treats every pixel as uncovered.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
    context->OMGetRenderTargets(0u, nullptr, &depth_target);
    if (depth_target == nullptr) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) reshade::log::message(reshade::log::level::warning, "MgsvReflections: no depth target at the reflection composite; forward layers do not exclude reflection receivers");
    } else {
      Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
      depth_target->GetResource(&depth_resource);
      const std::unique_lock lock(scene_depth_view.mutex);
      if (scene_depth_view.resource != depth_resource) {
        scene_depth_view.resource = depth_resource;
        scene_depth_view.view.Reset();
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        D3D11_TEXTURE2D_DESC description = {};
        if (SUCCEEDED(depth_resource.As(&texture))) texture->GetDesc(&description);
        // Typeless depth storage permits a typed view of the depth plane.
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        switch (description.Format) {
          case DXGI_FORMAT_R32G8X24_TYPELESS: format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
          case DXGI_FORMAT_R24G8_TYPELESS:    format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
          case DXGI_FORMAT_R32_TYPELESS:      format = DXGI_FORMAT_R32_FLOAT; break;
          default:                            break;
        }
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        depth_resource->GetDevice(&device);
        const D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u}};
        if (format == DXGI_FORMAT_UNKNOWN || (description.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0u
            || description.Width != result->width || description.Height != result->height
            || description.SampleDesc.Count != 1u || description.ArraySize != 1u
            || FAILED(device->CreateShaderResourceView(depth_resource.Get(), &view, &scene_depth_view.view))) {
          Report("MgsvReflections: scene depth is not readable on the G-buffer's pixel grid; forward layers do not exclude reflection receivers");
        }
      }
      scene_depth = scene_depth_view.view;
    }
    const auto record_scene = [source, result, scene_depth](auto* submitted, const rendering::submission::Execution&) {
      auto* context = reinterpret_cast<ID3D11DeviceContext*>(submitted->get_native());  // NOLINT(performance-no-int-to-ptr)
      // Clear readiness first, so a frame that was not traced keeps native
      // environment light and never exposes the canceled trace's old texture.
      const std::array<float, 4> fallback = {};
      context->ClearUnorderedAccessViewFloat(result->ready.uav.Get(), fallback.data());
      // Match this scene with the frame the hand-off prepared at submission,
      // not at worker recording time.
      const auto owner = engine::views::GetScope().owner;
      const auto camera = reconstruction::camera_state::GetForCapture();
      const auto& frame = runtime.frame;
      if (!frame.camera.valid || !camera.valid || camera.scene != owner.scene || camera.owner_generation != owner.generation
          || camera.reservation != frame.camera.reservation || camera.scene != frame.camera.scene
          || camera.owner_generation != frame.camera.owner_generation || frame.result.lock() != result) {
        Report("MgsvReflections: late scene has no matching hand-off; retaining native fallback");
        return;
      }
      const auto saved = rendering::d3d11_compute_state::Capture(submitted);
      Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
      auto* geometry = frame.geometry.Get();
      if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
        ranged->CSSetConstantBuffers1(0u, 1u, &geometry, &frame.geometry_first, &frame.geometry_count);
      } else {
        context->CSSetConstantBuffers(0u, 1u, &geometry);
      }
      std::array<ID3D11ShaderResourceView*, 4> inputs = {source.Get(), frame.depth.Get(), scene_depth.Get(), result->environment.srv.Get()};
      std::array<ID3D11UnorderedAccessView*, 2> outputs = {runtime.scene.uav.Get(), frame.traced ? result->ready.uav.Get() : nullptr};
      context->CSSetShader(runtime.pipelines.record_scene.Get(), nullptr, 0u);
      context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      context->Dispatch((result->width + 7u) / 8u, (result->height + 7u) / 8u, 1u);
      inputs.fill(nullptr);
      outputs.fill(nullptr);
      context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      rendering::d3d11_compute_state::Restore(submitted, saved);
      runtime.scene_camera = frame.camera;
    };
    if (!rendering::submission::Schedule(cmd_list, {.run = record_scene})) {
      // native_chain::OnTrace already cleared readiness in GPU order, so the
      // composite keeps environment light.
      Report("MgsvReflections: could not insert work at native reflection composition");
    }
  } else {
    Report("MgsvReflections: missing late scene or reflection material target");
  }
  // Scheduling can close the command list recorded so far and reset its
  // private data. Save the displaced inputs afterward, so EndComposite can
  // always restore them.
  std::array<ID3D11ShaderResourceView*, 4> previous = {};
  context->PSGetShaderResources(18u, static_cast<UINT>(previous.size()), previous.data());
  for (size_t index = 0u; index < previous.size(); ++index) state->previous[index].Attach(previous[index]);
  state->active = true;
  context->PSSetShaderResources(18u, static_cast<UINT>(outputs.size()), outputs.data());
  return true;
}

inline void EndComposite(reshade::api::command_list* cmd_list) {
  auto* state = cmd_list->get_private_data<CompositeState>();
  if (state == nullptr || !state->active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11ShaderResourceView*, 4> previous = {};
  for (size_t index = 0u; index < previous.size(); ++index) previous[index] = state->previous[index].Get();
  context->PSSetShaderResources(18u, static_cast<UINT>(previous.size()), previous.data());
  *state = {};
}

}  // namespace mgsv::lighting::reflections
#endif
