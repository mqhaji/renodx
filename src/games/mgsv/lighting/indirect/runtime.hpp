// SPDX-License-Identifier: MIT
// Copyright and license notices: README.md#credits-and-license.

#ifndef SRC_GAMES_MGSV_LIGHTING_HPP_
#define SRC_GAMES_MGSV_LIGHTING_HPP_

#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>
#include <utility>

#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../../../utils/mutex.hpp"
#include "../../../../utils/settings.hpp"
#include "../../assets/noise/fast_noise_gr8.h"
#include "../../engine/views.hpp"
#include "../../materials/capture.hpp"
#include "../../reconstruction/camera_state.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/inputs.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/nrd.hpp"
#include "../../rendering/producer_records.hpp"
#include "../../rendering/submission.hpp"
#include "../../shared.h"
#include "../environment_specular.hpp"
#include "../indirect_lighting_mode.hpp"
#include "ambient_diffuse.hpp"
#include "source_preparation.hpp"

// Diffuse AO and GI with GT-VBGI, a visibility-bitmask screen-space method.
// ApplyLightPasses, at the end of this file, runs at the first native skin
// scatter: it checks the native inputs and schedules one lighting chain for
// submission. ao::Apply then records the trace and the application pass that
// updates native diffuse lighting before both scatters read it. The shared
// types here own the resources the chain reuses.
namespace mgsv::lighting {

template <typename... Args>
inline void LogLight(reshade::log::level level, Args&&... args) {
  std::ostringstream text;
  text << "MgsvLighting: ";
  (text << ... << std::forward<Args>(args));
  reshade::log::message(level, text.str().c_str());
}

// Report each diagnostic once per addon load, even when multiple contexts record it.
template <typename... Args>
inline void LogLightOnce(std::atomic_flag* reported, reshade::log::level level, Args&&... args) {
  if (reported->test(std::memory_order_relaxed)
      || reported->test_and_set(std::memory_order_relaxed)) return;
  LogLight(level, std::forward<Args>(args)...);
}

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
  uint32_t width = 0;
  uint32_t height = 0;
};

struct LightPass {
  reshade::api::pipeline pipeline = {0};
  // The live_shaders revision the pipeline was created at.
  uint32_t shader_revision = 0u;
};

// Every lighting stage binds this complete range so an unused slot cannot
// retain an SRV from a preceding pass. Individual shaders assign their roles.
inline constexpr uint32_t LIGHT_INPUT_COUNT = 14u;
inline constexpr uint32_t LIGHT_OUTPUT_COUNT = 4u;

struct LightTarget {
  reshade::api::resource resource = {0};
  reshade::api::resource_view view = {0};
  reshade::api::resource_view uav = {0};
  uint32_t width = 0;
  uint32_t height = 0;
};

inline reshade::api::pipeline_layout light_pass_layout = {0};
inline reshade::api::resource noise_resource = {0};
inline reshade::api::resource_view noise_view = {0};
inline std::atomic<uint32_t> noise_frame = 0u;
inline bool noise_creation_failed = false;
inline std::shared_mutex noise_mutex;
inline reshade::api::device* noise_device = nullptr;

inline constexpr size_t NATIVE_LIGHT_VIEW_CACHE_SIZE = 4u;

struct NativeLightView {
  // Identity only; the UAV below owns a reference to this texture.
  ID3D11Resource* resource = nullptr;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> view;
};

// UAVs for the native diffuse images the chain writes, two per invocation. A
// small fixed cache with round-robin eviction also covers scene targets that
// alternate between frames, without holding every texture the addon has seen.
struct NativeLightViews {
  std::shared_mutex mutex;
  std::array<NativeLightView, NATIVE_LIGHT_VIEW_CACHE_SIZE> entries;
  reshade::api::device* device = nullptr;
  uint64_t generation = 0u;
  size_t next_entry = 0u;
};

inline NativeLightViews native_light_views;

inline void ResetNativeLightViews(reshade::api::device* device) {
  std::array<NativeLightView, NATIVE_LIGHT_VIEW_CACHE_SIZE> retired;
  {
    const std::unique_lock lock(native_light_views.mutex);
    if (native_light_views.device != device) return;
    retired.swap(native_light_views.entries);
    native_light_views.device = nullptr;
    native_light_views.generation = 0u;
    native_light_views.next_entry = 0u;
  }
  // A view retains its native texture. Release outside the lock so resource
  // destruction callbacks cannot reenter a locked cache.
}

// PCSS soft shadows and GT-VBGI share this IS-FAST noise texture and its frame
// phase. Return an owned reference, so destroying the device's lighting
// resources cannot invalidate a handle a caller still holds.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetNoiseView(reshade::api::device* device) {
  if (inputs::ReadSelection(device).device == nullptr) return {};
  {
    const std::shared_lock lock(noise_mutex);
    if (noise_device == device && noise_view.handle != 0) {
      return Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>(reinterpret_cast<ID3D11ShaderResourceView*>(noise_view.handle));  // NOLINT(performance-no-int-to-ptr)
    }
    if (noise_creation_failed || (noise_device != nullptr && noise_device != device)) return {};
  }
  const std::unique_lock lock(noise_mutex);
  if (noise_device != nullptr && noise_device != device) return {};
  noise_device = device;
  if (noise_view.handle == 0 && !noise_creation_failed) {
    static_assert(FAST_NOISE_RG8.size() == 128u * 128u * 32u * 2u);
    const reshade::api::resource_desc noise_desc(
        128u, 128u, 32u, 1u, reshade::api::format::r8g8_unorm, 1u,
        reshade::api::memory_heap::gpu_only, reshade::api::resource_usage::shader_resource);
    std::array<reshade::api::subresource_data, 32> initial_data = {};
    for (uint32_t slice = 0; slice < initial_data.size(); ++slice) {
      // ReShade's upload API takes a mutable pointer but does not modify input data.
      initial_data[slice] = {
          .data = const_cast<uint8_t*>(FAST_NOISE_RG8.data() + (slice * 128u * 128u * 2u)),
          .row_pitch = 256u,
          .slice_pitch = 128u * 128u * 2u,
      };
    }
    if (device->create_resource(noise_desc, initial_data.data(), noise_desc.usage, &noise_resource)
        && device->create_resource_view(noise_resource, reshade::api::resource_usage::shader_resource,
                                        reshade::api::resource_view_desc(reshade::api::resource_view_type::texture_2d_array,
                                                                         reshade::api::format::r8g8_unorm, 0u, 1u, 0u, 32u),
                                        &noise_view)) {
      LogLight(reshade::log::level::info, "IS-FAST noise created; 128x128x32 RG8_UNORM");
    } else {
      if (noise_resource.handle != 0) {
        device->destroy_resource(noise_resource);
        noise_resource = {0};
      }
      static std::atomic_flag failed = {};
      noise_creation_failed = true;
      LogLightOnce(&failed, reshade::log::level::warning, "IS-FAST noise unavailable until device recreation; PCSS uses a fixed disk and GT-VBGI is skipped");
    }
  }
  if (noise_view.handle == 0) return {};
  return Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>(reinterpret_cast<ID3D11ShaderResourceView*>(noise_view.handle));  // NOLINT(performance-no-int-to-ptr)
}

inline void DestroyLightTarget(reshade::api::device* device, LightTarget* target) {
  if (target->uav.handle != 0) {
    device->destroy_resource_view(target->uav);
    target->uav = {0};
  }
  if (target->view.handle != 0) {
    device->destroy_resource_view(target->view);
    target->view = {0};
  }
  if (target->resource.handle != 0) {
    device->destroy_resource(target->resource);
    target->resource = {0};
  }
  target->width = 0;
  target->height = 0;
}

// RGBA16F, the format of every lighting image in this chain.
inline bool EnsureLightTarget(reshade::api::device* device, LightTarget* target, uint32_t width, uint32_t height) {
  if (target->uav.handle != 0 && target->width == width && target->height == height) return true;

  DestroyLightTarget(device, target);
  constexpr auto format = reshade::api::format::r16g16b16a16_float;

  const reshade::api::resource_desc desc(
      width, height, 1u, 1u, format,
      1u,
      reshade::api::memory_heap::gpu_only,
      reshade::api::resource_usage::shader_resource
          | reshade::api::resource_usage::unordered_access);
  if (!device->create_resource(desc, nullptr, desc.usage, &target->resource)
      || !device->create_resource_view(
          target->resource,
          reshade::api::resource_usage::shader_resource,
          reshade::api::resource_view_desc(format),
          &target->view)
      || !device->create_resource_view(
          target->resource,
          reshade::api::resource_usage::unordered_access,
          reshade::api::resource_view_desc(format),
          &target->uav)) {
    static std::atomic_flag reported = {};
    LogLightOnce(&reported, reshade::log::level::error,
                 "failed to create lighting texture; size=", width, "x", height,
                 " format=", static_cast<uint32_t>(format));
    return false;
  }

  target->width = width;
  target->height = height;
  return true;
}

inline bool EnsureLightPassLayout(reshade::api::device* device) {
  if (light_pass_layout.handle != 0) return true;

  std::array<reshade::api::pipeline_layout_param, 3> params = {};
  params[0].type = reshade::api::pipeline_layout_param_type::push_descriptors;
  params[0].push_descriptors.count = LIGHT_INPUT_COUNT;  // t0-t13
  params[0].push_descriptors.type = reshade::api::descriptor_type::texture_shader_resource_view;
  params[0].push_descriptors.dx_register_index = 0u;
  params[0].push_descriptors.dx_register_space = 0u;
  params[1].type = reshade::api::pipeline_layout_param_type::push_descriptors;
  params[1].push_descriptors.count = LIGHT_OUTPUT_COUNT;  // u0-u3
  params[1].push_descriptors.type = reshade::api::descriptor_type::texture_unordered_access_view;
  params[1].push_descriptors.dx_register_index = 0u;
  params[1].push_descriptors.dx_register_space = 0u;
  params[2].type = reshade::api::pipeline_layout_param_type::push_constants;
  params[2].push_constants.count = static_cast<uint32_t>(sizeof(ShaderInjectData) / sizeof(uint32_t));
  params[2].push_constants.dx_register_index = 13u;
  params[2].push_constants.dx_register_space = 0u;
  params[2].push_constants.visibility = reshade::api::shader_stage::compute;
  if (!device->create_pipeline_layout(
          static_cast<uint32_t>(params.size()), params.data(), &light_pass_layout)) {
    static std::atomic_flag reported = {};
    LogLightOnce(&reported, reshade::log::level::error, "failed to create lighting pipeline layout");
    return false;
  }
  return true;
}

inline bool EnsureLightPass(reshade::api::device* device, LightPass* pass, const char* name,
                            const char* shader, std::span<const uint8_t> embedded) {
  // Created once per device, and again when the probe replaces shaders; the
  // layout does not change before teardown.
  const uint32_t shader_revision = rendering::live_shaders::Revision();
  if (pass->pipeline.handle != 0 && pass->shader_revision == shader_revision) return true;
  if (!EnsureLightPassLayout(device)) return false;
  const auto code = rendering::live_shaders::Bytes(shader, embedded);

  reshade::api::shader_desc shader_description = {
      .code = code.data(),
      .code_size = code.size(),
  };
  const reshade::api::pipeline_subobject subobject = {
      .type = reshade::api::pipeline_subobject_type::compute_shader,
      .count = 1,
      .data = &shader_description,
  };
  reshade::api::pipeline pipeline = {0};
  if (!device->create_pipeline(light_pass_layout, 1, &subobject, &pipeline)) {
    static std::atomic_flag reported = {};
    LogLightOnce(&reported, reshade::log::level::error, "failed to create lighting pipeline; pass=", name);
    // A replacement shader that fails keeps the pipeline it would have replaced.
    pass->shader_revision = shader_revision;
    return pass->pipeline.handle != 0;
  }

  // D3D11 keeps the replaced shader alive while recorded work uses it.
  if (pass->pipeline.handle != 0) {
    device->destroy_pipeline(pass->pipeline);
  }
  pass->pipeline = pipeline;
  pass->shader_revision = shader_revision;
  LogLight(reshade::log::level::info, name);
  return true;
}

inline void DestroyLightPass(reshade::api::device* device, LightPass* pass) {
  if (pass->pipeline.handle != 0) {
    device->destroy_pipeline(pass->pipeline);
    pass->pipeline = {0};
  }
}

inline void DestroyLightPassLayout(reshade::api::device* device) {
  ResetNativeLightViews(device);
  const std::unique_lock lock(noise_mutex);
  if (noise_device != nullptr && noise_device != device) return;
  noise_device = nullptr;
  if (noise_view.handle != 0) {
    device->destroy_resource_view(noise_view);
    noise_view = {0};
  }
  if (noise_resource.handle != 0) {
    device->destroy_resource(noise_resource);
    noise_resource = {0};
  }
  noise_frame.store(0u, std::memory_order_relaxed);
  noise_creation_failed = false;
  if (light_pass_layout.handle != 0) {
    device->destroy_pipeline_layout(light_pass_layout);
    light_pass_layout = {0};
  }
}

// 1x1 placeholders for unused input and output slots in the shared layout.
// Keep the input texture separate from the output textures, with one texture per
// output slot, so binding a placeholder cannot unbind another input or output.
inline reshade::api::resource fallback_srv_resource = {0};
inline reshade::api::resource_view fallback_srv = {0};
inline std::array<reshade::api::resource, LIGHT_OUTPUT_COUNT - 1u> fallback_uav_resources = {};
inline std::array<reshade::api::resource_view, LIGHT_OUTPUT_COUNT - 1u> fallback_uavs = {};
inline Microsoft::WRL::ComPtr<ID3D11SamplerState> fallback_point_wrap;

inline void DestroyFallbackViews(reshade::api::device* device) {
  fallback_point_wrap.Reset();
  for (auto& view : fallback_uavs) {
    if (view.handle != 0) {
      device->destroy_resource_view(view);
      view = {0};
    }
  }
  for (auto& resource : fallback_uav_resources) {
    if (resource.handle != 0) {
      device->destroy_resource(resource);
      resource = {0};
    }
  }
  if (fallback_srv.handle != 0) {
    device->destroy_resource_view(fallback_srv);
    fallback_srv = {0};
  }
  if (fallback_srv_resource.handle != 0) {
    device->destroy_resource(fallback_srv_resource);
    fallback_srv_resource = {0};
  }
}

inline bool EnsureFallbackViews(reshade::api::device* device) {
  if (fallback_srv.handle != 0 && fallback_point_wrap != nullptr
      && std::ranges::all_of(fallback_uavs, [](const auto& view) { return view.handle != 0; })) {
    return true;
  }
  DestroyFallbackViews(device);

  const D3D11_SAMPLER_DESC sampler = {
      .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
      .AddressU = D3D11_TEXTURE_ADDRESS_WRAP,
      .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
      .AddressW = D3D11_TEXTURE_ADDRESS_WRAP,
      .MaxAnisotropy = 1u,
      .ComparisonFunc = D3D11_COMPARISON_ALWAYS,
      .MaxLOD = D3D11_FLOAT32_MAX,
  };
  if (FAILED(reinterpret_cast<ID3D11Device*>(device->get_native())->CreateSamplerState(&sampler, &fallback_point_wrap))) return false;  // NOLINT(performance-no-int-to-ptr)

  const reshade::api::resource_desc srv_desc(
      1u, 1u, 1u, 1u,
      reshade::api::format::r16g16b16a16_float,
      1u,
      reshade::api::memory_heap::gpu_only,
      reshade::api::resource_usage::shader_resource);
  // Zero, so a pass reading the fallback in place of an input sees no data.
  uint64_t zero = 0u;
  const reshade::api::subresource_data initial_data = {.data = &zero, .row_pitch = sizeof(zero), .slice_pitch = sizeof(zero)};
  if (!device->create_resource(srv_desc, &initial_data, srv_desc.usage, &fallback_srv_resource)
      || !device->create_resource_view(
          fallback_srv_resource,
          reshade::api::resource_usage::shader_resource,
          reshade::api::resource_view_desc(reshade::api::format::r16g16b16a16_float),
          &fallback_srv)) {
    DestroyFallbackViews(device);
    static std::atomic_flag reported = {};
    LogLightOnce(&reported, reshade::log::level::error, "failed to create placeholder input texture");
    return false;
  }

  const reshade::api::resource_desc uav_desc(
      1u, 1u, 1u, 1u,
      reshade::api::format::r16g16b16a16_float,
      1u,
      reshade::api::memory_heap::gpu_only,
      reshade::api::resource_usage::unordered_access);
  for (std::size_t index = 0; index < fallback_uavs.size(); ++index) {
    if (!device->create_resource(uav_desc, nullptr, uav_desc.usage,
                                 &fallback_uav_resources[index])
        || !device->create_resource_view(
            fallback_uav_resources[index],
            reshade::api::resource_usage::unordered_access,
            reshade::api::resource_view_desc(reshade::api::format::r16g16b16a16_float),
            &fallback_uavs[index])) {
      DestroyFallbackViews(device);
      static std::atomic_flag reported = {};
      LogLightOnce(&reported, reshade::log::level::error, "failed to create placeholder output texture; index=", index);
      return false;
    }
  }
  return true;
}

// Bind every input and output for this pass. ApplyLightPasses restores game state
// after the complete lighting chain, not between individual dispatches.
inline void DispatchLightPass(reshade::api::command_list* cmd_list, LightPass* pass,
                              const ShaderInjectData& constants,
                              const std::array<reshade::api::resource_view, LIGHT_INPUT_COUNT>& sources,
                              const std::array<reshade::api::resource_view, LIGHT_OUTPUT_COUNT>& targets,
                              uint32_t width, uint32_t height) {
  cmd_list->bind_pipeline(reshade::api::pipeline_stage::all_compute, pass->pipeline);
  const auto bind_sources = [cmd_list](const std::array<reshade::api::resource_view, LIGHT_INPUT_COUNT>& inputs) {
    cmd_list->push_descriptors(
        reshade::api::shader_stage::all_compute, light_pass_layout, 0u,
        {
            .table = {0u},
            .binding = 0u,
            .array_offset = 0u,
            .count = static_cast<uint32_t>(inputs.size()),
            .type = reshade::api::descriptor_type::texture_shader_resource_view,
            .descriptors = inputs.data(),
        });
  };
  // Clear the previous pass's inputs before binding this pass's outputs, so no
  // texture is bound for reading and writing at the same time.
  bind_sources({});
  cmd_list->push_descriptors(
      reshade::api::shader_stage::all_compute, light_pass_layout, 1u,
      {
          .table = {0u},
          .binding = 0u,
          .array_offset = 0u,
          .count = static_cast<uint32_t>(targets.size()),
          .type = reshade::api::descriptor_type::texture_unordered_access_view,
          .descriptors = targets.data(),
      });
  bind_sources(sources);
  cmd_list->push_constants(
      reshade::api::shader_stage::all_compute, light_pass_layout, 2u, 0u,
      static_cast<uint32_t>(sizeof(constants) / sizeof(uint32_t)), &constants);
  cmd_list->dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
}

}  // namespace mgsv::lighting

namespace mgsv::il {

using lighting::DestroyLightPass;
using lighting::DestroyLightTarget;
using lighting::DispatchLightPass;
using lighting::EnsureFallbackViews;
using lighting::EnsureLightPass;
using lighting::EnsureLightTarget;
using lighting::LightPass;
using lighting::LightTarget;
using lighting::LogLight;
using lighting::LogLightOnce;

inline LightPass gather_pass;
inline LightPass add_pass;
// RGB is diffuse GI; alpha is ambient visibility. Each keeps its own validity.
inline LightTarget indirect_diffuse_target;
// How the GI's luminance changes with the surface's facing
// (indirect_diffuse.hlsli).
inline LightTarget indirect_direction_target;
// Which way the blocked share of the hemisphere faces (indirect_diffuse.hlsli).
inline LightTarget occlusion_direction_target;
inline LightTarget diagnostic_target;

// Multiple bounces. The application records how much it changed each
// pixel's light (light_change, with the pixel's view depth); in the next
// frame the source pass carries that change to the new pixels and adds it to
// the trace's source radiance (bounce_source), so each frame adds a bounce.
inline LightPass source_pass;
inline LightTarget bounce_source;
inline LightTarget light_change;
// Whether the last application recorded light_change.
inline bool change_recorded = false;
// Temporal accumulation of the trace result. The pass writes one slot of each
// pair (averaged GI and AO, the receiver's view depth with the frames
// averaged, the GI's change with facing, and the blocked share's direction)
// from the other, which holds the previous frame's output.
inline LightPass temporal_pass;
inline std::array<LightTarget, 2> history;
inline std::array<LightTarget, 2> history_receiver;
inline std::array<LightTarget, 2> history_direction;
inline std::array<LightTarget, 2> history_occlusion_direction;
inline uint32_t history_slot = 0u;
// The lighting size of the slot written last; zero until one was written.
inline std::array<uint32_t, 2> history_size = {};
// The reprojection constants of both passes (reprojection.hlsli, b1).
struct CameraHistoryConstants {
  std::array<float, 16> current_to_previous_clip = {};
  std::array<float, 2> current_jitter_uv = {};
  std::array<float, 2> previous_jitter_uv = {};
  float velocity_projection_jitter_scale = 0.f;
  std::array<uint32_t, 3> padding = {};
  // Three rows of a 3x4 matrix; the fourth column is unused.
  std::array<float, 12> previous_to_current_view = {};
};
inline Microsoft::WRL::ComPtr<ID3D11Buffer> history_constants;
// The camera, jitter and size the last application ran with; the camera is
// invalid until an application had one.
inline reconstruction::camera_state::CameraFrame recorded_camera;
inline std::array<float, 2> recorded_jitter_uv = {};
inline std::array<uint32_t, 2> recorded_size = {};

// NRD's diffuse denoiser on the D3D12 bridge. It filters the trace result in
// place of the temporal average; the output pass packs its result as the
// trace's and scales the average's direction fits.
struct Denoiser {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  rendering::d3d12_bridge::Bridge::WorkPool commands;
  std::array<rendering::d3d12_compute::Frame, rendering::d3d12_bridge::Bridge::MAX_IN_FLIGHT> frames;
  // NRD's motion, normal and roughness, view depth and signal, then its output.
  std::array<rendering::d3d12_compute::SharedInput, 5> images;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> output_view;
  std::unique_ptr<rendering::denoising::Runtime> runtime;
  // The inputs pass's view-to-world rotation and flags (b2).
  struct Constants {
    std::array<float, 12> view_to_world = {};
    uint32_t flags = 0u;
    std::array<uint32_t, 3> padding = {};
  };
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
  // The camera of the last denoised frame; invalid until one was denoised.
  reconstruction::camera_state::CameraFrame previous_camera;
  uint32_t frame_index = 0u;
  // NRD is created once per device; after an error the temporal average stays.
  bool attempted = false;
  bool usable = false;
};
inline Denoiser denoiser;
inline LightPass denoiser_inputs_pass;
inline LightPass denoiser_output_pass;
inline LightTarget denoised;
inline LightTarget denoised_direction;
inline LightTarget denoised_occlusion_direction;

inline void Destroy(reshade::api::device* device) {
  if (denoiser.device != nullptr) {
    rendering::d3d12_bridge::Drain();
  }
  denoiser = {};
  DestroyLightPass(device, &denoiser_inputs_pass);
  DestroyLightPass(device, &denoiser_output_pass);
  DestroyLightTarget(device, &denoised);
  DestroyLightTarget(device, &denoised_direction);
  DestroyLightTarget(device, &denoised_occlusion_direction);
  DestroyLightPass(device, &gather_pass);
  DestroyLightPass(device, &add_pass);
  DestroyLightPass(device, &source_pass);
  DestroyLightPass(device, &temporal_pass);
  DestroyLightTarget(device, &indirect_diffuse_target);
  DestroyLightTarget(device, &indirect_direction_target);
  DestroyLightTarget(device, &occlusion_direction_target);
  DestroyLightTarget(device, &diagnostic_target);
  DestroyLightTarget(device, &bounce_source);
  DestroyLightTarget(device, &light_change);
  for (auto& target : history) {
    DestroyLightTarget(device, &target);
  }
  for (auto& target : history_receiver) {
    DestroyLightTarget(device, &target);
  }
  for (auto& target : history_direction) {
    DestroyLightTarget(device, &target);
  }
  for (auto& target : history_occlusion_direction) {
    DestroyLightTarget(device, &target);
  }
  history_constants.Reset();
  change_recorded = false;
  history_size = {};
  recorded_camera = {};
  recorded_size = {};
}

}  // namespace mgsv::il

namespace mgsv::lighting {

// Settings keep pointers into this storage, so it must outlive the registry.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) {
        return setting->key == "IndirectLightingMode";
      })) return;
  renodx::utils::settings::Settings additions = {
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingMode",
          .binding = &shader_injection->indirect_lighting_mode,
          .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
          .default_value = 1.f,
          .label = "Global Illumination",
          .section = "Indirect Lighting",
          .tooltip = "Enhanced adds ambient occlusion and diffuse light bounced from surfaces on screen, and replaces the game's screen-space reflections with ones traced from the finished image, with sky, fog and forward lighting. Reflection rays that leave the screen keep the game's environment reflection. It runs in the main view only and needs the RenoDX tone mapper, NRD.dll and temporal reconstruction.",
          .labels = {"Vanilla", "Enhanced"},
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseResolution",
          .binding = &shader_injection->diffuse_resolution,
          .value_type = renodx::utils::settings::SettingValueType::INTEGER,
          .default_value = 1.f,
          .label = "Diffuse Resolution",
          .section = "Indirect Lighting",
          .tooltip = "Share of the render's pixels the ambient occlusion and bounce light trace runs at: 1/4 halves each axis, 1/16 quarters it and 1/64 divides it by 8. Lower resolutions cost less but can lose thin geometry and contact detail. Reflections always trace at full resolution.",
          .labels = {"Full", "1/4", "1/16", "1/64"},
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingAmbientOcclusionStrength",
          .binding = &shader_injection->ambient_occlusion_strength,
          .default_value = 100.f,
          .label = "Ambient Occlusion Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "How much nearby geometry blocks the game's ambient light (sky and light probes). Direct light keeps its own shadows, and bounce light already accounts for what blocks it.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseBounceStrength",
          .binding = &shader_injection->diffuse_bounce_strength,
          .default_value = 100.f,
          .label = "Bounce Light Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "How much diffuse light surfaces on screen bounce onto each other. At 0%, ambient occlusion still applies.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingReflectionStrength",
          .binding = &shader_injection->reflection_strength,
          .default_value = 100.f,
          .label = "Reflection Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Blends from the game's environment reflection (0%) to the traced reflections (100%). The game's screen-space reflections stay off at every value.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingSpecularOcclusionStrength",
          .binding = &shader_injection->specular_occlusion_strength,
          .default_value = 100.f,
          .label = "Specular Occlusion Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "How much a reflection ray that hits geometry blocks the game's environment reflection, including hits whose color is not on screen. Rays that leave the screen keep the environment, and reflections of what is on screen are not darkened again. It does not change tracing cost.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseSearchDirections",
          .binding = &shader_injection->diffuse_direction_count,
          .default_value = 2.f,
          .label = "Diffuse Search Directions",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Lines through each pixel along which ambient occlusion and bounce light search, both ways. More directions reduce noise at proportionally more cost.",
          .min = 1.f,
          .max = 8.f,
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseSamplesPerSide",
          .binding = &shader_injection->diffuse_samples_per_side,
          .default_value = 48.f,
          .label = "Diffuse Samples per Side",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Depth samples on each side of every search line, spaced closer near the pixel. More samples find smaller and thinner surfaces at proportionally more cost.",
          .min = 1.f,
          .max = 64.f,
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseMultipleBounces",
          .binding = &shader_injection->diffuse_multiple_bounces,
          .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
          .default_value = 1.f,
          .label = "Multiple Bounces",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Surfaces pass on the light they received in the previous frame, including its occlusion and bounce light, so light keeps bouncing instead of stopping after one bounce. Surfaces that just came into view bounce once for a frame.",
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDebugView",
          .binding = &shader_injection->indirect_lighting_debug_view,
          .value_type = renodx::utils::settings::SettingValueType::INTEGER,
          .default_value = 0.f,
          .label = "Indirect Lighting Debug View",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Diffuse views replace the diffuse light with a stage of ambient occlusion and bounce light: Occluded Share and Gathered Share are the parts of the hemisphere that geometry blocks and that sent light; Ambient Visibility is how much of the game's ambient light each color keeps. Reflection views show denoised and raw light, environment weights (which can exceed one), coverage of usable inputs (not ray hits), the game's environment reflection and specular visibility. Magenta marks unavailable inputs.",
          .labels = {"Off", "Bounce Light", "Occluded Share", "Gathered Share", "Result Validity", "Bounce Source", "Ambient Occlusion", "Game Ambient Light", "Direct Diffuse", "Final Diffuse", "Ambient Input Validity", "Reflected Light", "Environment Weight", "Reflection Coverage", "Game Environment Reflection", "Specular Visibility", "Raw Reflections", "NRD Validation", "Ambient Visibility"},
      },
  };
  for (auto* setting : additions) {
    setting->is_enabled = [shader_injection] {
      return shader_injection->tone_map_type != 0.f && shader_injection->nrd_available >= 0.5f && shader_injection->reconstruction_mode != 0.f;
    };
    if (setting->key != "IndirectLightingMode") {
      setting->is_visible = [shader_injection] { return shader_injection->indirect_lighting_mode >= 0.5f; };
    }
    if (setting->value_type != renodx::utils::settings::SettingValueType::BOOLEAN) continue;
    setting->on_change_value = [setting](float, float current) {
      const bool enabled = current >= 0.5f;
      const char* state = (enabled ? "On" : "Off");
      if (setting->labels.size() == 2u) {
        state = setting->labels[enabled ? 1u : 0u].c_str();
      }
      LogLight(reshade::log::level::info, setting->label, " = ", state, " (", setting->key, ")");
    };
  }
  // The Vanilla tone mapper applies its curve before the reflection composite, the diffuse light
  // and reflections are denoised only by NRD, and NRD needs the camera records temporal
  // reconstruction keeps, so the mode is off without any of them. Explain that above the disabled
  // controls.
  additions.insert(additions.begin(), {
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs the RenoDX tone mapper. Set Tone Mapper to RenoDX to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->tone_map_type == 0.f; },
                                          },
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs NRD.dll version 4.18 in the game folder. Install it and restart the game to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->nrd_available < 0.5f; },
                                          },
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs temporal reconstruction. Set Temporal Reconstruction to Analytical TAA, FSR or NVIDIA DLSS to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->reconstruction_mode == 0.f; },
                                          },
                                      });
  registry->insert(std::ranges::find_if(*registry, [](const auto* setting) {
                     return setting->section == "Options";
                   }),
                   additions.begin(), additions.end());
}

}  // namespace mgsv::lighting

// AO is stored in the alpha channel of the trace result and its history.
namespace mgsv::ao {

using lighting::DispatchLightPass;
using lighting::EnsureFallbackViews;
using lighting::EnsureLightPass;
using lighting::EnsureLightTarget;
using lighting::LogLight;
using lighting::LogLightOnce;

inline void Apply(const lighting::LightFrame& frame, reshade::api::command_list* cmd_list,
                  ShaderInjectData constants, const lighting::temporal_inputs::Snapshot& temporal) {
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
  const uint32_t sample = (scene_sample ? temporal.camera_sample : lighting::noise_frame.load(std::memory_order_relaxed));
  constants.diffuse_noise_frame = static_cast<float>(sample & 31u);
  const auto noise = lighting::GetNoiseView(device);
  if (noise == nullptr) return;
  const uint32_t width = (frame.width + scale - 1u) / scale;
  const uint32_t height = (frame.height + scale - 1u) / scale;
  const bool size_changed = il::indirect_diffuse_target.width != width || il::indirect_diffuse_target.height != height;

  if (!EnsureLightTarget(device, &il::indirect_diffuse_target, width, height)
      || !EnsureLightTarget(device, &il::indirect_direction_target, width, height)
      || !EnsureLightTarget(device, &il::occlusion_direction_target, width, height)
      || !EnsureLightPass(device, &il::gather_pass, "mgsv: GT-VBGI trace created", "gtvbgi", __gtvbgi)
      || !EnsureLightPass(device, &il::add_pass, "mgsv: GT-VBGI application created", "gtvbgi_add", __gtvbgi_add)
      || !EnsureFallbackViews(device)) {
    static std::atomic_flag failed = {};
    LogLightOnce(&failed, reshade::log::level::warning,
                 "GT-VBGI setup failed; skipping custom lighting; effect=", width, "x", height);
    return;
  }

  if (size_changed) {
    // One message distinguishes a scene resize from a change to Lighting Resolution.
    LogLight(reshade::log::level::info, "GT-VBGI resolution: scene=", frame.width, "x", frame.height,
             " trace=", width, "x", height, " axis_divisor=", scale);
  }

  const bool diagnostic_requested = (constants.indirect_lighting_debug_view >= 2.f && constants.indirect_lighting_debug_view <= 6.f);
  const bool diagnostic_ready = diagnostic_requested && EnsureLightTarget(device, &il::diagnostic_target, width, height);
  if (diagnostic_requested && !diagnostic_ready) {
    constants.indirect_lighting_debug_view = 0.f;
    static std::atomic_flag failed = {};
    LogLightOnce(&failed, reshade::log::level::warning,
                 "Lighting debug texture unavailable; normal lighting remains enabled");
  }

  // 2. Find the environment capture for this specular and depth pair. Its
  // material view is the G-buffer material input the trace uses for clean
  // diffuse radiance.
  Microsoft::WRL::ComPtr<ID3D11Resource> specular_resource;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
  reinterpret_cast<ID3D11ShaderResourceView*>(frame.specular.handle)->GetResource(&specular_resource);  // NOLINT(performance-no-int-to-ptr)
  reinterpret_cast<ID3D11ShaderResourceView*>(frame.depth.handle)->GetResource(&depth_resource);        // NOLINT(performance-no-int-to-ptr)
  auto environment = lighting::environment_specular::Read(device, specular_resource.Get());
  if (environment != nullptr && environment->depth.Get() != depth_resource.Get()) {
    environment.reset();
  }
  // EnsureFallbackViews above created these placeholders for the whole chain.
  const auto fallback_input = lighting::fallback_srv;
  const auto fallback_outputs = lighting::fallback_uavs;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Resource> albedo_resource;
  reinterpret_cast<ID3D11ShaderResourceView*>(frame.albedo.handle)->GetResource(&albedo_resource);  // NOLINT(performance-no-int-to-ptr)
  auto clean_material = lighting::material_inputs::Read(device, albedo_resource.Get());
  const auto clean_color = (clean_material != nullptr
                                ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(clean_material->color_srv.Get())}
                                : fallback_input);
  const auto clean_owner = (clean_material != nullptr
                                ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(clean_material->owner_srv.Get())}
                                : reshade::api::resource_view{0u});
  // 3. Results of the previous application are used only when it ran with
  // this scene's previous camera or the same one (a replayed list), at this
  // size; the camera and object motion carry them to this frame's pixels.
  if (il::history_constants == nullptr) {
    const D3D11_BUFFER_DESC description = {.ByteWidth = sizeof(il::CameraHistoryConstants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    reinterpret_cast<ID3D11Device*>(device->get_native())->CreateBuffer(&description, nullptr, &il::history_constants);  // NOLINT(performance-no-int-to-ptr)
  }
  const auto owner = engine::views::GetScope().owner;
  const auto camera = reconstruction::camera_state::GetForCapture();
  const bool camera_valid = temporal.valid && camera.valid && camera.camera_matrix_valid && camera.scene == owner.scene
                            && camera.owner_generation == owner.generation
                            && camera.publication_sequence == temporal.camera_publication && camera.reservation != 0u;
  const auto& previous = il::recorded_camera;
  const bool history_valid = il::history_constants != nullptr && camera_valid && previous.valid
                             && (camera.reservation == previous.reservation || camera.reservation == previous.reservation + 1u)
                             && camera.reset_generation == previous.reset_generation && camera.owner_generation == previous.owner_generation
                             && camera.viewport_identity == previous.viewport_identity && camera.camera_identity == previous.camera_identity
                             && il::recorded_size == std::array<uint32_t, 2>{frame.width, frame.height};
  if (history_valid) {
    il::CameraHistoryConstants reprojection = {
        .current_to_previous_clip = reconstruction::camera_state::ToRowMajorFloatArray(
            reconstruction::camera_state::Multiply(previous.current_view_projection, camera.inverse_view_projection)),
        .current_jitter_uv = temporal.current_jitter_uv,
        .previous_jitter_uv = il::recorded_jitter_uv,
        .velocity_projection_jitter_scale = temporal.velocity_projection_jitter_scale,
    };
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
    context->UpdateSubresource(il::history_constants.Get(), 0u, nullptr, &reprojection, 0u, 0u);
    context->CSSetConstantBuffers(1u, 1u, il::history_constants.GetAddressOf());
  }

  // 4. Multiple bounces: add the indirect light the previous application
  // recorded to the trace's source.
  const bool multiple_bounces = constants.diffuse_multiple_bounces >= 0.5f
                                && EnsureLightTarget(device, &il::bounce_source, frame.width, frame.height)
                                && EnsureLightTarget(device, &il::light_change, frame.width, frame.height)
                                && EnsureLightPass(device, &il::source_pass, "mgsv: GT-VBGI source created", "gtvbgi_source", __gtvbgi_source);
  const bool bounce_history = multiple_bounces && history_valid && il::change_recorded;
  if (bounce_history) {
    const std::array<reshade::api::resource_view, lighting::LIGHT_INPUT_COUNT> source_inputs = {
        frame.depth,
        frame.normal,
        fallback_input,
        frame.light_source,
        frame.albedo,
        il::light_change.view,
        fallback_input,
        environment != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(environment->material.Get())} : fallback_input,
        fallback_input,
        {reinterpret_cast<uintptr_t>(temporal.motion.object_velocity.Get())},
        fallback_input,
        clean_color,
        clean_owner,
        frame.prepared_source,
    };
    DispatchLightPass(cmd_list, &il::source_pass, constants, source_inputs,
                      {il::bounce_source.uav, fallback_outputs[0], fallback_outputs[1], fallback_outputs[2]}, frame.width, frame.height);
  }

  // The sky's light shapes AO by direction (b4, read by the application);
  // without a record AO stays a single share.
  Microsoft::WRL::ComPtr<ID3D11Buffer> sky_record;
  {
    auto& record = lighting::ambient_diffuse::sky_record;
    const std::shared_lock lock(record.mutex);
    if (record.device == device && record.generation == inputs::ReadSelection(device).generation) {
      sky_record = record.buffer;
    }
  }
  context->CSSetConstantBuffers(4u, 1u, sky_record.GetAddressOf());

  // 5. Trace AO and diffuse GI together. Reflections are traced separately,
  // later in the frame, and add no work to this chain.
  const std::array<reshade::api::resource_view, lighting::LIGHT_INPUT_COUNT> sources = {
      frame.depth,
      frame.normal,
      fallback_input,
      frame.light_source,
      frame.albedo,
      fallback_input,
      {reinterpret_cast<uintptr_t>(noise.Get())},
      environment != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(environment->material.Get())} : fallback_input,
      fallback_input,
      fallback_input,
      fallback_input,
      clean_color,
      clean_owner,
      bounce_history ? il::bounce_source.view : frame.prepared_source,
  };
  DispatchLightPass(cmd_list, &il::gather_pass, constants, sources,
                    {
                        il::indirect_direction_target.uav,
                        il::indirect_diffuse_target.uav,
                        diagnostic_ready ? il::diagnostic_target.uav : fallback_outputs[1],
                        il::occlusion_direction_target.uav,
                    },
                    width, height);

  // 6. Average the trace result over frames. Without the pass's images the
  // application reads the trace result directly. A replay of this scene's
  // lists traced the same sample, so it reuses the average without adding
  // to it.
  const auto ensure_history = [&](lighting::LightTarget& target) { return EnsureLightTarget(device, &target, width, height); };
  const bool temporal_ready = std::ranges::all_of(il::history, ensure_history) && std::ranges::all_of(il::history_receiver, ensure_history)
                              && std::ranges::all_of(il::history_direction, ensure_history)
                              && std::ranges::all_of(il::history_occlusion_direction, ensure_history)
                              && EnsureLightPass(device, &il::temporal_pass, "mgsv: GT-VBGI temporal created", "gtvbgi_temporal", __gtvbgi_temporal);
  const bool previous_ready = temporal_ready && history_valid && il::history_size == std::array<uint32_t, 2>{width, height};
  if (temporal_ready && (!previous_ready || camera.reservation != previous.reservation)) {
    const uint32_t slot = il::history_slot ^ 1u;
    const std::array<reshade::api::resource_view, lighting::LIGHT_INPUT_COUNT> temporal_sources = {
        frame.depth,
        il::indirect_diffuse_target.view,
        il::indirect_direction_target.view,
        il::occlusion_direction_target.view,
        fallback_input,
        previous_ready ? il::history[il::history_slot].view : fallback_input,
        previous_ready ? il::history_receiver[il::history_slot].view : fallback_input,
        previous_ready ? il::history_direction[il::history_slot].view : fallback_input,
        previous_ready ? il::history_occlusion_direction[il::history_slot].view : fallback_input,
        {reinterpret_cast<uintptr_t>(temporal.motion.object_velocity.Get())},
    };
    DispatchLightPass(cmd_list, &il::temporal_pass, constants, temporal_sources,
                      {il::history[slot].uav, il::history_receiver[slot].uav, il::history_direction[slot].uav, il::history_occlusion_direction[slot].uav},
                      width, height);
    il::history_slot = slot;
    il::history_size = {width, height};
  } else if (!temporal_ready) {
    il::history_size = {};
  }

  // 6b. Denoise the trace result with NRD on the D3D12 bridge. The temporal
  // average still supplies the direction fits, which the output pass scales
  // to NRD's result. A replay reuses the last output. A rejected submission
  // keeps the temporal average for this frame; an error keeps it until the
  // device is recreated.
  auto& nrd_state = il::denoiser;
  bool nrd_applied = false;
  if ((!nrd_state.attempted || nrd_state.usable) && temporal_ready && camera_valid && il::history_size == std::array<uint32_t, 2>{width, height}
      && EnsureLightTarget(device, &il::denoised, width, height) && EnsureLightTarget(device, &il::denoised_direction, width, height)
      && EnsureLightTarget(device, &il::denoised_occlusion_direction, width, height)
      && EnsureLightPass(device, &il::denoiser_inputs_pass, "mgsv: GT-VBGI NRD inputs created", "gtvbgi_nrd_inputs", __gtvbgi_nrd_inputs)
      && EnsureLightPass(device, &il::denoiser_output_pass, "mgsv: GT-VBGI NRD output created", "gtvbgi_nrd_output", __gtvbgi_nrd_output)) {
    try {
      auto& bridge = rendering::d3d12_bridge::Get(reinterpret_cast<ID3D11Device*>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
      if (nrd_state.device != bridge.device12) {
        // The bridge drains its queue before releasing an old device.
        nrd_state = {};
        nrd_state.device = bridge.device12;
      }
      const auto& last = nrd_state.previous_camera;
      const bool same_size = nrd_state.runtime != nullptr && nrd_state.runtime->size == std::array<uint32_t, 2>{width, height};
      const bool same_view = last.valid && same_size && camera.owner_generation == last.owner_generation
                             && camera.reset_generation == last.reset_generation && camera.viewport_identity == last.viewport_identity
                             && camera.camera_identity == last.camera_identity;
      if (same_view && camera.reservation == last.reservation) {
        nrd_applied = true;
      } else {
        if (!nrd_state.attempted) {
          nrd_state.attempted = true;
          nrd_state.runtime = std::make_unique<rendering::denoising::Runtime>();
          // REBLUR's defaults, with the stabilization pass the reflections drop:
          // the diffuse light was judged in game with it on.
          nrd_state.runtime->Create(bridge.device12.Get(), nrd::Denoiser::REBLUR_DIFFUSE, nrd::ReblurSettings{});
          nrd_state.usable = true;
        }
        if (nrd_state.usable && !same_size) {
          rendering::d3d12_bridge::Drain();
          constexpr std::array formats = {
              DXGI_FORMAT_R16G16_FLOAT,
              DXGI_FORMAT_R10G10B10A2_UNORM,
              DXGI_FORMAT_R32_FLOAT,
              DXGI_FORMAT_R16G16B16A16_FLOAT,
              DXGI_FORMAT_R16G16B16A16_FLOAT,
          };
          for (size_t index = 0u; index < formats.size(); ++index) {
            nrd_state.images[index] = rendering::d3d12_compute::CreateSharedInput(&bridge, width, height, formats[index]);
          }
          rendering::d3d12_bridge::Check(bridge.device11->CreateShaderResourceView(nrd_state.images[4].texture.Get(), nullptr, &nrd_state.output_view),
                                         "Create NRD diffuse output view");
          nrd_state.runtime->Resize(bridge.device12.Get(), width, height);
          nrd_state.previous_camera = {};
        }
        if (nrd_state.usable && nrd_state.constants == nullptr) {
          const D3D11_BUFFER_DESC description = {.ByteWidth = sizeof(il::Denoiser::Constants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
          rendering::d3d12_bridge::Check(bridge.device11->CreateBuffer(&description, nullptr, &nrd_state.constants), "Create NRD diffuse constants");
        }
        // History continues from the last denoised frame when it was this
        // scene's previous camera. Motion then needs the reprojection (b1),
        // bound when the chain's history is valid, and that must lead from the
        // same camera.
        const bool consecutive = same_view && history_valid && camera.reservation == last.reservation + 1u
                                 && previous.reservation == last.reservation;
        if (nrd_state.usable) {
          nrd::CommonSettings settings;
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
          settings.frameIndex = nrd_state.frame_index;
          settings.accumulationMode = consecutive ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::CLEAR_AND_RESTART;
          // The view rotation's transpose: camera.view is column-major, so its
          // first three columns, read as rows, are the inverse rotation's rows.
          il::Denoiser::Constants pass_constants = {.flags = (consecutive ? 1u : 0u)};
          for (uint32_t row = 0u; row < 3u; ++row) {
            std::copy_n(camera.view.begin() + (row * 4u), 3u, pass_constants.view_to_world.begin() + (row * 4u));
          }
          const auto record = [&](const rendering::d3d12_bridge::Dispatch& dispatch) {
            auto& arena = nrd_state.frames[dispatch.slot_index];
            arena.Reset(bridge.device12.Get());
            std::array<ID3D12Resource*, rendering::denoising::Runtime::RESOURCE_COUNT> resources = {};
            resources[static_cast<size_t>(nrd::ResourceType::IN_MV)] = nrd_state.images[0].image.resource.Get();
            resources[static_cast<size_t>(nrd::ResourceType::IN_NORMAL_ROUGHNESS)] = nrd_state.images[1].image.resource.Get();
            resources[static_cast<size_t>(nrd::ResourceType::IN_VIEWZ)] = nrd_state.images[2].image.resource.Get();
            resources[static_cast<size_t>(nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST)] = nrd_state.images[3].image.resource.Get();
            resources[static_cast<size_t>(nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST)] = nrd_state.images[4].image.resource.Get();
            nrd_state.runtime->Record(bridge.device12.Get(), dispatch.commands, &arena, settings, resources, {}, dispatch.timing);
            return true;
          };
          const auto prepare = [&]() {
            context->UpdateSubresource(nrd_state.constants.Get(), 0u, nullptr, &pass_constants, 0u, 0u);
            context->CSSetConstantBuffers(2u, 1u, nrd_state.constants.GetAddressOf());
            const std::array<reshade::api::resource_view, lighting::LIGHT_INPUT_COUNT> inputs = {
                frame.depth,
                frame.normal,
                il::indirect_diffuse_target.view,
                {reinterpret_cast<uintptr_t>(temporal.motion.object_velocity.Get())},
            };
            std::array<reshade::api::resource_view, lighting::LIGHT_OUTPUT_COUNT> outputs = {};
            for (size_t index = 0u; index < outputs.size(); ++index) {
              outputs[index] = {reinterpret_cast<uintptr_t>(nrd_state.images[index].uav.Get())};
            }
            DispatchLightPass(cmd_list, &il::denoiser_inputs_pass, constants, inputs, outputs, width, height);
          };
          if (bridge.ExecuteWork(context, {.id = owner.scene, .generation = owner.generation}, &nrd_state.commands, record, prepare, [] {}, false, rendering::d3d12_timing::Stream::DIFFUSE)) {
            ++nrd_state.frame_index;
            nrd_state.previous_camera = camera;
            const std::array<reshade::api::resource_view, lighting::LIGHT_INPUT_COUNT> inputs = {
                reshade::api::resource_view{reinterpret_cast<uintptr_t>(nrd_state.output_view.Get())},
                il::history[il::history_slot].view,
                il::history_receiver[il::history_slot].view,
                il::history_direction[il::history_slot].view,
                il::history_occlusion_direction[il::history_slot].view,
            };
            DispatchLightPass(cmd_list, &il::denoiser_output_pass, constants, inputs,
                              {il::denoised.uav, il::denoised_direction.uav, il::denoised_occlusion_direction.uav, fallback_outputs[0]}, width, height);
            nrd_applied = true;
            static std::atomic_flag reported = {};
            LogLightOnce(&reported, reshade::log::level::info, "Diffuse light denoised with NRD; lighting=", width, "x", height);
          } else {
            nrd_state.previous_camera = {};
            static std::atomic_flag reported = {};
            LogLightOnce(&reported, reshade::log::level::warning, "NRD diffuse submission skipped: ", bridge.rejection != nullptr ? bridge.rejection : "unknown");
          }
        }
      }
    } catch (const std::exception& error) {
      // After a partial NRD recording its pool state cannot be trusted; keep
      // the temporal average from here on.
      nrd_state.attempted = true;
      nrd_state.usable = false;
      nrd_state.previous_camera = {};
      LogLight(reshade::log::level::warning, "NRD diffuse denoiser stopped; using the temporal average: ", error.what());
    }
  }

  // 7. Apply. The application shader rebuilds the captured native ambient term
  // with its exact sampler, phase weights, and native b5 constants (bound here
  // at s0 and b3), so AO darkens only the ambient part of total diffuse. A
  // missing capture skips diffuse AO but not GI.
  Microsoft::WRL::ComPtr<ID3D11Resource> diffuse_resource;
  reinterpret_cast<ID3D11UnorderedAccessView*>(frame.light.handle)->GetResource(&diffuse_resource);  // NOLINT(performance-no-int-to-ptr)
  auto ambient = lighting::ambient_diffuse::Read(device, diffuse_resource.Get());
  if (ambient != nullptr && (ambient->depth.Get() != depth_resource.Get() || ambient->width != frame.width || ambient->height != frame.height)) {
    ambient.reset();
  }
  if (ambient == nullptr) {
    static std::atomic_flag reported = {};
    LogLightOnce(&reported, reshade::log::level::warning, "ambient diffuse unavailable; diffuse AO is skipped while GI continues");
  }
  auto* const ambient_constants = (ambient != nullptr ? ambient->constants.Get() : nullptr);
  auto* const ambient_sampler = (ambient != nullptr ? ambient->sampler.Get() : lighting::fallback_point_wrap.Get());
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ambient_context;
  if (ambient != nullptr && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ambient_context)))) {
    ambient_context->CSSetConstantBuffers1(3u, 1u, &ambient_constants, &ambient->first_constant, &ambient->constant_count);
  } else {
    context->CSSetConstantBuffers(3u, 1u, &ambient_constants);
  }
  context->CSSetSamplers(0u, 1u, &ambient_sampler);
  const auto result_view = [&](const lighting::LightTarget& nrd_result, const std::array<lighting::LightTarget, 2>& average,
                               const lighting::LightTarget& trace) {
    if (nrd_applied) return nrd_result.view;
    return temporal_ready ? average[il::history_slot].view : trace.view;
  };
  const std::array<reshade::api::resource_view, lighting::LIGHT_INPUT_COUNT> apply_sources = {
      result_view(il::denoised, il::history, il::indirect_diffuse_target),
      frame.depth,
      diagnostic_ready ? il::diagnostic_target.view : fallback_input,
      result_view(il::denoised_direction, il::history_direction, il::indirect_direction_target),
      frame.normal,
      result_view(il::denoised_occlusion_direction, il::history_occlusion_direction, il::occlusion_direction_target),
      ambient != nullptr && ambient->sky_weight_view != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->sky_weight_view.Get())} : fallback_input,
      fallback_input,
      fallback_input,
      fallback_input,
      ambient != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->view.Get())} : fallback_input,
      ambient != nullptr ? reshade::api::resource_view{reinterpret_cast<uintptr_t>(ambient->weight_view.Get())} : fallback_input,
  };
  // Update native diffuse and the eligible scattering copy, preserving their alpha.
  DispatchLightPass(cmd_list, &il::add_pass, constants, apply_sources,
                    {
                        frame.light,
                        multiple_bounces ? il::light_change.uav : fallback_outputs[0],
                        frame.scattering_copy.handle != 0u ? frame.scattering_copy : fallback_outputs[1],
                        fallback_outputs[2],
                    },
                    frame.width, frame.height);
  il::change_recorded = multiple_bounces;
  il::recorded_camera = (camera_valid ? camera : reconstruction::camera_state::CameraFrame{});
  il::recorded_jitter_uv = temporal.current_jitter_uv;
  il::recorded_size = {frame.width, frame.height};
  static std::atomic_flag recorded = {};
  LogLightOnce(&recorded, reshade::log::level::info,
               "GT-VBGI commands recorded; effect=", width, "x", height,
               " noise=IS-FAST",
               " full_resolution=", frame.width, "x", frame.height,
               " scale=", constants.diffuse_resolution_divisor,
               " directions=", constants.diffuse_direction_count,
               " samples_per_side=", constants.diffuse_samples_per_side,
               " ambient_occlusion_strength=", constants.ambient_occlusion_strength,
               " diffuse_bounce_strength=", constants.diffuse_bounce_strength,
               " multiple_bounces=", multiple_bounces,
               " temporal=", temporal_ready,
               " debug_view=", constants.indirect_lighting_debug_view,
               "; command submission is not GPU completion");
}

}  // namespace mgsv::ao

// Scheduling of the lighting chain at the first skin scatter.
namespace mgsv::lighting {

// Called from the first skin scatter's shader callback, with its native inputs
// still bound. Recording keeps owned references and copies constants on the
// GPU. The scheduled callback runs when the command list recorded up to this
// point is submitted, before either skin scatter reads diffuse lighting.
inline void ApplyLightPasses(reshade::api::command_list* cmd_list, const ShaderInjectData& shader_injection) {
  if (cmd_list == nullptr || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  if (!UsesEnhancedIndirectLighting()) return;

  ShaderInjectData constants;
  {
    const std::shared_lock lock(renodx::utils::mutex::global_mutex);
    constants = shader_injection;
    constants.indirect_lighting_debug_view = std::clamp(constants.indirect_lighting_debug_view, 0.f, 18.f);
  }

  // Lighting runs only on the device selected at the first Present, and not during a resize.
  const auto shared_inputs = inputs::Read(cmd_list->get_device());
  if (shared_inputs.device == nullptr) return;

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;

  // Reuse cached UAVs for the native diffuse images instead of creating them on
  // every scatter (see NativeLightViews).
  const auto get_light_view = [](reshade::api::device* device, uint64_t generation, ID3D11Resource* resource) {
    {
      const std::shared_lock lock(native_light_views.mutex);
      if (native_light_views.device == device && native_light_views.generation == generation) {
        for (const auto& entry : native_light_views.entries) {
          if (entry.resource == resource && entry.view != nullptr) return entry.view;
        }
      }
    }
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> created;
    const D3D11_UNORDERED_ACCESS_VIEW_DESC description = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
    };
    if (FAILED(reinterpret_cast<ID3D11Device*>(device->get_native())->CreateUnorderedAccessView(resource, &description, &created))) return created;  // NOLINT(performance-no-int-to-ptr)

    // Evicted views and their textures may trigger destruction callbacks. Move
    // them out of the cache so their final Release happens after unlocking.
    std::array<NativeLightView, NATIVE_LIGHT_VIEW_CACHE_SIZE> retired;
    NativeLightView evicted;
    {
      const std::unique_lock lock(native_light_views.mutex);
      if (native_light_views.device != device || native_light_views.generation != generation) {
        retired.swap(native_light_views.entries);
        native_light_views.device = device;
        native_light_views.generation = generation;
        native_light_views.next_entry = 0u;
      }
      for (const auto& entry : native_light_views.entries) {
        if (entry.resource == resource && entry.view != nullptr) return entry.view;
      }
      const size_t index = native_light_views.next_entry;
      std::swap(evicted, native_light_views.entries[index]);
      native_light_views.entries[index] = {.resource = resource, .view = created};
      native_light_views.next_entry = (index + 1u) % native_light_views.entries.size();
    }
    return created;
  };

  // 1. Retain this scatter's inputs, rather than selecting a global latest frame.
  // The submitted callback captures these references if recording is deferred.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> normal;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> light_source;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> scattering_copy;
  Microsoft::WRL::ComPtr<ID3D11Resource> copied_resource;
  std::array<ID3D11ShaderResourceView*, 3> native_inputs = {};
  context->CSGetShaderResources(0u, static_cast<UINT>(native_inputs.size()), native_inputs.data());
  light_source.Attach(native_inputs[0]);
  depth.Attach(native_inputs[1]);
  normal.Attach(native_inputs[2]);
  if (light_source != nullptr) {
    light_source->GetResource(&copied_resource);
    scattering_copy = get_light_view(cmd_list->get_device(), shared_inputs.generation, copied_resource.Get());
  }
  if (depth == nullptr || normal == nullptr || scattering_copy == nullptr) {
    static std::atomic_flag reported = {};
    mgsv::lighting::LogLightOnce(&reported, reshade::log::level::warning, "skipping lighting: missing scatter bindings depth=",
                                 depth != nullptr, " normal=", normal != nullptr, " copied_light=", scattering_copy != nullptr);
    return;
  }

  D3D11_UNORDERED_ACCESS_VIEW_DESC light_view_desc = {};
  scattering_copy->GetDesc(&light_view_desc);
  if (light_view_desc.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D
      || light_view_desc.Texture2D.MipSlice != 0u) {
    static std::atomic_flag reported = {};
    mgsv::lighting::LogLightOnce(&reported, reshade::log::level::warning,
                                 "skipping lighting: light output must be a 2D view of mip 0; dimension=",
                                 static_cast<uint32_t>(light_view_desc.ViewDimension));
    return;
  }

  Microsoft::WRL::ComPtr<ID3D11Resource> light_resource;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> light_texture;
  scattering_copy->GetResource(light_resource.GetAddressOf());
  if (FAILED(light_resource.As(&light_texture))) {
    static std::atomic_flag reported = {};
    mgsv::lighting::LogLightOnce(&reported, reshade::log::level::warning,
                                 "skipping lighting: light output is not a 2D texture");
    return;
  }

  D3D11_TEXTURE2D_DESC light_desc = {};
  light_texture->GetDesc(&light_desc);
  if (light_desc.Width == 0u || light_desc.Height == 0u
      || light_desc.ArraySize != 1u || light_desc.SampleDesc.Count != 1u) {
    static std::atomic_flag reported = {};
    mgsv::lighting::LogLightOnce(&reported, reshade::log::level::warning,
                                 "skipping lighting: unsupported light output size=", light_desc.Width, "x", light_desc.Height,
                                 " array_size=", light_desc.ArraySize, " samples=", light_desc.SampleDesc.Count);
    return;
  }

  // 2. Reject incompatible size, device, encoding, or read/write aliases before
  // touching native lighting. A float format by itself does not prove linear RGB.
  // These checks cover layouts and ownership, not whether the pixels are current.
  const auto input_error = [&](ID3D11ShaderResourceView* view, DXGI_FORMAT expected_format = DXGI_FORMAT_UNKNOWN) -> const char* {
    if (view == nullptr) return "missing view";
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
    view->GetDesc(&view_desc);
    if (view_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return "view dimension";
    if (view_desc.Texture2D.MostDetailedMip != 0u) return "first mip";
    if (expected_format != DXGI_FORMAT_UNKNOWN && view_desc.Format != expected_format) return "view format";

    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    view->GetResource(resource.GetAddressOf());
    if (FAILED(resource.As(&texture))) return "resource type";
    if (expected_format != DXGI_FORMAT_UNKNOWN) {
      // The native copy is read by the trace, then written by application.
      // Materials must remain separate from that writable image.
      if (resource.Get() == light_resource.Get() && view != light_source.Get()) return "output alias";
      if (view_desc.Texture2D.MipLevels != 1u) return "mip count";
      Microsoft::WRL::ComPtr<ID3D11Device> input_device;
      // ReShade redirects texture GetDevice to its proxy. Views retain the
      // native owner, matching inputs::ReadTexture and device::get_native.
      view->GetDevice(input_device.GetAddressOf());
      if (input_device.Get() != reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native())) return "device";
    }

    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    if (desc.Width != light_desc.Width || desc.Height != light_desc.Height) return "dimensions";
    if (desc.ArraySize != 1u) return "array size";
    if (desc.SampleDesc.Count != 1u) return "sample count";
    return nullptr;
  };
  if (input_error(depth.Get()) != nullptr || input_error(normal.Get()) != nullptr) {
    static std::atomic_flag reported = {};
    mgsv::lighting::LogLightOnce(&reported, reshade::log::level::warning,
                                 "skipping lighting: depth or normal view has an unsupported layout or size; output=",
                                 light_desc.Width, "x", light_desc.Height);
    return;
  }

  // The first scatter reads the copied, unmodified diffuse at t0.
  const bool generation_matches = shared_inputs.materials.generation == shared_inputs.generation;
  const char* source_error = input_error(light_source.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
  const char* specular_error = input_error(shared_inputs.materials.specular.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
  const char* albedo_error = "missing view";
  if (shared_inputs.materials.albedo != nullptr) {
    D3D11_SHADER_RESOURCE_VIEW_DESC albedo_desc = {};
    shared_inputs.materials.albedo->GetDesc(&albedo_desc);
    if (albedo_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
        || albedo_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      albedo_error = input_error(shared_inputs.materials.albedo.Get(), albedo_desc.Format);
    } else {
      albedo_error = "requires sRGB view";
    }
  }
  if (!generation_matches || source_error != nullptr || specular_error != nullptr || albedo_error != nullptr) {
    // Report missing views at startup separately, so that report cannot hide a
    // later rejection once both material views exist. At most two reports per
    // load.
    static std::atomic_flag missing_materials = {};
    static std::atomic_flag rejected_inputs = {};
    mgsv::lighting::LogLightOnce(
        shared_inputs.materials.albedo != nullptr && shared_inputs.materials.specular != nullptr
            ? &rejected_inputs
            : &missing_materials,
        reshade::log::level::warning,
        "raw GT GI inputs rejected; generation_matches=", generation_matches,
        " source=", (source_error != nullptr ? source_error : "ok"),
        " albedo=", (albedo_error != nullptr ? albedo_error : "ok"),
        " specular=", (specular_error != nullptr ? specular_error : "ok"),
        "; skipping custom lighting");
    return;
  }
  // 3. Copy the scatter's geometry constant buffer (b0, 64 bytes used) on the
  // GPU, here in command order. Holding the native buffer is not enough: a
  // later recorded draw can overwrite it.
  Microsoft::WRL::ComPtr<ID3D11Buffer> native_geometry;
  Microsoft::WRL::ComPtr<ID3D11Buffer> geometry;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  UINT geometry_first = 0u;
  UINT geometry_count = 0u;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->CSGetConstantBuffers1(0u, 1u, &native_geometry, &geometry_first, &geometry_count);
  } else {
    context->CSGetConstantBuffers(0u, 1u, &native_geometry);
  }
  if (native_geometry != nullptr) {
    D3D11_BUFFER_DESC description = {};
    native_geometry->GetDesc(&description);
    if (context1 == nullptr) {
      geometry_count = description.ByteWidth / 16u;
    }
    if (geometry_count >= 4u && (static_cast<uint64_t>(geometry_first) * 16u) + 64u <= description.ByteWidth) {
      description.Usage = D3D11_USAGE_DEFAULT;
      description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      description.CPUAccessFlags = 0u;
      description.MiscFlags = 0u;
      description.StructureByteStride = 0u;
      auto* native_device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
      if (SUCCEEDED(native_device->CreateBuffer(&description, nullptr, &geometry))) {
        context->CopyResource(geometry.Get(), native_geometry.Get());
      }
    }
  }
  // 4. At submission, find the native diffuse image the copy was made from,
  // using the producer record published with the copy. The lambda holds
  // references to everything the deferred work uses.
  const auto apply = [width = light_desc.Width, height = light_desc.Height, constants, geometry, geometry_first, geometry_count,
                      depth, normal, light_source, scattering_copy,
                      albedo = shared_inputs.materials.albedo,
                      specular = shared_inputs.materials.specular,
                      generation = shared_inputs.generation, get_light_view](reshade::api::command_list* submitted, const mgsv::rendering::submission::Execution& /*execution*/) {
    // The game replays cached lists, often for many frames on end. A replay
    // draws the native diffuse light and makes the native copy again, which
    // publishes the copy's association again, so the chain applies once on
    // every execution. The mode can change while a list is replayed.
    if (!UsesEnhancedIndirectLighting()) return;
    const auto selected = inputs::ReadSelection(submitted->get_device());
    if (selected.device == nullptr || selected.generation != generation) return;
    auto* submitted_context = reinterpret_cast<ID3D11DeviceContext*>(submitted->get_native());  // NOLINT(performance-no-int-to-ptr)
    Microsoft::WRL::ComPtr<ID3D11Resource> copied;
    Microsoft::WRL::ComPtr<ID3D11Resource> diffuse;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> diffuse_texture;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> light;
    light_source->GetResource(&copied);
    UINT bytes = sizeof(ID3D11Resource*);
    if (FAILED(copied->GetPrivateData(temporal_inputs::DIFFUSE_SOURCE_GUID, &bytes, diffuse.GetAddressOf())) || diffuse == nullptr
        || FAILED(diffuse.As(&diffuse_texture))) {
      static std::atomic_flag reported = {};
      LogLightOnce(&reported, reshade::log::level::warning, "skipping lighting: diffuse copy has no qualified submitted source");
      return;
    }
    // Consume the association: each submitted native copy allows exactly one
    // lighting application.
    copied->SetPrivateDataInterface(temporal_inputs::DIFFUSE_SOURCE_GUID, nullptr);
    D3D11_TEXTURE2D_DESC description = {};
    diffuse_texture->GetDesc(&description);
    if (diffuse == copied || description.Width != width || description.Height != height
        || description.ArraySize != 1u || description.MipLevels != 1u || description.SampleDesc.Count != 1u) return;
    light = get_light_view(submitted->get_device(), generation, diffuse.Get());
    if (light == nullptr) return;
    // Use the prepared source only if this submitted copy wrote it from the
    // same diffuse, albedo, normal, and depth inputs. Compare the underlying
    // textures and formats, since matching dimensions do not identify a view.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prepared;
    bytes = sizeof(ID3D11ShaderResourceView*);
    copied->GetPrivateData(temporal_inputs::PREPARED_SOURCE_GUID, &bytes, prepared.GetAddressOf());
    const auto prepared_inputs = source_preparation::Read(submitted->get_device(), copied.Get());
    if (prepared_inputs == nullptr || prepared_inputs->srv != prepared) {
      prepared.Reset();
    } else {
      const std::array<ID3D11ShaderResourceView*, 3> expected = {albedo.Get(), normal.Get(), depth.Get()};
      const std::array<size_t, 3> slots = {2u, 3u, 4u};
      for (size_t index = 0u; index < slots.size(); ++index) {
        if (prepared_inputs->inputs[slots[index]].Get() == expected[index]) continue;
        Microsoft::WRL::ComPtr<ID3D11Resource> source;
        Microsoft::WRL::ComPtr<ID3D11Resource> current;
        prepared_inputs->inputs[slots[index]]->GetResource(&source);
        expected[index]->GetResource(&current);
        D3D11_SHADER_RESOURCE_VIEW_DESC source_view = {};
        D3D11_SHADER_RESOURCE_VIEW_DESC current_view = {};
        prepared_inputs->inputs[slots[index]]->GetDesc(&source_view);
        expected[index]->GetDesc(&current_view);
        if (source != current || source_view.Format != current_view.Format) prepared.Reset();
      }
      Microsoft::WRL::ComPtr<ID3D11Resource> source;
      prepared_inputs->inputs[0]->GetResource(&source);
      if (source != diffuse) prepared.Reset();
    }
    if (prepared != nullptr) {
      static std::atomic_flag reported = {};
      LogLightOnce(&reported, reshade::log::level::info, "Shared source radiance: submitted native copy matched; FP32 source reused by diffuse GI");
    } else {
      static std::atomic_flag reported = {};
      LogLightOnce(&reported, reshade::log::level::info, "Shared source radiance unavailable for this copy; using trace source loads");
    }
    // 5. Preserve state once around the complete chain. Clear displaced graphics
    // reads as well as compute inputs before making the native images writable.
    const auto previous_state = mgsv::rendering::d3d11_compute_state::Capture(submitted);
    // The native copy can leave these lighting images bound in graphics slots.
    const std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> empty = {};
    submitted_context->VSSetShaderResources(0u, static_cast<UINT>(empty.size()), empty.data());
    submitted_context->HSSetShaderResources(0u, static_cast<UINT>(empty.size()), empty.data());
    submitted_context->DSSetShaderResources(0u, static_cast<UINT>(empty.size()), empty.data());
    submitted_context->GSSetShaderResources(0u, static_cast<UINT>(empty.size()), empty.data());
    submitted_context->PSSetShaderResources(0u, static_cast<UINT>(empty.size()), empty.data());
    if (geometry != nullptr) {
      Microsoft::WRL::ComPtr<ID3D11DeviceContext1> submitted_context1;
      auto* buffer = geometry.Get();
      if (SUCCEEDED(submitted_context->QueryInterface(IID_PPV_ARGS(&submitted_context1)))) {
        submitted_context1->CSSetConstantBuffers1(0u, 1u, &buffer, &geometry_first, &geometry_count);
      } else {
        submitted_context->CSSetConstantBuffers(0u, 1u, &buffer);
      }
    }
    const LightFrame submitted_frame = {
        .depth = {reinterpret_cast<uintptr_t>(depth.Get())},
        .normal = {reinterpret_cast<uintptr_t>(normal.Get())},
        .light = {reinterpret_cast<uintptr_t>(light.Get())},
        .light_source = {reinterpret_cast<uintptr_t>(light_source.Get())},
        .albedo = {reinterpret_cast<uintptr_t>(albedo.Get())},
        .specular = {reinterpret_cast<uintptr_t>(specular.Get())},
        .scattering_copy = {reinterpret_cast<uintptr_t>(scattering_copy.Get())},
        .prepared_source = {reinterpret_cast<uintptr_t>(prepared.Get())},
        .width = width,
        .height = height,
    };
    mgsv::ao::Apply(submitted_frame, submitted, constants, temporal_inputs::Read(submitted->get_device(), submitted_frame.depth));
    mgsv::rendering::d3d11_compute_state::Restore(submitted, previous_state);
  };
  if (geometry != nullptr && mgsv::rendering::submission::Schedule(cmd_list, {.run = apply})) return;

  // Without a constants copy or a free submission slot, record the chain
  // directly on this context.
  const mgsv::rendering::submission::ExecutionGuard execution_guard;
  apply(cmd_list, {.first = true});
}

}  // namespace mgsv::lighting

#endif  // SRC_GAMES_MGSV_LIGHTING_HPP_
