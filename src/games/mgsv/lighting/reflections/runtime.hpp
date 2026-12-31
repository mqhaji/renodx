// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_RUNTIME_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../atmosphere/sky/environment.hpp"
#include "../../materials/brdf_lut.hpp"
#include "../../rendering/camera_state.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/nrd.hpp"
#include "../../rendering/producer_records.hpp"
#include "environment_specular.hpp"
#include "probe.hpp"
#include "probe_api.hpp"
#include "result.hpp"

// Enhanced reflections. The rays run before the game composes the frame, in
// the diffuse chain's D3D12 submission, which calls Prepare, Record and Finish
// (indirect/chain.hpp): its hand-off pass writes each pixel's reflection
// material and motion, then depth mips, the GGX trace of this frame's depth
// against the previous frame's lit scene, NRD denoising and the resolve into
// the shared result follow. The game's reflection composite then reads the
// result (composite.hpp).
namespace mgsv::lighting::reflections {

namespace bridge_api = rendering::d3d12_bridge;
namespace compute = rendering::d3d12_compute;
using compute::Check;
using compute::ImageView;

// The reflection passes bind the diffuse chain's geometry (b0), camera history
// (b1) and exposure (b4), leave b2 to that chain, and add their constants (b3).
inline constexpr UINT CONSTANT_BUFFERS = 5u;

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
  std::shared_ptr<reflections::result::Target> result;
  std::array<bridge_api::SharedImage, 2> outputs;
  bridge_api::SharedImage environment;
  std::shared_ptr<environment_specular::Target> capture;
  bridge_api::SharedImage captured;
  atmosphere::sky::EnvironmentImages sky_environment;
  Microsoft::WRL::ComPtr<ID3D12Resource> brdf_lut;
};

// The D3D11 scene-record shader and every D3D12 stage, kept as one set. A probe
// reload either creates the entire set or leaves the current set intact.
struct Pipelines {
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> record_scene;
  compute::Pipeline mips;
  compute::Pipeline trace;
  compute::Pipeline resolve;

  void Create(ID3D11Device* device11, ID3D12Device* device12,
              const std::array<std::vector<uint8_t>, probe::PASS_COUNT>& shaders = {}) {
    const std::array<std::span<const uint8_t>, probe::PASS_COUNT> embedded = {
        __record_reflection_scene, __reflection_mips, __sssr_trace, __sssr_resolve};
    std::array<std::span<const uint8_t>, probe::PASS_COUNT> code;
    for (size_t index = 0u; index < code.size(); ++index) {
      code[index] = (shaders[index].empty() ? embedded[index] : std::span<const uint8_t>(shaders[index]));
    }
    Check(device11->CreateComputeShader(code[0].data(), code[0].size(), nullptr, &record_scene), "Create reflection scene record");
    mips.Create(device12, code[1], 2u, 2u, CONSTANT_BUFFERS);
    trace.Create(device12, code[2], 13u, 4u, CONSTANT_BUFFERS);
    resolve.Create(device12, code[3], 6u, 3u, CONSTANT_BUFFERS);
  }
};

// What the diffuse chain's hand-off prepared for one frame; the late pass at
// the reflection composite reads it.
struct PreparedFrame {
  // The frame's camera; invalid until a hand-off prepared reflections.
  rendering::camera_state::CameraFrame camera;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
  // The copy of the scatter's geometry constants and its bound range.
  Microsoft::WRL::ComPtr<ID3D11Buffer> geometry;
  UINT geometry_first = 0u;
  UINT geometry_count = 0u;
  std::weak_ptr<reflections::result::Target> result;
  // Whether the result holds this frame's reflections.
  bool traced = false;
};

// One frame's values, set by Prepare for Record and Finish.
struct Work {
  Constants constants;
  nrd::CommonSettings denoising;
  rendering::camera_state::CameraFrame camera;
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
  // Bound in place of the sky environment map and its level while they are
  // unavailable; the trace does not read them then.
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> sky_placeholders;
  // Each depth mip cell's farthest surface; level 0 is never written or read.
  Microsoft::WRL::ComPtr<ID3D12Resource> farthest_depth;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> raw;
  Microsoft::WRL::ComPtr<ID3D12Resource> filtered;
  // The material response each pixel had in the last traced frame.
  Microsoft::WRL::ComPtr<ID3D12Resource> response;
  // NRD's packed world normal and roughness, and view depth.
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> guides;
  std::unique_ptr<rendering::denoising::Runtime> denoiser;
  PreparedFrame frame;
  Work work;
  // The camera of the last traced frame, and of the frame the scene record holds.
  rendering::camera_state::CameraFrame previous_camera;
  rendering::camera_state::CameraFrame scene_camera;
  std::weak_ptr<reflections::result::Target> previous_result;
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

inline void Destroy() {
  bridge_api::Drain();
  runtime = {};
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
  rendering::camera_state::CameraFrame camera;
  // The camera the chain's motion leads to: the previous frame's.
  rendering::camera_state::CameraFrame previous;
  bool camera_valid = false;
  // Whether previous is the frame before this one, so motion leads to it.
  bool previous_valid = false;
  uint32_t sample = 0u;
  std::array<float, 2> jitter = {};
  std::array<float, 16> current_to_previous_clip = {};
  // The shared depth with its mip chain.
  ID3D12Resource* depth_pyramid = nullptr;
  float occlusion_strength = 1.f;
  int debug_view = 0;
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
  hand_off->palette = rendering::producer_records::ReadMaterialPalette(specular.Get(), scene.environment->generation);
  if (hand_off->palette == nullptr) {
    return unavailable("MgsvReflections: missing material palette; retaining environment lighting");
  }
  Microsoft::WRL::ComPtr<ID3D11Resource> material;
  scene.environment->material->GetResource(&material);
  const auto result = reflections::result::Read(scene.device, material.Get());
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
  if (!materials::brdf_lut::EnsureCreated(bridge->device11.Get())) {
    return unavailable("MgsvReflections: specular BRDF LUT unavailable; retaining environment lighting");
  }
  const auto brdf_lut = materials::brdf_lut::GetD3D12Resource(bridge->device11.Get());
  if (brdf_lut == nullptr) {
    return unavailable("MgsvReflections: specular BRDF LUT unavailable; retaining environment lighting");
  }
  if (!runtime.pipelines_ready) {
    runtime.pipelines.Create(bridge->device11.Get(), bridge->device12.Get());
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
      // pipelines. Normal frames never wait on the CPU, read files, or compile
      // shaders.
      bridge_api::Drain();
      runtime.pipelines = std::move(replacement);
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
    runtime.response = compute::CreateTexture(device12, scene.width, scene.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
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
                                                      D3D11_BIND_UNORDERED_ACCESS, image.shared.get());
      if (!shared.outputs[index].direct) throw std::runtime_error("Reflection output must be directly shared");
    }
    D3D11_TEXTURE2D_DESC description = {};
    result->environment.texture->GetDesc(&description);
    shared.environment = bridge_api::SharedImage(bridge->device11.Get(), bridge->device12.Get(), result->environment.texture.Get(), description,
                                                 D3D11_BIND_SHADER_RESOURCE, result->environment.shared.get());
    if (!shared.environment.direct) throw std::runtime_error("Reflection environment must be directly shared");
    shared.capture = std::move(runtime.shared.capture);
    shared.captured = std::move(runtime.shared.captured);
    runtime.shared = std::move(shared);
  }
  if (runtime.shared.capture != scene.environment) {
    D3D11_TEXTURE2D_DESC description = {};
    scene.environment->texture->GetDesc(&description);
    runtime.shared.captured = bridge_api::SharedImage(bridge->device11.Get(), bridge->device12.Get(), scene.environment->texture.Get(), description,
                                                      D3D11_BIND_SHADER_RESOURCE, scene.environment->shared.get());
    if (!runtime.shared.captured.direct) throw std::runtime_error("Environment capture must be directly shared");
    runtime.shared.capture = scene.environment;
  }
  runtime.shared.sky_environment = atmosphere::sky::ReadEnvironment();
  runtime.shared.brdf_lut = brdf_lut;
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
          .occlusion_strength = scene.occlusion_strength,
          .debug_view = scene.debug_view};
  const auto& camera = scene.camera;
  // Whether the last traced frame is the one the chain's motion leads to.
  const bool previous_traced = scene.previous_valid
                               && runtime.previous_camera.reservation == scene.previous.reservation
                               && runtime.previous_camera.owner_generation == scene.previous.owner_generation
                               && runtime.previous_camera.cut_generation == scene.camera.cut_generation
                               && runtime.previous_result.lock() == result;
  // Its scene record, environment and material response can be read when the
  // late pass recorded that frame too.
  const bool previous_scene = previous_traced && runtime.scene_camera.valid
                              && runtime.scene_camera.reservation == scene.previous.reservation
                              && runtime.scene_camera.owner_generation == scene.previous.owner_generation;
  // NRD's history continues from it.
  work.consecutive = previous_traced && runtime.history_valid
                     && runtime.previous_camera.reset_generation == scene.previous.reset_generation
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
  const std::array<D3D12_GPU_VIRTUAL_ADDRESS, CONSTANT_BUFFERS> constants = {buffers[0], buffers[1], 0u, arena->Upload(&work.constants, sizeof(work.constants)), buffers[4]};
  const auto pass = [&](const compute::Pipeline& pipeline, std::span<const ImageView> inputs, std::span<const ImageView> outputs, UINT width, UINT height) {
    compute::DispatchPass(bridge->device12.Get(), dispatch.commands, arena, pipeline, constants, inputs, outputs, width, height);
  };
  const UINT mip_count = work.constants.maximum_mip + 1u;
  for (UINT mip = 1u; mip < mip_count; ++mip) {
    const std::array<ImageView, 2> srvs = {{{.resource = depth, .mip = mip - 1u}, {.resource = runtime.farthest_depth.Get(), .mip = mip - 1u}}};
    const std::array<ImageView, 2> uavs = {{{.resource = depth, .mip = mip}, {.resource = runtime.farthest_depth.Get(), .mip = mip}}};
    pass(runtime.pipelines.mips, srvs, uavs, std::max(runtime.size[0] >> mip, 1u), std::max(runtime.size[1] >> mip, 1u));
  }
  dispatch.Mark("reflection depth mips");
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_depth_mips", depth, D3D12_RESOURCE_STATE_COMMON);
  const bool sky_environment = shared.sky_environment.map != nullptr;
  const std::array<ImageView, 13> trace_inputs = {{
      {.resource = depth, .mip = 0u, .mips = mip_count},
      {.resource = runtime.scene.image.resource.Get()},
      {.resource = runtime.inputs[0].image.resource.Get()},
      {.resource = runtime.inputs[1].image.resource.Get()},
      {.resource = noise},
      {.resource = shared.environment.resource.Get()},
      {.resource = runtime.farthest_depth.Get(), .mip = 0u, .mips = mip_count},
      {.resource = runtime.inputs[2].image.resource.Get()},
      {.resource = shared.captured.resource.Get()},
      {.resource = sky_environment ? shared.sky_environment.map.Get() : runtime.sky_placeholders[0].Get(), .mip = 0u, .mips = sky_environment ? atmosphere::sky::ENVIRONMENT_MIPS : 1u},
      {.resource = sky_environment ? shared.sky_environment.level.Get() : runtime.sky_placeholders[1].Get()},
      {.resource = runtime.response.Get()},
      {.resource = shared.brdf_lut.Get()},
  }};
  const std::array<ImageView, 4> trace_outputs = {{{.resource = runtime.raw[0].Get()}, {.resource = runtime.raw[1].Get()}, {.resource = runtime.guides[0].Get()}, {.resource = runtime.guides[1].Get()}}};
  pass(runtime.pipelines.trace, trace_inputs, trace_outputs, runtime.size[0], runtime.size[1]);
  dispatch.Mark("reflection trace");
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_raw", runtime.raw[0].Get(), D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_hit_info", runtime.raw[1].Get(), D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_normal_roughness", runtime.guides[0].Get(), D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_viewz", runtime.guides[1].Get(), D3D12_RESOURCE_STATE_COMMON);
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
    rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_filtered", runtime.filtered.Get(), D3D12_RESOURCE_STATE_COMMON);
  }
  const std::array<ImageView, 6> resolve_inputs = {{
      {.resource = work.use_denoiser && work.debug_view != 16 ? runtime.filtered.Get() : runtime.raw[0].Get()},
      {.resource = runtime.raw[1].Get()},
      {.resource = runtime.inputs[0].image.resource.Get()},
      {.resource = runtime.inputs[1].image.resource.Get()},
      {.resource = depth},
      {.resource = shared.brdf_lut.Get()},
  }};
  const std::array<ImageView, 3> resolve_outputs = {{{.resource = shared.outputs[0].resource.Get()}, {.resource = shared.outputs[1].resource.Get()}, {.resource = runtime.response.Get()}}};
  pass(runtime.pipelines.resolve, resolve_inputs, resolve_outputs, runtime.size[0], runtime.size[1]);
  dispatch.Mark("reflection resolve");
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_output", shared.outputs[0].resource.Get(), D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(bridge->device12.Get(), dispatch.commands, "reflection_response", runtime.response.Get(), D3D12_RESOURCE_STATE_COMMON);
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
  Report(work.use_denoiser ? "MgsvReflections: GGX reflections traced before composition and denoised with NRD"
                           : "MgsvReflections: raw GGX reflections submitted; NRD unavailable",
         reshade::log::level::info);
}

}  // namespace mgsv::lighting::reflections

#endif  // RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_RUNTIME_HPP_
