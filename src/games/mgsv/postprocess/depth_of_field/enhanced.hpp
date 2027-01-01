// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_ENHANCED_HPP_
#define RENODX_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_ENHANCED_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include <d3d12.h>
#include <wrl/client.h>

#include <embed/dof_combine.h>
#include <embed/dof_gather.h>
#include <embed/dof_prefilter.h>
#include <embed/dof_tile_dilate.h>

#include "../../reconstruction/frame_inputs.hpp"
#include "../../reconstruction/logging.hpp"
#include "../../rendering/d3d12_capture.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/d3d12_timing.hpp"
#include "../../rendering/live_shaders.hpp"

// Block 2 D3D12 Enhanced Depth of Field (SM 6.8). Runs after temporal_depth on
// the exposed linear working image and unjittered reverse-Z depth. It always
// authors Vanilla Extra High scatter: Limited Scatter in gameplay, Full Scatter
// when a cutscene or camera asks. The gather math can differ from the native
// sprite chain.
namespace mgsv::postprocess::depth_of_field::enhanced {

namespace compute = rendering::d3d12_compute;

inline constexpr float REFERENCE_WIDTH = 1920.f;
inline constexpr float REFERENCE_CUTOFF = 0.85f;
inline constexpr float MAXIMUM_CUTOFF = 2.f;
inline constexpr float NEAR_RADIUS_CAP = 6.f;
inline constexpr float FULL_COC_LIMIT = 255.f;
inline constexpr uint32_t NEAR_RADIUS_CAP_FLAG = 1u;
inline constexpr uint32_t SCATTER_FLAG = 8u;
inline constexpr UINT PYRAMID_MIPS = 5u;

// Menu setting binding: 0 = Vanilla, 1 = Enhanced.
inline float mode = 1.f;
// Host gate updated on Present under ExecutionGuard.
inline std::atomic<bool> active = false;
// Set alongside reconstruction::input_capture::probe_fill_only to keep the
// native DoF path when reconstruction is forced to fill-only.
inline std::atomic<bool> fill_only = false;

struct alignas(16) DofConstants {
  std::array<uint32_t, 2> output_size = {};
  std::array<uint32_t, 2> half_size = {};
  std::array<uint32_t, 2> tile_size = {};
  std::array<float, 2> inv_output_size = {};
  std::array<float, 2> inv_half_size = {};
  float depth_x = 0.f;
  float depth_y = 0.f;
  float focus_z = 1.f;
  float coc_scale_px = 0.f;
  float max_near_px = 0.f;
  float max_far_px = 0.f;
  float smallest_blur_px = 0.85f;
  uint32_t dilate_tiles = 0u;
  std::array<float, 2> jitter_uv = {};
  std::array<uint32_t, 2> alloc_half_size = {};
  std::array<float, 2> inv_alloc_half_size = {};
  uint32_t pyramid_mips = PYRAMID_MIPS;
  std::array<float, 3> dof_end_pad = {};
};
static_assert(sizeof(DofConstants) == 112u);
static_assert(offsetof(DofConstants, alloc_half_size) == 80u);
static_assert(offsetof(DofConstants, pyramid_mips) == 96u);

struct SceneParams {
  uint64_t scene = 0u;
  uint64_t owner_generation = 0u;
  uint32_t flags = 0u;
  std::array<float, 9> values = {};
  bool scatter = false;
  bool bypassed = false;
  uint64_t token = 0u;
};

struct ParamHistory {
  std::shared_mutex mutex;
  std::vector<SceneParams> active_scenes;
  uint64_t next_token = 1u;
};
inline ParamHistory param_history;

struct LogState {
  std::shared_mutex mutex;
  uint64_t scene = 0u;
  uint32_t flags = 0u;
  UINT output_width = 0u;
  float focus_z = 0.f;
  float coc_scale_px = 0.f;
  float max_near_px = 0.f;
  float max_far_px = 0.f;
  bool initialized = false;
};
inline LogState log_state;

struct Runtime {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  compute::Pipeline prefilter;
  compute::Pipeline tile_dilate;
  compute::Pipeline gather;
  compute::Pipeline combine;
  Microsoft::WRL::ComPtr<ID3D12Resource> far_half;
  Microsoft::WRL::ComPtr<ID3D12Resource> near_half;
  Microsoft::WRL::ComPtr<ID3D12Resource> coc_half;
  Microsoft::WRL::ComPtr<ID3D12Resource> tile_coc;
  Microsoft::WRL::ComPtr<ID3D12Resource> tile_dilated;
  Microsoft::WRL::ComPtr<ID3D12Resource> far_blur;
  Microsoft::WRL::ComPtr<ID3D12Resource> near_blur;
  UINT output_width = 0u;
  UINT output_height = 0u;
  UINT half_width = 0u;
  UINT half_height = 0u;
  UINT alloc_half_width = 0u;
  UINT alloc_half_height = 0u;
  UINT tile_width = 0u;
  UINT tile_height = 0u;
  uint32_t shader_revision = 0u;
  bool ready = false;
};
inline Runtime runtime;

[[nodiscard]] inline uint64_t RegisterScene(uint64_t scene, uint64_t owner_generation) {
  if (scene == 0u || !active.load(std::memory_order_acquire) || fill_only.load(std::memory_order_acquire)) return 0u;
  const std::unique_lock lock(param_history.mutex);
  const uint64_t token = (param_history.next_token == 0u ? 1u : param_history.next_token++);
  param_history.active_scenes.push_back({
      .scene = scene,
      .owner_generation = owner_generation,
      .token = token,
  });
  return token;
}

inline void UnregisterScene(uint64_t token) {
  if (token == 0u) return;
  const std::unique_lock lock(param_history.mutex);
  for (size_t index = param_history.active_scenes.size(); index > 0u; --index) {
    if (param_history.active_scenes[index - 1u].token == token) {
      param_history.active_scenes.erase(param_history.active_scenes.begin() + static_cast<std::ptrdiff_t>(index - 1u));
      return;
    }
  }
}

[[nodiscard]] inline bool HasRegisteredScene(uint64_t scene, uint64_t owner_generation) {
  if (scene == 0u || !active.load(std::memory_order_acquire) || fill_only.load(std::memory_order_acquire)) return false;
  const std::shared_lock lock(param_history.mutex);
  for (size_t index = param_history.active_scenes.size(); index > 0u; --index) {
    const auto& entry = param_history.active_scenes[index - 1u];
    if (entry.scene == scene && entry.owner_generation == owner_generation) return true;
  }
  return false;
}

[[nodiscard]] inline bool TryBypassNativeDof(uint64_t scene, uint64_t owner_generation, const float* parameters, bool upscaling_ok) {
  if (scene == 0u || parameters == nullptr) return false;
  const auto flags = std::bit_cast<uint32_t>(parameters[8]);
  if ((flags & SCATTER_FLAG) == 0u) return false;
  const std::unique_lock lock(param_history.mutex);
  for (size_t index = param_history.active_scenes.size(); index > 0u; --index) {
    auto& entry = param_history.active_scenes[index - 1u];
    if (entry.scene == scene && entry.owner_generation == owner_generation) {
      entry.flags = flags;
      entry.scatter = true;
      std::memcpy(entry.values.data(), parameters, sizeof(entry.values));
      entry.bypassed = upscaling_ok;
      return entry.bypassed;
    }
  }
  return false;
}

[[nodiscard]] inline bool TryGetBypassedParams(uint64_t scene, uint64_t owner_generation, SceneParams* out) {
  if (scene == 0u || out == nullptr) return false;
  const std::shared_lock lock(param_history.mutex);
  for (size_t index = param_history.active_scenes.size(); index > 0u; --index) {
    const auto& entry = param_history.active_scenes[index - 1u];
    if (entry.scene == scene && entry.owner_generation == owner_generation && entry.bypassed) {
      *out = entry;
      return true;
    }
  }
  return false;
}

[[nodiscard]] inline bool HasRuntimeResources() {
  return runtime.ready || runtime.far_half != nullptr || runtime.device != nullptr;
}

inline bool NeedsResize(UINT output_width, UINT output_height) {
  return runtime.far_half != nullptr && (runtime.output_width != output_width || runtime.output_height != output_height);
}

inline bool NeedsShaderReload() {
  return runtime.ready && runtime.shader_revision != rendering::live_shaders::Revision();
}

inline void InvalidatePipelines() {
  runtime.prefilter = {};
  runtime.tile_dilate = {};
  runtime.gather = {};
  runtime.combine = {};
  runtime.ready = false;
}

inline void InvalidateSize() {
  runtime.far_half.Reset();
  runtime.near_half.Reset();
  runtime.coc_half.Reset();
  runtime.tile_coc.Reset();
  runtime.tile_dilated.Reset();
  runtime.far_blur.Reset();
  runtime.near_blur.Reset();
  runtime.output_width = 0u;
  runtime.output_height = 0u;
  runtime.half_width = 0u;
  runtime.half_height = 0u;
  runtime.alloc_half_width = 0u;
  runtime.alloc_half_height = 0u;
  runtime.tile_width = 0u;
  runtime.tile_height = 0u;
}

inline void Destroy() {
  // Active scene registrations remain owned by live SceneJob instances so
  // already-bypassed queued scenes still execute Enhanced DoF after a toggle.
  runtime = {};
}

// Expects linear_output, depth_resource, and scene_alpha in
// NON_PIXEL_SHADER_RESOURCE, and encoded_output in UNORDERED_ACCESS. Writes the
// encoded scene and leaves the inputs in their incoming states.
[[nodiscard]] inline bool Record(ID3D12Device* device12, ID3D12GraphicsCommandList* commands,
                                 compute::Frame* frame, ID3D12Resource* linear_output,
                                 ID3D12Resource* depth_resource, ID3D12Resource* scene_alpha,
                                 ID3D12Resource* encoded_output, const reconstruction::ValidatedFrameInputs& inputs,
                                 const SceneParams& params, UINT output_width, UINT output_height,
                                 std::array<float, 2> jitter_uv, rendering::d3d12_timing::Scope* timing) {
  if (device12 == nullptr || commands == nullptr || frame == nullptr || linear_output == nullptr
      || depth_resource == nullptr || scene_alpha == nullptr || encoded_output == nullptr
      || output_width < 32u || output_height < 32u
      || !params.bypassed) {
    return false;
  }
  if ((params.flags & SCATTER_FLAG) == 0u) return false;
  const bool bit0 = (params.flags & NEAR_RADIUS_CAP_FLAG) != 0u;
  const float scale_px = static_cast<float>(output_width) / 1280.f;
  const float focus_z = std::max(params.values[1], 1.0e-4f);
  const float coc_scale_px = scale_px * params.values[0];
  const float raw_near = (bit0 ? std::min(params.values[5], NEAR_RADIUS_CAP) : params.values[5]);
  const float max_near_px = std::clamp(scale_px * raw_near, 0.f, 256.f);
  const float raw_far = (params.values[6] > 0.f ? params.values[6] : FULL_COC_LIMIT);
  const float max_far_px = std::min(scale_px * raw_far, 256.f);
  const float smallest_blur_px = std::min(MAXIMUM_CUTOFF, static_cast<float>(output_width) * (REFERENCE_CUTOFF / REFERENCE_WIDTH));
  bool should_log = false;
  {
    const std::unique_lock lock(log_state.mutex);
    should_log = !log_state.initialized
                 || params.flags != log_state.flags
                 || output_width != log_state.output_width
                 || std::fabs(focus_z - log_state.focus_z) > 1.f
                 || std::fabs(coc_scale_px - log_state.coc_scale_px) > 2.f
                 || std::fabs(max_near_px - log_state.max_near_px) > 1.f
                 || std::fabs(max_far_px - log_state.max_far_px) > 1.f;
    if (should_log) {
      log_state.scene = inputs.camera.scene;
      log_state.flags = params.flags;
      log_state.output_width = output_width;
      log_state.focus_z = focus_z;
      log_state.coc_scale_px = coc_scale_px;
      log_state.max_near_px = max_near_px;
      log_state.max_far_px = max_far_px;
      log_state.initialized = true;
    }
  }
  if (should_log) {
    reconstruction::logging::Info("enhanced DoF params scene=", inputs.camera.scene,
                                  " output_width=", output_width,
                                  " values0=", params.values[0], " values1=", params.values[1],
                                  " values5=", params.values[5], " values6=", params.values[6],
                                  " focus_z=", focus_z, " coc_scale_px=", coc_scale_px,
                                  " max_near_px=", max_near_px, " max_far_px=", max_far_px,
                                  " flags=", params.flags,
                                  " depth_x=", inputs.camera.device_to_view_depth[0],
                                  " depth_y=", inputs.camera.device_to_view_depth[1]);
  }
  if (!std::isfinite(coc_scale_px) || !std::isfinite(focus_z) || !std::isfinite(max_near_px) || !std::isfinite(max_far_px)
      || coc_scale_px <= 1.0e-5f || std::max(max_near_px, max_far_px) <= smallest_blur_px) {
    return false;
  }

  if (runtime.device.Get() != device12) {
    runtime = {};
    runtime.device = device12;
  }
  if (!runtime.ready) {
    runtime.prefilter.Create(device12, rendering::live_shaders::Bytes("dof_prefilter", __dof_prefilter), 2u, (3u * PYRAMID_MIPS) + 1u, 1u);
    runtime.tile_dilate.Create(device12, rendering::live_shaders::Bytes("dof_tile_dilate", __dof_tile_dilate), 1u, 1u, 1u);
    runtime.gather.Create(device12, rendering::live_shaders::Bytes("dof_gather", __dof_gather), 4u, 2u, 1u);
    runtime.combine.Create(device12, rendering::live_shaders::Bytes("dof_combine", __dof_combine), 6u, 1u, 1u);
    runtime.shader_revision = rendering::live_shaders::Revision();
    runtime.ready = true;
  }
  if (runtime.far_half == nullptr || runtime.output_width != output_width || runtime.output_height != output_height) {
    const UINT half_w = (output_width + 1u) / 2u;
    const UINT half_h = (output_height + 1u) / 2u;
    const UINT alloc_half_w = (half_w + 15u) & ~15u;
    const UINT alloc_half_h = (half_h + 15u) & ~15u;
    const UINT tile_w = (output_width + 15u) / 16u;
    const UINT tile_h = (output_height + 15u) / 16u;
    runtime.far_half = compute::CreateTexture(device12, alloc_half_w, alloc_half_h, DXGI_FORMAT_R16G16B16A16_FLOAT, PYRAMID_MIPS);
    runtime.near_half = compute::CreateTexture(device12, alloc_half_w, alloc_half_h, DXGI_FORMAT_R16G16B16A16_FLOAT, PYRAMID_MIPS);
    runtime.coc_half = compute::CreateTexture(device12, alloc_half_w, alloc_half_h, DXGI_FORMAT_R16G16_FLOAT, PYRAMID_MIPS);
    runtime.tile_coc = compute::CreateTexture(device12, tile_w, tile_h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    runtime.tile_dilated = compute::CreateTexture(device12, tile_w, tile_h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    runtime.far_blur = compute::CreateTexture(device12, half_w, half_h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    runtime.near_blur = compute::CreateTexture(device12, half_w, half_h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    runtime.output_width = output_width;
    runtime.output_height = output_height;
    runtime.half_width = half_w;
    runtime.half_height = half_h;
    runtime.alloc_half_width = alloc_half_w;
    runtime.alloc_half_height = alloc_half_h;
    runtime.tile_width = tile_w;
    runtime.tile_height = tile_h;
  }

  // Match the gather mip choice so unused levels stay unwritten, including a
  // large near disc whose search radius is half the dilated tile CoC.
  const float near_search = std::max(0.5f * max_near_px, 1.f);
  const float far_search = std::max(0.5f * max_far_px, 1.f);
  const int near_mip = std::max(0, static_cast<int>(std::floor(std::log2(near_search / 2.f))));
  const float far_target = (far_search >= 8.f) ? 4.5f : 3.25f;
  const int far_mip = (far_search >= far_target)
                          ? std::max(1, static_cast<int>(std::floor(std::log2(far_search / far_target))))
                          : 0;
  const uint32_t pyramid_mips = std::min(PYRAMID_MIPS, static_cast<uint32_t>(std::max(near_mip, far_mip) + 1));
  const DofConstants constants = {
      .output_size = {output_width, output_height},
      .half_size = {runtime.half_width, runtime.half_height},
      .tile_size = {runtime.tile_width, runtime.tile_height},
      .inv_output_size = {1.f / static_cast<float>(output_width), 1.f / static_cast<float>(output_height)},
      .inv_half_size = {1.f / static_cast<float>(runtime.half_width), 1.f / static_cast<float>(runtime.half_height)},
      .depth_x = inputs.camera.device_to_view_depth[0],
      .depth_y = inputs.camera.device_to_view_depth[1],
      .focus_z = focus_z,
      .coc_scale_px = coc_scale_px,
      .max_near_px = max_near_px,
      .max_far_px = max_far_px,
      .smallest_blur_px = smallest_blur_px,
      .dilate_tiles = (std::max(max_near_px, max_far_px) > smallest_blur_px)
                          ? std::min(static_cast<uint32_t>(std::ceil(std::max(max_near_px, max_far_px) / 16.f)), 16u)
                          : 0u,
      .jitter_uv = jitter_uv,
      .alloc_half_size = {runtime.alloc_half_width, runtime.alloc_half_height},
      .inv_alloc_half_size = {1.f / static_cast<float>(runtime.alloc_half_width), 1.f / static_cast<float>(runtime.alloc_half_height)},
      .pyramid_mips = pyramid_mips,
  };
  const D3D12_GPU_VIRTUAL_ADDRESS constants_address = frame->Upload(&constants, sizeof(constants));

  auto* far_half = runtime.far_half.Get();
  auto* near_half = runtime.near_half.Get();
  auto* coc_half = runtime.coc_half.Get();
  auto* tile_coc = runtime.tile_coc.Get();
  auto* tile_dilated = runtime.tile_dilated.Get();
  auto* far_blur = runtime.far_blur.Get();
  auto* near_blur = runtime.near_blur.Get();

  // Pass 1: single-pass 5-mip premultiplied prefilter + 16x16 tile CoC bounds.
  compute::Transition(commands, far_half, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(commands, near_half, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(commands, coc_half, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(commands, tile_coc, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  {
    const UINT first = frame->Allocate(2u + (3u * PYRAMID_MIPS) + 1u);
    device12->CreateShaderResourceView(linear_output, nullptr, frame->Cpu(first));
    device12->CreateShaderResourceView(depth_resource, nullptr, frame->Cpu(first + 1u));
    for (UINT mip = 0u; mip < PYRAMID_MIPS; ++mip) {
      const D3D12_UNORDERED_ACCESS_VIEW_DESC color_uav = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
          .Texture2D = {.MipSlice = mip},
      };
      const D3D12_UNORDERED_ACCESS_VIEW_DESC coc_uav = {
          .Format = DXGI_FORMAT_R16G16_FLOAT,
          .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
          .Texture2D = {.MipSlice = mip},
      };
      device12->CreateUnorderedAccessView(far_half, nullptr, &color_uav, frame->Cpu(first + 2u + mip));
      device12->CreateUnorderedAccessView(near_half, nullptr, &color_uav, frame->Cpu(first + 2u + PYRAMID_MIPS + mip));
      device12->CreateUnorderedAccessView(coc_half, nullptr, &coc_uav, frame->Cpu(first + 2u + (2u * PYRAMID_MIPS) + mip));
    }
    device12->CreateUnorderedAccessView(tile_coc, nullptr, nullptr, frame->Cpu(first + 2u + (3u * PYRAMID_MIPS)));
    runtime.prefilter.Bind(commands, *frame, first);
    commands->SetComputeRootConstantBufferView(1u, constants_address);
    commands->Dispatch(runtime.alloc_half_width / 16u, runtime.alloc_half_height / 16u, 1u);
    if (timing != nullptr) {
      timing->Mark("dof prefilter");
    }
  }

  // Pass 2: tile near-CoC and far-CoC dilation.
  compute::Transition(commands, tile_coc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, tile_dilated, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  {
    const UINT first = frame->Allocate(2u);
    device12->CreateShaderResourceView(tile_coc, nullptr, frame->Cpu(first));
    device12->CreateUnorderedAccessView(tile_dilated, nullptr, nullptr, frame->Cpu(first + 1u));
    runtime.tile_dilate.Bind(commands, *frame, first);
    commands->SetComputeRootConstantBufferView(1u, constants_address);
    commands->Dispatch((runtime.tile_width + 7u) / 8u, (runtime.tile_height + 7u) / 8u, 1u);
    if (timing != nullptr) {
      timing->Mark("dof tile dilate");
    }
  }

  // Pass 3: half-res circular gather for both layers on active tiles.
  compute::Transition(commands, far_half, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, near_half, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, coc_half, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, tile_dilated, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, tile_coc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, far_blur, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(commands, near_blur, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  {
    const UINT first = frame->Allocate(6u);
    const D3D12_SHADER_RESOURCE_VIEW_DESC color_srv = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MipLevels = pyramid_mips},
    };
    const D3D12_SHADER_RESOURCE_VIEW_DESC coc_srv = {
        .Format = DXGI_FORMAT_R16G16_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MipLevels = pyramid_mips},
    };
    device12->CreateShaderResourceView(far_half, &color_srv, frame->Cpu(first));
    device12->CreateShaderResourceView(near_half, &color_srv, frame->Cpu(first + 1u));
    device12->CreateShaderResourceView(coc_half, &coc_srv, frame->Cpu(first + 2u));
    device12->CreateShaderResourceView(tile_dilated, nullptr, frame->Cpu(first + 3u));
    device12->CreateUnorderedAccessView(far_blur, nullptr, nullptr, frame->Cpu(first + 4u));
    device12->CreateUnorderedAccessView(near_blur, nullptr, nullptr, frame->Cpu(first + 5u));
    runtime.gather.Bind(commands, *frame, first);
    commands->SetComputeRootConstantBufferView(1u, constants_address);
    commands->Dispatch((runtime.half_width + 7u) / 8u, (runtime.half_height + 7u) / 8u, 1u);
    if (timing != nullptr) {
      timing->Mark("dof gather");
    }
  }

  // Pass 4: full-res composite and encode. Sharp tiles still write, because this
  // pass also owns the encode.
  compute::Transition(commands, far_blur, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, near_blur, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, far_half, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, near_half, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, coc_half, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  {
    const UINT first = frame->Allocate(7u);
    device12->CreateShaderResourceView(depth_resource, nullptr, frame->Cpu(first));
    device12->CreateShaderResourceView(tile_dilated, nullptr, frame->Cpu(first + 1u));
    device12->CreateShaderResourceView(far_blur, nullptr, frame->Cpu(first + 2u));
    device12->CreateShaderResourceView(near_blur, nullptr, frame->Cpu(first + 3u));
    device12->CreateShaderResourceView(linear_output, nullptr, frame->Cpu(first + 4u));
    device12->CreateShaderResourceView(scene_alpha, nullptr, frame->Cpu(first + 5u));
    device12->CreateUnorderedAccessView(encoded_output, nullptr, nullptr, frame->Cpu(first + 6u));
    runtime.combine.Bind(commands, *frame, first);
    commands->SetComputeRootConstantBufferView(1u, constants_address);
    commands->Dispatch((output_width + 7u) / 8u, (output_height + 7u) / 8u, 1u);
    if (timing != nullptr) {
      timing->Mark("dof combine");
    }
  }

  compute::Transition(commands, tile_dilated, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, far_blur, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, near_blur, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(device12, commands, "dof_tile_dilated", tile_dilated, D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(device12, commands, "dof_far_blur", far_blur, D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(device12, commands, "dof_near_blur", near_blur, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

}  // namespace mgsv::postprocess::depth_of_field::enhanced

#endif  // RENODX_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_ENHANCED_HPP_
