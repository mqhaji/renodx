// SPDX-License-Identifier: MIT
// Copyright and license notices: README.md#credits-and-license.

#ifndef RENODX_GAMES_MGSV_LIGHTING_INDIRECT_CHAIN_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_INDIRECT_CHAIN_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <utility>

#include <d3d11_1.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/shaders.h>

#include <include/reshade.hpp>

#include "../../assets/noise/fast_noise_gr8.h"
#include "../../atmosphere/fog/near_field.hpp"
#include "../../atmosphere/fog/state.hpp"
#include "../../atmosphere/sky/environment.hpp"
#include "../../atmosphere/sky/game_light.hpp"
#include "../../atmosphere/sky/runtime.hpp"
#include "../../engine/frame_state.hpp"
#include "../../engine/sky_state.hpp"
#include "../../engine/views.hpp"
#include "../../materials/capture.hpp"
#include "../../rendering/camera_state.hpp"
#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/inputs.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/nrd.hpp"
#include "../../rendering/producer_records.hpp"
#include "../../shared.h"
#include "../logging.hpp"
#include "../reflections/environment_specular.hpp"
#include "../reflections/runtime.hpp"
#include "../shadows/noise.hpp"
#include "ambient_diffuse.hpp"
#include "passes.hpp"

// The lighting chain. The hand-off and the diffuse trace run on D3D11, then one
// D3D12 submission averages and denoises the trace's result and runs the sky's
// tables and the reflections (reflections/runtime.hpp), and an application pass
// on D3D11 updates the game's diffuse light. AO is stored in the alpha channel
// of the trace's result and its history.
namespace mgsv::lighting::indirect {

// Views borrowed for one chain invocation. Holding a view does not keep its pixels unchanged.
struct LightFrame {
  reshade::api::resource_view depth = {0};
  reshade::api::resource_view normal = {0};
  reshade::api::resource_view light = {0};
  reshade::api::resource_view light_source = {0};
  reshade::api::resource_view albedo = {0};
  reshade::api::resource_view specular = {0};
  reshade::api::resource_view scattering_copy = {0};
  reshade::api::resource_view prepared_source = {0};
  // The copy of the scatter's geometry constants bound at b0 and its range;
  // null when the chain could not copy them.
  ID3D11Buffer* geometry = nullptr;
  UINT geometry_first = 0u;
  UINT geometry_count = 0u;
  uint32_t width = 0;
  uint32_t height = 0;
};

// The settings as they are now. The game replays a list for many frames with
// the settings it was recorded with, so what may change meanwhile is read here
// when the list runs.
inline const ShaderInjectData* controls = nullptr;

inline LightPass add_pass;

// The hand-off pass (gtvbgi_source) writes the trace's source radiance and
// what the chain's D3D12 passes read. With multiple bounces it adds the
// indirect light the previous application recorded (light_change, with the
// pixel's view depth) to the source, so each frame adds a bounce.
inline LightPass source_pass;
inline LightTarget trace_source;
// The trace (gtvbgi). It runs on D3D11, where the same shader on the same
// inputs takes nearly a fifth less time than on D3D12.
inline LightPass trace_pass;
// The trace's debug image, at lighting resolution.
inline LightTarget diagnostic;
inline LightTarget light_change;
// Whether the last application recorded light_change.
inline bool change_recorded = false;
// The reprojection constants (reprojection.hlsli, b1).
struct CameraHistoryConstants {
  std::array<float, 16> current_to_previous_clip = {};
  std::array<float, 2> current_jitter_uv = {};
  std::array<float, 2> previous_jitter_uv = {};
  float velocity_projection_jitter_scale = 0.f;
  uint32_t history_usable = 0u;
  // Whether the matrices and jitter above lead to the previous frame's camera.
  uint32_t previous_camera_known = 0u;
  uint32_t padding = 0u;
  // Three rows of a 3x4 matrix; the fourth column is unused.
  std::array<float, 12> previous_to_current_view = {};
};
inline Microsoft::WRL::ComPtr<ID3D11Buffer> history_constants;
// m_exposure of the frame the last application ran in, which the images kept
// from that frame are exposed with (the hand-off's b5).
inline Microsoft::WRL::ComPtr<ID3D11Buffer> recorded_exposure;
// The application pass's b5: engine::sky_state::WithheldLight.
inline Microsoft::WRL::ComPtr<ID3D11Buffer> withheld_light_constants;
// The camera, jitter and size the last application ran with; the camera is
// invalid until an application had one.
inline rendering::camera_state::CameraFrame recorded_camera;
inline std::array<float, 2> recorded_jitter_uv = {};
inline std::array<uint32_t, 2> recorded_size = {};

// The chain's D3D12 passes, one submission on the bridge: the trace result's
// temporal average, NRD's diffuse denoiser and the pass that packs the result
// for the application. The hand-off images, the trace's results and the
// block's results are shared with D3D11; everything between stays on D3D12.
struct Block {
  enum Pass : uint8_t {
    TEMPORAL,
    DENOISER_OUTPUT,
    PASS_COUNT,
  };
  // What the hand-off pass writes for D3D12, in its output order after the
  // trace's source.
  enum Input : uint8_t {
    // Native depth, with the foliage mark in its lowest bit.
    DEPTH,
    GEOMETRY,
    INPUT_COUNT,
  };
  struct ImportedTarget {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> source;
    rendering::d3d12_bridge::SharedImage shared;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };
  // What the application reads: GI in RGB with ambient visibility in alpha,
  // how the GI's luminance changes with the surface's facing, and which way
  // the blocked share of the hemisphere faces (indirect_diffuse.hlsli).
  enum Output : uint8_t {
    RESULT,
    DIRECTION,
    OCCLUSION_DIRECTION,
    OUTPUT_COUNT,
  };
  // The denoiser passes' constants (b2).
  struct Constants {
    // Turns a view-space direction into world space; NRD takes world normals
    // and directions.
    std::array<float, 12> view_to_world = {};
    // Bit 0: NRD's history continues. Bit 1: NRD does not run.
    uint32_t flags = 0u;
    std::array<uint32_t, 3> padding = {};
  };

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  rendering::d3d12_bridge::Bridge::WorkPool commands;
  std::array<rendering::d3d12_compute::Frame, rendering::d3d12_bridge::Bridge::MAX_IN_FLIGHT> frames;
  std::array<rendering::d3d12_compute::Pipeline, PASS_COUNT> pipelines;
  uint32_t shader_revision = 0u;
  bool pipelines_ready = false;
  // The 32 noise layers stacked top to bottom, uploaded once, plus a 1x1 zero
  // fallback texture used when object velocity is unavailable.
  rendering::d3d12_compute::SharedInput noise;
  rendering::d3d12_compute::SharedInput empty_motion;
  std::array<rendering::d3d12_compute::SharedInput, INPUT_COUNT> inputs;
  ImportedTarget engine_normal;
  ImportedTarget engine_motion;
  std::array<std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2>, rendering::d3d12_bridge::Bridge::MAX_IN_FLIGHT> retained_engine_inputs;
  std::array<rendering::d3d12_compute::SharedInput, OUTPUT_COUNT> outputs;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, OUTPUT_COUNT> output_views;
  // The scatter's geometry constants (b0) and the exposure
  // (signal_exposure.hlsli, b4), copied from the hand-off's texels.
  Microsoft::WRL::ComPtr<ID3D12Resource> geometry;
  // The trace's light and visibility, direction fit and blocked direction,
  // written on D3D11.
  std::array<rendering::d3d12_compute::SharedInput, 3> trace;
  // The trace's D3D11 views of the depth and the noise (normal is read directly).
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> trace_views;
  // The temporal average: light and visibility, the receiver's view depth with
  // the frames averaged, the direction fit and the blocked direction. The pass
  // writes one slot from the other.
  std::array<std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 4>, 2> history;
  uint32_t history_slot = 0u;
  // NRD's motion, normal and roughness, view depth, signal and the signal's
  // linear part, then the denoised signal and linear part.
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 7> denoiser_images;
  std::unique_ptr<rendering::denoising::Runtime> denoiser;
  // The camera of the last denoised frame; invalid until one was denoised.
  rendering::camera_state::CameraFrame denoised_camera;
  uint32_t denoised_frames = 0u;
  // NRD is created once per device; after an error the temporal average stays.
  bool denoiser_attempted = false;
  bool denoiser_usable = false;
  bool direction_history_sized = false;
  std::array<uint32_t, 2> render_size = {};
  std::array<uint32_t, 2> lighting_size = {};
  // Whether the outputs and the history slot hold a result at these sizes.
  bool results_valid = false;
  // The reflection settings of the last submission, which are read when it
  // runs and not when the game records the list. Empty after a submission
  // that did not run, whose frame applied older results.
  std::optional<std::array<float, 2>> traced_settings;
  // Set by an error outside NRD; the chain stays off until the device ends.
  bool failed = false;
};
inline Block block;

inline void Destroy(reshade::api::device* device) {
  if (block.device != nullptr) {
    rendering::d3d12_bridge::Drain();
  }
  block = {};
  DestroyLightPass(device, &add_pass);
  DestroyLightPass(device, &source_pass);
  DestroyLightPass(device, &trace_pass);
  DestroyLightTarget(device, &trace_source);
  DestroyLightTarget(device, &diagnostic);
  DestroyLightTarget(device, &light_change);
  history_constants.Reset();
  recorded_exposure.Reset();
  withheld_light_constants.Reset();
  change_recorded = false;
  recorded_camera = {};
  recorded_size = {};
}

inline void RunChain(const LightFrame& frame, reshade::api::command_list* cmd_list,
                     ShaderInjectData constants, const rendering::producer_records::Snapshot& temporal) {
  // 1. Translate UI units to this scene. Trace dimensions divide each render
  // axis and round up at odd sizes. All overrides stay in this invocation's
  // settings copy.
  auto* device = cmd_list->get_device();
  uint32_t scale = 1u;
  if (constants.diffuse_resolution > 2.5f) {
    scale = 8u;
  } else if (constants.diffuse_resolution > 1.5f) {
    scale = 4u;
  } else if (constants.diffuse_resolution > 0.5f) {
    scale = 2u;
  }
  constants.diffuse_resolution_divisor = static_cast<float>(scale);

  const bool scene_sample = temporal.camera_publication != 0u;
  const uint32_t sample = (scene_sample ? temporal.camera_sample : shadows::noise_frame.load(std::memory_order_relaxed));
  constants.diffuse_noise_frame = static_cast<float>(sample & 31u);
  const uint32_t width = (frame.width + scale - 1u) / scale;
  const uint32_t height = (frame.height + scale - 1u) / scale;
  if (block.failed) return;

  const bool diagnostic_requested = (constants.indirect_lighting_debug_view >= 2.f && constants.indirect_lighting_debug_view <= 6.f);
  if (!EnsureLightPass(device, &source_pass, "mgsv: GT-VBGI hand-off created", "gtvbgi_source", __gtvbgi_source)
      || !EnsureLightPass(device, &trace_pass, "mgsv: GT-VBGI trace created", "gtvbgi", __gtvbgi)
      || !EnsureLightPass(device, &add_pass, "mgsv: GT-VBGI application created", "gtvbgi_add", __gtvbgi_add)
      || !EnsureLightTarget(device, &trace_source, frame.width, frame.height)
      || !EnsureLightTarget(device, &diagnostic, width, height)
      || !EnsureFallbackViews(device)) {
    static std::atomic_flag failed = {};
    LogLightOnce(&failed, reshade::log::level::warning,
                 "GT-VBGI setup failed; skipping custom lighting; effect=", width, "x", height);
    return;
  }

  // 2. Find the environment capture for this specular and depth pair. Its
  // material view is the G-buffer material input the hand-off uses for clean
  // diffuse radiance.
  Microsoft::WRL::ComPtr<ID3D11Resource> specular_resource;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
  reinterpret_cast<ID3D11ShaderResourceView*>(frame.specular.handle)->GetResource(&specular_resource);  // NOLINT(performance-no-int-to-ptr)
  reinterpret_cast<ID3D11ShaderResourceView*>(frame.depth.handle)->GetResource(&depth_resource);        // NOLINT(performance-no-int-to-ptr)
  auto environment = reflections::environment_specular::Read(device, specular_resource.Get());
  if (environment != nullptr && environment->depth.Get() != depth_resource.Get()) {
    environment.reset();
  }
  // EnsureFallbackViews above created these placeholders for the whole chain.
  const auto fallback_input = fallback_srv;
  const auto fallback_outputs = fallback_uavs;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Resource> albedo_resource;
  reinterpret_cast<ID3D11ShaderResourceView*>(frame.albedo.handle)->GetResource(&albedo_resource);  // NOLINT(performance-no-int-to-ptr)
  auto clean_material = materials::capture::Read(device, albedo_resource.Get());
  // 3. Results of the previous application are used only when it ran with
  // this scene's previous camera or the same one (a replayed list), at this
  // size; the camera and object motion carry them to this frame's pixels.
  if (history_constants == nullptr) {
    const D3D11_BUFFER_DESC description = {.ByteWidth = sizeof(CameraHistoryConstants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    reinterpret_cast<ID3D11Device*>(device->get_native())->CreateBuffer(&description, nullptr, &history_constants);  // NOLINT(performance-no-int-to-ptr)
  }
  if (recorded_exposure == nullptr) {
    const std::array<float, 4> unknown = {};
    const D3D11_SUBRESOURCE_DATA data = {.pSysMem = unknown.data()};
    const D3D11_BUFFER_DESC description = {.ByteWidth = sizeof(unknown), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    reinterpret_cast<ID3D11Device*>(device->get_native())->CreateBuffer(&description, &data, &recorded_exposure);  // NOLINT(performance-no-int-to-ptr)
  }
  // The sky's light and the scene's exposure, from this frame's sky draw.
  Microsoft::WRL::ComPtr<ID3D11Buffer> sky_light;
  {
    auto& record = atmosphere::sky::game_light;
    const std::shared_lock lock(record.mutex);
    if (record.device == device && record.generation == rendering::inputs::ReadSelection(device).generation) {
      sky_light = record.buffer;
    }
  }
  const auto owner = engine::views::GetScope().owner;
  const auto camera = rendering::camera_state::GetForCapture();
  const bool camera_valid = temporal.valid && camera.valid && camera.camera_matrix_valid && camera.scene == owner.scene
                            && camera.owner_generation == owner.generation
                            && camera.publication_sequence == temporal.camera_publication && camera.reservation != 0u;
  const auto& previous = recorded_camera;
  const bool history_valid = history_constants != nullptr && camera_valid && previous.valid
                             && (camera.reservation == previous.reservation || camera.reservation == previous.reservation + 1u)
                             && camera.reset_generation == previous.reset_generation && camera.cut_generation == previous.cut_generation
                             && camera.owner_generation == previous.owner_generation
                             && camera.viewport_identity == previous.viewport_identity && camera.camera_identity == previous.camera_identity
                             && recorded_size == std::array<uint32_t, 2>{frame.width, frame.height};
  const bool same_sizes = block.render_size == std::array<uint32_t, 2>{frame.width, frame.height}
                          && block.lighting_size == std::array<uint32_t, 2>{width, height};
  CameraHistoryConstants reprojection = {.history_usable = (history_valid && same_sizes && block.results_valid ? 1u : 0u),
                                         .previous_camera_known = (history_valid ? 1u : 0u)};
  if (history_valid) {
    reprojection.current_to_previous_clip = rendering::camera_state::ToRowMajorFloatArray(
        rendering::camera_state::Multiply(previous.current_view_projection, camera.inverse_view_projection));
    reprojection.current_jitter_uv = temporal.current_jitter_uv;
    reprojection.previous_jitter_uv = recorded_jitter_uv;
    reprojection.velocity_projection_jitter_scale = temporal.velocity_projection_jitter_scale;
    // This view's rotation times the transpose of the previous one's (both
    // matrices are column-major and their rotations orthonormal).
    for (uint32_t row = 0u; row < 3u; ++row) {
      for (uint32_t column = 0u; column < 3u; ++column) {
        float sum = 0.f;
        for (uint32_t k = 0u; k < 3u; ++k) {
          sum += camera.view[(k * 4u) + row] * previous.view[(k * 4u) + column];
        }
        reprojection.previous_to_current_view[(row * 4u) + column] = sum;
      }
    }
  }

  // 4. Multiple bounces: the hand-off adds the indirect light the previous
  // application recorded to the trace's source.
  const bool multiple_bounces = constants.diffuse_multiple_bounces >= 0.5f
                                && EnsureLightTarget(device, &light_change, frame.width, frame.height);
  const bool bounce_history = multiple_bounces && history_valid && change_recorded;

  // 5. Run the hand-off and the trace, then on D3D12 the trace result's
  // temporal average, NRD and the result packing, in one submission, followed
  // by the reflection passes (reflections/runtime.hpp). A replay of this scene's
  // lists traces the same camera sample, so it reuses the results unless a
  // reflection setting has changed since; the replay keeps the chain's own.
  const std::array traced_settings = {
      controls->specular_occlusion_strength,
      controls->indirect_lighting_debug_view,
  };
  const bool replay = reprojection.history_usable != 0u && camera.reservation == previous.reservation;
  if (!replay || block.traced_settings != traced_settings) {
    bool submitted = false;
    // Whether the reflection and near-field fog passes are part of this
    // submission, and whether preparing or recording reflections failed.
    bool reflections_prepared = false;
    bool reflections_failed = false;
    bool near_fog_prepared = false;
    try {
      auto& bridge = rendering::d3d12_bridge::Get(reinterpret_cast<ID3D11Device*>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
      namespace compute = rendering::d3d12_compute;
      if (block.device != bridge.device12) {
        // The bridge drains its queue before releasing an old device.
        block = {};
        block.device = bridge.device12;
      }
      const bool sized = block.render_size == std::array<uint32_t, 2>{frame.width, frame.height}
                         && block.lighting_size == std::array<uint32_t, 2>{width, height};
      // The history cannot be used after a resize or a submission that did
      // not run, nor by a replay that traces again: it already holds this frame.
      if (!sized || !block.results_valid || !block.traced_settings || replay) {
        reprojection.history_usable = 0u;
      }
      if (const auto revision = rendering::live_shaders::Revision(); !block.pipelines_ready || block.shader_revision != revision) {
        // A probe reload may stall once: drain before releasing the old pipelines.
        rendering::d3d12_bridge::Drain();
        const std::array<std::pair<const char*, std::span<const uint8_t>>, Block::PASS_COUNT> shaders = {{
            {"gtvbgi_temporal", __gtvbgi_temporal},
            {"gtvbgi_nrd_output", __gtvbgi_nrd_output},
        }};
        constexpr std::array<std::array<UINT, 2>, Block::PASS_COUNT> views = {{{10u, 9u}, {7u, 3u}}};
        for (size_t index = 0u; index < shaders.size(); ++index) {
          // The settings bind at b13 (shared.h), so each root signature spans b0 to b13.
          block.pipelines[index] = {};
          block.pipelines[index].Create(bridge.device12.Get(), rendering::live_shaders::Bytes(shaders[index].first, shaders[index].second),
                                        views[index][0], views[index][1], 14u);
        }
        block.shader_revision = revision;
        block.pipelines_ready = true;
      }
      if (block.noise.texture == nullptr) {
        const D3D11_SUBRESOURCE_DATA noise_data = {.pSysMem = FAST_NOISE_RG8.data(), .SysMemPitch = 128u * 2u};
        block.noise = compute::CreateSharedInput(&bridge, 128u, 128u * 32u, DXGI_FORMAT_R8G8_UNORM, 1u, &noise_data);
        const std::array<uint16_t, 4> zero_motion = {};
        const D3D11_SUBRESOURCE_DATA motion_data = {.pSysMem = zero_motion.data(), .SysMemPitch = sizeof(zero_motion)};
        block.empty_motion = compute::CreateSharedInput(&bridge, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, &motion_data);
        block.geometry = compute::CreateBuffer(bridge.device12.Get(), D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, D3D12_HEAP_TYPE_DEFAULT,
                                               D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
      }
      if (!block.denoiser_attempted) {
        block.denoiser_attempted = true;
        try {
          auto denoiser = std::make_unique<rendering::denoising::Runtime>();
          // REBLUR's defaults, with the stabilization pass the reflections drop:
          // the diffuse light was judged in game with it on.
          denoiser->Create(bridge.device12.Get(), nrd::Denoiser::REBLUR_DIFFUSE_SH, nrd::ReblurSettings{});
          block.denoiser = std::move(denoiser);
          block.denoiser_usable = true;
        } catch (const std::exception& error) {
          LogLight(reshade::log::level::warning, "NRD diffuse denoiser unavailable; using the temporal average: ", error.what());
        }
      }
      if (!sized) {
        rendering::d3d12_bridge::Drain();
        block.results_valid = false;
        block.denoised_camera = {};
        auto* device12 = bridge.device12.Get();
        // The reflection passes fill the depth's mips.
        block.inputs[Block::DEPTH] = compute::CreateSharedInput(&bridge, frame.width, frame.height, DXGI_FORMAT_R32_FLOAT,
                                                                std::min(8u, static_cast<UINT>(std::bit_width(std::min(frame.width, frame.height)))));
        // One row of the constant buffer's size, so D3D12 copies it whole.
        block.inputs[Block::GEOMETRY] = compute::CreateSharedInput(&bridge, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT / 16u, 1u, DXGI_FORMAT_R32G32B32A32_UINT);
        for (size_t index = 0u; index < block.outputs.size(); ++index) {
          block.outputs[index] = compute::CreateSharedInput(&bridge, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
          rendering::d3d12_bridge::Check(bridge.device11->CreateShaderResourceView(block.outputs[index].texture.Get(), nullptr, &block.output_views[index]),
                                         "Create diffuse result view");
        }
        for (auto& image : block.trace) {
          image = compute::CreateSharedInput(&bridge, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
        }
        const std::array trace_inputs = {block.inputs[Block::DEPTH].texture.Get(), block.noise.texture.Get()};
        for (size_t index = 0u; index < trace_inputs.size(); ++index) {
          rendering::d3d12_bridge::Check(bridge.device11->CreateShaderResourceView(trace_inputs[index], nullptr, &block.trace_views[index]), "Create trace input view");
        }
        for (auto& slot : block.history) {
          for (size_t index = 0u; index < slot.size(); ++index) {
            // Keep the unused direction ping-pong at 1x1 while NRD is active.
            const uint32_t tex_width = (index == 2u ? 1u : width);
            const uint32_t tex_height = (index == 2u ? 1u : height);
            slot[index] = compute::CreateTexture(device12, tex_width, tex_height, DXGI_FORMAT_R16G16B16A16_FLOAT);
          }
        }
        block.direction_history_sized = false;
        constexpr std::array formats = {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R32_FLOAT,
                                        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT};
        for (size_t index = 0u; index < formats.size(); ++index) {
          block.denoiser_images[index] = compute::CreateTexture(device12, width, height, formats[index]);
        }
        if (block.denoiser_usable) {
          block.denoiser->Resize(device12, width, height);
        }
        block.render_size = {frame.width, frame.height};
        block.lighting_size = {width, height};
        // One message distinguishes a scene resize from a change to Lighting Resolution.
        LogLight(reshade::log::level::info, "GT-VBGI resolution: scene=", frame.width, "x", frame.height,
                 " trace=", width, "x", height, " axis_divisor=", scale);
      }

      // NRD's history continues from the last denoised frame when that was
      // this scene's previous camera. Motion then needs the reprojection,
      // which must lead from the same camera.
      const auto& last = block.denoised_camera;
      const bool denoise = block.denoiser_usable && camera_valid;
      if (!denoise && !block.direction_history_sized) {
        rendering::d3d12_bridge::Drain();
        for (auto& slot : block.history) {
          slot[2] = compute::CreateTexture(bridge.device12.Get(), width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
        }
        block.direction_history_sized = true;
        reprojection.history_usable = 0u;
      }
      const bool consecutive = denoise && last.valid && history_valid && camera.reservation == last.reservation + 1u
                               && previous.reservation == last.reservation && camera.owner_generation == last.owner_generation
                               && camera.reset_generation == last.reset_generation && camera.cut_generation == last.cut_generation
                               && camera.viewport_identity == last.viewport_identity
                               && camera.camera_identity == last.camera_identity;
      nrd::CommonSettings settings;
      Block::Constants pass_constants = {.flags = (consecutive ? 1u : 0u) | (denoise ? 0u : 2u)};
      if (denoise) {
        rendering::denoising::SetCameras(&settings, camera, consecutive ? last : camera, {width, height});
        // The trace samples each lighting pixel at the full-resolution pixel
        // floor((pixel + 0.5) * scale), off the lighting pixel's center.
        const float sample_offset = ((static_cast<float>(scale / 2u) + 0.5f) / static_cast<float>(scale)) - 0.5f;
        for (size_t axis = 0u; axis < 2u; ++axis) {
          settings.resourceSize[axis] = settings.resourceSizePrev[axis] = settings.rectSize[axis] = settings.rectSizePrev[axis] = static_cast<uint16_t>(axis == 0u ? width : height);
          settings.cameraJitter[axis] += sample_offset;
          settings.cameraJitterPrev[axis] += sample_offset;
        }
        // The inputs pass marks pixels without a usable result with this
        // view depth, the temporal pass's limit.
        settings.denoisingRange = 1.0e6f;
        settings.frameIndex = block.denoised_frames;
        settings.accumulationMode = consecutive ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::CLEAR_AND_RESTART;
        // The view rotation's transpose: camera.view is column-major, so its
        // first three columns, read as rows, are the inverse rotation's rows.
        for (uint32_t row = 0u; row < 3u; ++row) {
          std::copy_n(camera.view.begin() + (row * 4u), 3u, pass_constants.view_to_world.begin() + (row * 4u));
        }
      }
      reflections::HandOff reflection_hand_off;
      try {
        reflections_prepared = reflections::Prepare(
            &bridge,
            {.device = device,
             .width = frame.width,
             .height = frame.height,
             .environment = environment,
             .specular = reinterpret_cast<ID3D11ShaderResourceView*>(frame.specular.handle),  // NOLINT(performance-no-int-to-ptr)
             .depth = reinterpret_cast<ID3D11ShaderResourceView*>(frame.depth.handle),        // NOLINT(performance-no-int-to-ptr)
             .geometry = frame.geometry,
             .geometry_first = frame.geometry_first,
             .geometry_count = frame.geometry_count,
             .camera = camera,
             .previous = previous,
             .camera_valid = camera_valid,
             .previous_valid = history_valid,
             .sample = sample,
             .jitter = temporal.current_jitter_uv,
             .current_to_previous_clip = reprojection.current_to_previous_clip,
             .depth_pyramid = block.inputs[Block::DEPTH].image.resource.Get(),
             .occlusion_strength = traced_settings[0],
             .debug_view = static_cast<int>(traced_settings[1])},
            &reflection_hand_off);
      } catch (const std::exception& error) {
        reflections::Finish(false, true);
        LogLight(reshade::log::level::warning, "Reflection preparation failed; the composite keeps environment lighting: ", error.what());
      }
      // Import shareable engine normal and object velocity targets directly on
      // D3D12 (falling back to a copy only if not created shareable).
      const auto import_engine_srv = [&](ID3D11ShaderResourceView* srv, Block::ImportedTarget* cache) {
        if (srv == nullptr) return false;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        srv->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) return false;
        if (cache->source == texture && cache->shared.resource != nullptr) return true;
        D3D11_TEXTURE2D_DESC desc = {};
        texture->GetDesc(&desc);
        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
        srv->GetDesc(&srv_desc);
        const auto shared_tex = rendering::d3d12_bridge::SharedImage::CanImport(desc, D3D11_BIND_SHADER_RESOURCE)
                                    ? rendering::GetOrExportTexture(texture.Get())
                                    : std::shared_ptr<rendering::SharedTexture>{};
        cache->shared = rendering::d3d12_bridge::SharedImage(
            bridge.device11.Get(), bridge.device12.Get(), texture.Get(), desc, D3D11_BIND_SHADER_RESOURCE, shared_tex.get());
        cache->source = std::move(texture);
        cache->format = (srv_desc.Format != DXGI_FORMAT_UNKNOWN ? srv_desc.Format : desc.Format);
        return cache->shared.resource != nullptr;
      };
      const bool has_normal = import_engine_srv(reinterpret_cast<ID3D11ShaderResourceView*>(frame.normal.handle), &block.engine_normal);  // NOLINT(performance-no-int-to-ptr)
      const bool has_motion = import_engine_srv(temporal.motion.object_velocity.Get(), &block.engine_motion);
      if (!has_normal) throw std::runtime_error("Cannot import engine G-buffer normal for diffuse D3D12 pass");
      if (block.engine_normal.shared.direct && has_motion && block.engine_motion.shared.direct) {
        static std::atomic_flag reported_direct = {};
        LogLightOnce(&reported_direct, reshade::log::level::info, "GT-VBGI: reading shareable engine normal and object motion directly on D3D12");
      }
      const bool sky_prepared = atmosphere::sky::Prepare(&bridge);
      const auto scene_exp_now = engine::exposure::Latest();
      const float fog_exp_now = (scene_exp_now.active ? engine::exposure::SCENE_SCALE : scene_exp_now.true_exposure);
      near_fog_prepared = atmosphere::fog::near_field::Prepare(&bridge, owner.scene, consecutive, fog_exp_now);
      const uint32_t next_slot = block.history_slot ^ 1u;
      const auto record = [&](const rendering::d3d12_bridge::Dispatch& dispatch) {
        auto& arena = block.frames[dispatch.slot_index];
        arena.Reset(bridge.device12.Get());
        const auto shared = [&](Block::Input input) { return compute::ImageView{.resource = block.inputs[input].image.resource.Get()}; };
        const auto image = [](const Microsoft::WRL::ComPtr<ID3D12Resource>& resource) { return compute::ImageView{.resource = resource.Get()}; };
        const auto result = [&](Block::Output output) { return compute::ImageView{.resource = block.outputs[output].image.resource.Get()}; };
        const compute::ImageView normal_view = {.resource = block.engine_normal.shared.resource.Get(), .format = block.engine_normal.format};
        const compute::ImageView motion_view = (has_motion
                                                    ? compute::ImageView{.resource = block.engine_motion.shared.resource.Get(), .format = block.engine_motion.format}
                                                    : compute::ImageView{.resource = block.empty_motion.image.resource.Get()});
        block.retained_engine_inputs[dispatch.slot_index] = {normal_view.resource, motion_view.resource};
        auto* geometry_texels = block.inputs[Block::GEOMETRY].image.resource.Get();
        compute::Transition(dispatch.commands, geometry_texels, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        compute::Transition(dispatch.commands, block.geometry.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        const D3D12_TEXTURE_COPY_LOCATION from = {.pResource = geometry_texels, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
        const D3D12_TEXTURE_COPY_LOCATION to = {
            .pResource = block.geometry.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {.Footprint = {.Format = DXGI_FORMAT_R32G32B32A32_UINT, .Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT / 16u, .Height = 1u, .Depth = 1u, .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}},
        };
        dispatch.commands->CopyTextureRegion(&to, 0u, 0u, 0u, &from, nullptr);
        compute::Transition(dispatch.commands, geometry_texels, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        compute::Transition(dispatch.commands, block.geometry.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        // b0 geometry, b1 reprojection, b2 denoiser constants, b4 exposure
        // (the geometry buffer's fifth row), b13 settings.
        std::array<D3D12_GPU_VIRTUAL_ADDRESS, 14> buffers = {};
        buffers[0] = block.geometry->GetGPUVirtualAddress();
        buffers[1] = arena.Upload(&reprojection, sizeof(reprojection));
        buffers[2] = arena.Upload(&pass_constants, sizeof(pass_constants));
        buffers[4] = buffers[0];
        buffers[13] = arena.Upload(&constants, sizeof(constants));
        const auto pass = [&](Block::Pass index, std::span<const compute::ImageView> inputs, std::span<const compute::ImageView> outputs) {
          compute::DispatchPass(bridge.device12.Get(), dispatch.commands, &arena, block.pipelines[index], buffers, inputs, outputs, width, height);
        };
        const auto& held = block.history[block.history_slot];
        const auto& averaged = block.history[next_slot];
        const auto traced = [&](size_t index) { return compute::ImageView{.resource = block.trace[index].image.resource.Get()}; };
        pass(Block::TEMPORAL,
             std::array{shared(Block::DEPTH), traced(0u), traced(1u), traced(2u),
                        image(held[0]), image(held[1]), image(held[2]), image(held[3]), motion_view, normal_view},
             std::array{image(averaged[0]), image(averaged[1]), image(averaged[2]), image(averaged[3]),
                        image(block.denoiser_images[0]), image(block.denoiser_images[1]), image(block.denoiser_images[2]),
                        image(block.denoiser_images[3]), image(block.denoiser_images[4])});
        dispatch.Mark("temporal + NRD inputs");
        rendering::d3d12_capture::Capture(bridge.device12.Get(), dispatch.commands, "diffuse_temporal_history", averaged[0].Get(), D3D12_RESOURCE_STATE_COMMON);
        if (denoise) {
          std::array<ID3D12Resource*, rendering::denoising::Runtime::RESOURCE_COUNT> resources = {};
          resources[static_cast<size_t>(nrd::ResourceType::IN_MV)] = block.denoiser_images[0].Get();
          resources[static_cast<size_t>(nrd::ResourceType::IN_NORMAL_ROUGHNESS)] = block.denoiser_images[1].Get();
          resources[static_cast<size_t>(nrd::ResourceType::IN_VIEWZ)] = block.denoiser_images[2].Get();
          resources[static_cast<size_t>(nrd::ResourceType::IN_DIFF_SH0)] = block.denoiser_images[3].Get();
          resources[static_cast<size_t>(nrd::ResourceType::IN_DIFF_SH1)] = block.denoiser_images[4].Get();
          resources[static_cast<size_t>(nrd::ResourceType::OUT_DIFF_SH0)] = block.denoiser_images[5].Get();
          resources[static_cast<size_t>(nrd::ResourceType::OUT_DIFF_SH1)] = block.denoiser_images[6].Get();
          block.denoiser->Record(bridge.device12.Get(), dispatch.commands, &arena, settings, resources, {}, dispatch.timing);
          rendering::d3d12_capture::Capture(bridge.device12.Get(), dispatch.commands, "diffuse_denoiser_signal", block.denoiser_images[3].Get(), D3D12_RESOURCE_STATE_COMMON);
          rendering::d3d12_capture::Capture(bridge.device12.Get(), dispatch.commands, "diffuse_denoiser_out", block.denoiser_images[5].Get(), D3D12_RESOURCE_STATE_COMMON);
        }
        pass(Block::DENOISER_OUTPUT,
             std::array{image(block.denoiser_images[5]), image(averaged[0]), image(averaged[1]), image(averaged[2]), image(averaged[3]),
                        normal_view, image(block.denoiser_images[6])},
             std::array{result(Block::RESULT), result(Block::DIRECTION), result(Block::OCCLUSION_DIRECTION)});
        dispatch.Mark("result");
        rendering::d3d12_capture::Capture(bridge.device12.Get(), dispatch.commands, "diffuse_output", block.outputs[Block::RESULT].image.resource.Get(), D3D12_RESOURCE_STATE_COMMON);
        if (sky_prepared) {
          atmosphere::sky::Record(&bridge, dispatch, &arena);
        }
        if (near_fog_prepared) {
          atmosphere::fog::near_field::Record(&bridge, dispatch, &arena, buffers[1], motion_view);
        }
        if (reflections_prepared) {
          try {
            reflections::Record(&bridge, dispatch, &arena, buffers, block.inputs[Block::DEPTH].image.resource.Get(), block.noise.image.resource.Get());
          } catch (...) {
            reflections_failed = true;
            throw;
          }
        }
        compute::Transition(dispatch.commands, block.geometry.Get(), D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_RESOURCE_STATE_COMMON);
        return true;
      };
      const auto hand_off = [&]() {
        if (!block.engine_normal.shared.direct && block.engine_normal.shared.texture != nullptr) {
          context->CopyResource(block.engine_normal.shared.texture.Get(), block.engine_normal.source.Get());
        }
        if (has_motion && !block.engine_motion.shared.direct && block.engine_motion.shared.texture != nullptr) {
          context->CopyResource(block.engine_motion.shared.texture.Get(), block.engine_motion.source.Get());
        }
        context->UpdateSubresource(history_constants.Get(), 0u, nullptr, &reprojection, 0u, 0u);
        context->CSSetConstantBuffers(1u, 1u, history_constants.GetAddressOf());
        const std::array exposures = {sky_light.Get(), recorded_exposure.Get()};
        context->CSSetConstantBuffers(4u, static_cast<UINT>(exposures.size()), exposures.data());
        const std::array<reshade::api::resource_view, LIGHT_INPUT_COUNT> inputs = {
            frame.depth,
            frame.normal,
            reflections_prepared ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(reflection_hand_off.palette.Get())} : fallback_input,
            frame.light_source,
            frame.albedo,
            bounce_history ? light_change.view : fallback_input,
            reflections_prepared ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(reflection_hand_off.captured_environment)} : fallback_input,
            environment != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(environment->material.Get())} : fallback_input,
            fallback_input,
            {reinterpret_cast<uintptr_t>(temporal.motion.object_velocity.Get())},
            fallback_input,
            clean_material != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(clean_material->color_srv.Get())} : fallback_input,
            clean_material != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(clean_material->owner_srv.Get())} : reshade::api::resource_view{0u},
            frame.prepared_source,
        };
        std::array<reshade::api::resource_view, LIGHT_OUTPUT_COUNT> outputs = {trace_source.uav};
        for (size_t index = 0u; index < block.inputs.size(); ++index) {
          outputs[1u + index] = {reinterpret_cast<uintptr_t>(block.inputs[index].uav.Get())};
        }
        // The reflection material, rate and motion images follow the chain's.
        for (size_t index = 0u; index < reflection_hand_off.outputs.size(); ++index) {
          outputs[1u + block.inputs.size() + index] = (reflections_prepared ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(reflection_hand_off.outputs[index])}
                                                                            : fallback_outputs[block.inputs.size() + index]);
        }
        for (size_t index = 1u + block.inputs.size() + reflection_hand_off.outputs.size(); index < outputs.size(); ++index) {
          outputs[index] = fallback_outputs[index - 1u];
        }
        DispatchLightPass(cmd_list, &source_pass, constants, inputs, outputs, frame.width, frame.height);
        const auto trace_view = [&](size_t index) { return reshade::api::resource_view{reinterpret_cast<uintptr_t>(block.trace_views[index].Get())}; };
        const auto trace_target = [&](size_t index) { return reshade::api::resource_view{reinterpret_cast<uintptr_t>(block.trace[index].uav.Get())}; };
        DispatchLightPass(cmd_list, &trace_pass, constants,
                          {trace_view(0u), frame.normal, trace_source.view, trace_view(1u)},
                          {trace_target(1u), trace_target(0u), diagnostic.uav, trace_target(2u)}, width, height);
      };
      rendering::d3d12_bridge::SubmissionTiming submission_timing;
      const bool execute_ok = (history_constants != nullptr
                               && bridge.ExecuteWork(
                                   context, {.id = owner.scene, .generation = owner.generation}, &block.commands, record,
                                   hand_off, [] {}, false, rendering::d3d12_timing::Stream::DIFFUSE,
                                   rendering::d3d12_timing::CpuSubmission::IsTiming() ? &submission_timing : nullptr));
      if (rendering::d3d12_timing::CpuSubmission::IsTiming() && history_constants != nullptr) {
        rendering::d3d12_timing::CpuSubmission::AddPart("bridge slot", submission_timing.preparation_us / 1000.);
        rendering::d3d12_timing::CpuSubmission::AddPart("method recording", submission_timing.recording_us / 1000.);
        rendering::d3d12_timing::CpuSubmission::AddPart("signal11", submission_timing.signal11_us / 1000.);
        rendering::d3d12_timing::CpuSubmission::AddPart("wait12", submission_timing.wait12_us / 1000.);
        rendering::d3d12_timing::CpuSubmission::AddPart("execute12", submission_timing.execute12_us / 1000.);
        rendering::d3d12_timing::CpuSubmission::AddPart("signal12", submission_timing.signal12_us / 1000.);
        rendering::d3d12_timing::CpuSubmission::AddPart("wait11", submission_timing.wait11_us / 1000.);
      }
      if (execute_ok) {
        submitted = true;
        block.history_slot = next_slot;
        block.results_valid = true;
        block.traced_settings = traced_settings;
        block.denoised_camera = (denoise ? camera : rendering::camera_state::CameraFrame{});
        if (denoise) {
          ++block.denoised_frames;
          static std::atomic_flag reported = {};
          LogLightOnce(&reported, reshade::log::level::info, "Diffuse light denoised with NRD on D3D12; lighting=", width, "x", height);
        }
        if (reflections_prepared) {
          reflections::Finish(true, false);
        }
        if (sky_prepared) {
          atmosphere::sky::Finish(true);
        }
        if (near_fog_prepared) {
          atmosphere::fog::near_field::Finish(true);
        }
      } else {
        if (reflections_prepared) {
          reflections::Finish(false, false);
        }
        if (near_fog_prepared) {
          atmosphere::fog::near_field::Finish(false);
        }
        static std::atomic_flag reported = {};
        LogLightOnce(&reported, reshade::log::level::warning, "Diffuse lighting submission skipped: ", bridge.rejection != nullptr ? bridge.rejection : "unknown");
      }
    } catch (const std::exception& error) {
      // The recorded list never ran, and NRD's pool keeps its state between
      // lists, so that state cannot be trusted: the temporal average takes
      // over. An error without NRD ends the chain, unless recording the
      // reflections raised it; they then stay off.
      block.failed = !block.denoiser_usable && !reflections_failed;
      block.denoiser_usable = false;
      if (reflections_prepared) {
        reflections::Finish(false, reflections_failed);
      }
      if (near_fog_prepared) {
        atmosphere::fog::near_field::Finish(false);
      }
      LogLight(reshade::log::level::warning,
               reflections_failed ? "Reflection recording failed; reflections are off" : "Diffuse lighting on D3D12 stopped",
               block.failed ? "" : "; diffuse light uses the temporal average", ": ", error.what());
    }
    if (!submitted) {
      // This frame applies the last results once more. A second submission in
      // a row that does not run drops them, and the frame keeps native light.
      block.results_valid = block.results_valid && block.traced_settings.has_value();
      block.traced_settings.reset();
      block.denoised_camera = {};
    }
  }
  if (!block.results_valid) return;

  // 6. Apply. The application shader rebuilds the captured native ambient term
  // with its exact sampler, phase weights, and native b5 constants (bound here
  // at s0 and b3), so AO darkens only the ambient part of total diffuse. A
  // missing capture skips diffuse AO but not GI. The sky's light shapes AO by
  // direction (b4); without a record AO stays a single share. The physical
  // sky's light (t8), when the sky drew it, replaces the game's, and the pass
  // measures the ground's color for it (t9, u3). Where no sky is drawn, the
  // light a closed sky keeps off surfaces (b5) joins the game's sky light.
  context->CSSetConstantBuffers(4u, 1u, sky_light.GetAddressOf());
  if (withheld_light_constants == nullptr) {
    const D3D11_BUFFER_DESC description = {.ByteWidth = 4u * sizeof(float), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    reinterpret_cast<ID3D11Device*>(device->get_native())->CreateBuffer(&description, nullptr, &withheld_light_constants);  // NOLINT(performance-no-int-to-ptr)
  }
  if (withheld_light_constants != nullptr) {
    const auto withheld_light = engine::sky_state::WithheldLight(engine::sky_state::Get());
    const std::array<float, 4> padded_light = {withheld_light[0], withheld_light[1], withheld_light[2]};
    context->UpdateSubresource(withheld_light_constants.Get(), 0u, nullptr, padded_light.data(), 0u, 0u);
  }
  context->CSSetConstantBuffers(5u, 1u, withheld_light_constants.GetAddressOf());
  const auto physical_sky = atmosphere::sky::ReadSkyLight();
  Microsoft::WRL::ComPtr<ID3D11Resource> diffuse_resource;
  reinterpret_cast<ID3D11UnorderedAccessView*>(frame.light.handle)->GetResource(&diffuse_resource);  // NOLINT(performance-no-int-to-ptr)
  auto ambient = ambient_diffuse::Read(device, diffuse_resource.Get());
  if (ambient != nullptr && (ambient->depth.Get() != depth_resource.Get() || ambient->width != frame.width || ambient->height != frame.height)) {
    ambient.reset();
  }
  if (ambient == nullptr) {
    static std::atomic_flag reported = {};
    LogLightOnce(&reported, reshade::log::level::warning, "ambient diffuse unavailable; diffuse AO is skipped while GI continues");
  }
  auto* const ambient_constants = (ambient != nullptr ? ambient->constants.Get() : nullptr);
  auto* const ambient_sampler = (ambient != nullptr ? ambient->sampler.Get() : fallback_point_wrap.Get());
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ambient_context;
  if (ambient != nullptr && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ambient_context)))) {
    ambient_context->CSSetConstantBuffers1(3u, 1u, &ambient_constants, &ambient->first_constant, &ambient->constant_count);
  } else {
    context->CSSetConstantBuffers(3u, 1u, &ambient_constants);
  }
  context->CSSetSamplers(0u, 1u, &ambient_sampler);
  const auto result_view = [&](Block::Output output) {
    return reshade::api::resource_view{reinterpret_cast<uintptr_t>(block.output_views[output].Get())};
  };
  const std::array<reshade::api::resource_view, LIGHT_INPUT_COUNT> apply_sources = {
      result_view(Block::RESULT),
      frame.depth,
      diagnostic_requested ? diagnostic.view : fallback_input,
      result_view(Block::DIRECTION),
      frame.normal,
      result_view(Block::OCCLUSION_DIRECTION),
      ambient != nullptr && ambient->sky_weight_view != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->sky_weight_view.Get())} : fallback_input,
      ambient != nullptr && ambient->probe_direction_view != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->probe_direction_view.Get())} : fallback_input,
      physical_sky.level != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(physical_sky.level.Get())} : fallback_input,
      frame.albedo,
      ambient != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->view.Get())} : fallback_input,
      ambient != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->weight_view.Get())} : fallback_input,
  };
  // Update native diffuse and the eligible scattering copy, preserving their alpha.
  DispatchLightPass(cmd_list, &add_pass, constants, apply_sources,
                    {
                        frame.light,
                        multiple_bounces ? light_change.uav : fallback_outputs[0],
                        frame.scattering_copy.handle != 0u ? frame.scattering_copy : fallback_outputs[1],
                        physical_sky.ground != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(physical_sky.ground.Get())} : fallback_outputs[2],
                        environment != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(environment->uav.Get())} : fallback_outputs[3],
                        environment != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(environment->openness_uav.Get())} : fallback_outputs[4],
                        environment != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(environment->bent_ao_uav.Get())} : fallback_outputs[5],
                    },
                    frame.width, frame.height);
  if (environment != nullptr && environment->openness_srv != nullptr) {
    const uint64_t cut_generation = engine::frame_state::Get().cut_generation;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> retired;
    {
      const std::unique_lock lock(atmosphere::fog::state.mutex);
      retired = std::move(atmosphere::fog::state.sky_openness);
      if (atmosphere::fog::state.history && atmosphere::fog::state.previous_scene_id == owner.scene) {
        atmosphere::fog::state.sky_openness = environment->openness_srv;
        atmosphere::fog::state.sky_openness_generation = environment->generation;
        atmosphere::fog::state.sky_openness_scene = owner.scene;
        atmosphere::fog::state.sky_openness_cut_generation = cut_generation;
        atmosphere::fog::state.sky_openness_fog_frame = atmosphere::fog::state.frame;
        atmosphere::fog::state.sky_openness_width = frame.width;
        atmosphere::fog::state.sky_openness_height = frame.height;
      } else {
        atmosphere::fog::state.sky_openness_generation = 0u;
        atmosphere::fog::state.sky_openness_scene = 0u;
        atmosphere::fog::state.sky_openness_cut_generation = 0u;
        atmosphere::fog::state.sky_openness_fog_frame = 0u;
        atmosphere::fog::state.sky_openness_width = 0u;
        atmosphere::fog::state.sky_openness_height = 0u;
      }
    }
  } else {
    atmosphere::fog::ClearSkyOpenness();
  }
  change_recorded = multiple_bounces;
  recorded_camera = (camera_valid ? camera : rendering::camera_state::CameraFrame{});
  recorded_jitter_uv = temporal.current_jitter_uv;
  recorded_size = {frame.width, frame.height};
  if (sky_light != nullptr && recorded_exposure != nullptr) {
    const D3D11_BOX exposure = {.left = atmosphere::sky::GAME_LIGHT_EXPOSURE, .top = 0u, .front = 0u, .right = atmosphere::sky::GAME_LIGHT_BYTES, .bottom = 1u, .back = 1u};
    context->CopySubresourceRegion(recorded_exposure.Get(), 0u, 0u, 0u, 0u, sky_light.Get(), 0u, &exposure);
  }
  static std::atomic_flag recorded = {};
  LogLightOnce(&recorded, reshade::log::level::info,
               "GT-VBGI commands recorded; effect=", width, "x", height,
               " full_resolution=", frame.width, "x", frame.height,
               " scale=", constants.diffuse_resolution_divisor,
               " directions=", constants.diffuse_direction_count,
               " samples_per_side=", constants.diffuse_samples_per_side,
               " ambient_occlusion_strength=", constants.ambient_occlusion_strength,
               " diffuse_bounce_strength=", constants.diffuse_bounce_strength,
               " multiple_bounces=", multiple_bounces,
               " debug_view=", constants.indirect_lighting_debug_view,
               "; command submission is not GPU completion");
}

}  // namespace mgsv::lighting::indirect

#endif  // RENODX_GAMES_MGSV_LIGHTING_INDIRECT_CHAIN_HPP_
