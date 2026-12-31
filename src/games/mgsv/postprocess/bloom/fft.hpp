// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_POSTPROCESS_BLOOM_FFT_HPP_
#define RENODX_GAMES_MGSV_POSTPROCESS_BLOOM_FFT_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <vector>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/bloom_downsample.h>
#include <embed/bloom_fft_h.h>
#include <embed/bloom_fft_v.h>
#include <embed/bloom_kernel.h>
#include <embed/bloom_near_upsample.h>

#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_capture.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/d3d12_timing.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/probe_api.hpp"
#include "../../rendering/shared_texture.hpp"
#include "../scene_pyramid.hpp"

// 2D FFT optical convolution bloom run on D3D12 inside Block 2's existing
// reconstruction submission (zero extra API round trips) using SM 6.8 (DXC)
// compute shaders. Reuses the shared Block 2 scene_pyramid (1/2..1/16) as input
// to a 512x512 FP32 radix-2 FFT with wave-shuffle sub-FFTs and 64-texel mirror
// padding around a 384x216 active image, a GPU-computed apodized circular
// Fraunhofer + steep halo DC-normalized PSF (R_MAX = 62; polygonal blades
// live-tunable), a 7-mip 4-tap bilinear mip chain, 37-tap multi-element
// HDR optical ghosts, and a half-resolution near-field optical glare upsample.
namespace mgsv::postprocess::bloom::fft {

namespace compute = rendering::d3d12_compute;

inline constexpr UINT ACTIVE_WIDTH = 384u;
inline constexpr UINT ACTIVE_HEIGHT = 216u;
inline constexpr UINT FFT_SIZE = 512u;
inline constexpr UINT PADDED_HEIGHT = 344u;

inline std::atomic<bool> active = false;
inline std::atomic<bool> suppress_native_flares = true;

inline bool ShouldSuppressNativeLensFlares() {
  return active.load(std::memory_order_acquire) && suppress_native_flares.load(std::memory_order_relaxed);
}

struct SharedOutput {
  std::shared_mutex mutex;
  ID3D11Device* device11 = nullptr;
  UINT width = 0u;
  UINT height = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
  std::shared_ptr<rendering::SharedTexture> shared;
};
inline SharedOutput output;

struct Runtime {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  compute::Pipeline downsample;
  compute::Pipeline kernel;
  compute::Pipeline fft_h;
  compute::Pipeline fft_v;
  compute::Pipeline near_upsample;
  Microsoft::WRL::ComPtr<ID3D12Resource> downsampled;
  Microsoft::WRL::ComPtr<ID3D12Resource> kernel_spatial;
  Microsoft::WRL::ComPtr<ID3D12Resource> kernel_spectrum;
  Microsoft::WRL::ComPtr<ID3D12Resource> fft_result;
  Microsoft::WRL::ComPtr<ID3D12Resource> near_scratch;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> temporal_history;
  uint32_t history_slot = 0u;
  bool history_valid = false;
  bool pending_history_commit = false;
  float last_exposure_scale = 1.f;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> spec_a;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> spec_b;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> output_source;
  rendering::d3d12_bridge::SharedImage output_import;
  UINT near_width = 0u;
  UINT near_height = 0u;
  float kernel_aspect_scale = -1.f;
  uint32_t kernel_revision = std::numeric_limits<uint32_t>::max();
  uint32_t shader_revision = 0u;
  bool ready = false;
};
inline Runtime runtime;

inline void EnsureOutput(ID3D11Device* device11, UINT width, UINT height,
                         Microsoft::WRL::ComPtr<ID3D11Texture2D>* out_texture,
                         std::shared_ptr<rendering::SharedTexture>* out_shared) {
  {
    const std::shared_lock lock(output.mutex);
    if (output.device11 == device11 && output.width == width && output.height == height && output.texture != nullptr) {
      *out_texture = output.texture;
      *out_shared = output.shared;
      return;
    }
  }
  const std::unique_lock lock(output.mutex);
  if (output.device11 != device11 || output.width != width || output.height != height || output.texture == nullptr) {
    const D3D11_TEXTURE2D_DESC desc = {
        .Width = width,
        .Height = height,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
    };
    const std::vector<uint64_t> zeros(static_cast<size_t>(width) * height, 0u);
    const D3D11_SUBRESOURCE_DATA init = {.pSysMem = zeros.data(), .SysMemPitch = width * 8u};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    rendering::d3d12_bridge::Check(device11->CreateTexture2D(&desc, &init, &texture), "Create FFT bloom output");
    rendering::d3d12_bridge::Check(device11->CreateShaderResourceView(texture.Get(), nullptr, &srv), "Create FFT bloom SRV");
    rendering::d3d12_bridge::Check(device11->CreateUnorderedAccessView(texture.Get(), nullptr, &uav), "Create FFT bloom UAV");
    auto shared = rendering::ExportTexture(texture.Get());
    if (shared == nullptr) throw std::runtime_error("Cannot export FFT bloom output");
    output.texture = std::move(texture);
    output.srv = std::move(srv);
    output.uav = std::move(uav);
    output.shared = std::move(shared);
    output.device11 = device11;
    output.width = width;
    output.height = height;
  }
  *out_texture = output.texture;
  *out_shared = output.shared;
}

inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetBloomView(
    ID3D11Device* device11, UINT output_width = 0u, UINT output_height = 0u) {
  if (device11 == nullptr) return nullptr;
  const bool has_size = (output_width >= 32u && output_height >= 32u);
  const UINT target_w = has_size ? std::max(1u, output_width / 2u) : 0u;
  const UINT target_h = has_size ? std::max(1u, output_height / 2u) : 0u;
  {
    const std::shared_lock lock(output.mutex);
    if (output.device11 == device11 && output.srv != nullptr
        && (!has_size || (output.width == target_w && output.height == target_h))) {
      return output.srv;
    }
  }
  if (!has_size) return nullptr;
  try {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    std::shared_ptr<rendering::SharedTexture> shared;
    EnsureOutput(device11, target_w, target_h, &texture, &shared);
  } catch (...) {
    return nullptr;  // Never unwind creation failures across ReShade's draw callback.
  }
  const std::shared_lock lock(output.mutex);
  if (output.device11 == device11) return output.srv;
  return nullptr;
}

inline void ClearOutput(ID3D11DeviceContext* context) {
  if (context == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
  {
    const std::shared_lock lock(output.mutex);
    uav = output.uav;
  }
  if (uav != nullptr) {
    constexpr std::array<float, 4> black = {};
    context->ClearUnorderedAccessViewFloat(uav.Get(), black.data());
  }
}

inline bool NeedsResize(UINT output_width, UINT output_height) {
  const UINT mip0_width = std::max(1u, output_width / 2u);
  const UINT mip0_height = std::max(1u, output_height / 2u);
  return runtime.near_scratch != nullptr && (runtime.near_width != mip0_width || runtime.near_height != mip0_height);
}

inline bool NeedsShaderReload() {
  return runtime.ready && runtime.shader_revision != rendering::live_shaders::Revision();
}

inline void InvalidatePipelines() {
  runtime.downsample = {};
  runtime.kernel = {};
  runtime.fft_h = {};
  runtime.fft_v = {};
  runtime.near_upsample = {};
  runtime.kernel_revision = std::numeric_limits<uint32_t>::max();
  runtime.ready = false;
}

inline void InvalidateSize() {
  runtime.near_scratch.Reset();
  runtime.temporal_history = {};
  runtime.history_slot = 0u;
  runtime.history_valid = false;
  runtime.pending_history_commit = false;
  runtime.last_exposure_scale = 1.f;
  runtime.output_source.Reset();
  runtime.output_import = {};
  runtime.near_width = 0u;
  runtime.near_height = 0u;
}

inline void Finish(bool submitted) {
  if (!runtime.pending_history_commit) return;
  runtime.pending_history_commit = false;
  if (submitted) {
    runtime.history_slot ^= 1u;
    runtime.history_valid = true;
  } else {
    runtime.history_valid = false;
  }
}

inline void Destroy() {
  runtime = {};
  const std::unique_lock lock(output.mutex);
  output.texture.Reset();
  output.srv.Reset();
  output.uav.Reset();
  output.shared.reset();
  output.device11 = nullptr;
  output.width = 0u;
  output.height = 0u;
}

// Records FFT bloom and near-field optical glare fusion on D3D12 while
// linear_output and motion_vectors are in NON_PIXEL_SHADER_RESOURCE and
// scene_pyramid is in COMMON. Leaves inputs in NON_PIXEL_SHADER_RESOURCE and
// all bloom/pyramid resources in COMMON.
inline void Record(ID3D12Device* device12, ID3D11Device* device11, ID3D12GraphicsCommandList* commands,
                   compute::Frame* frame, ID3D12Resource* linear_output, ID3D12Resource* motion_vectors,
                   std::array<float, 2> current_jitter_uv, bool allow_history,
                   UINT output_width, UINT output_height,
                   float post_scene_exposure_scale, rendering::d3d12_timing::Scope* timing) {
  if (!active.load(std::memory_order_acquire) || device12 == nullptr || device11 == nullptr
      || commands == nullptr || frame == nullptr || linear_output == nullptr
      || output_width < 32u || output_height < 32u) {
    return;
  }
  ID3D12Resource* const pyramid_res = scene_pyramid::Resource();
  if (pyramid_res == nullptr) {
    return;
  }

  const UINT mip0_w = std::max(1u, output_width / 2u);
  const UINT mip0_h = std::max(1u, output_height / 2u);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> out_tex;
  std::shared_ptr<rendering::SharedTexture> out_shared;
  EnsureOutput(device11, mip0_w, mip0_h, &out_tex, &out_shared);

  if (runtime.device.Get() != device12) {
    runtime = {};
    runtime.device = device12;
  }
  if (!runtime.ready) {
    runtime.downsample.Create(device12, rendering::live_shaders::Bytes("bloom_downsample", __bloom_downsample), 1u, 1u, 1u);
    runtime.kernel.Create(device12, rendering::live_shaders::Bytes("bloom_kernel", __bloom_kernel), 1u, 1u, 1u);
    runtime.fft_h.Create(device12, rendering::live_shaders::Bytes("bloom_fft_h", __bloom_fft_h), 4u, 4u, 1u);
    runtime.fft_v.Create(device12, rendering::live_shaders::Bytes("bloom_fft_v", __bloom_fft_v), 4u, 4u, 1u);
    runtime.near_upsample.Create(device12, rendering::live_shaders::Bytes("bloom_near_upsample", __bloom_near_upsample), 5u, 2u, 1u);
    if (runtime.downsampled == nullptr) {
      runtime.downsampled = compute::CreateTexture(device12, ACTIVE_WIDTH, ACTIVE_HEIGHT, DXGI_FORMAT_R32G32B32A32_FLOAT, 7u);
      runtime.kernel_spatial = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32B32A32_FLOAT);
      runtime.kernel_spectrum = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32B32A32_FLOAT);
      runtime.fft_result = compute::CreateTexture(device12, ACTIVE_WIDTH, ACTIVE_HEIGHT, DXGI_FORMAT_R16G16B16A16_FLOAT);
      for (size_t i = 0u; i < 3u; ++i) {
        runtime.spec_a[i] = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32_FLOAT);
        runtime.spec_b[i] = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32_FLOAT);
      }
    }
    runtime.shader_revision = rendering::live_shaders::Revision();
    runtime.ready = true;
  }
  if (runtime.near_scratch == nullptr || runtime.temporal_history[0] == nullptr || runtime.near_width != mip0_w || runtime.near_height != mip0_h) {
    const UINT mip1_w = std::max(1u, mip0_w >> 1u);
    const UINT mip1_h = std::max(1u, mip0_h >> 1u);
    runtime.near_scratch = compute::CreateTexture(device12, mip1_w, mip1_h, DXGI_FORMAT_R16G16B16A16_FLOAT, 4u);
    for (auto& history : runtime.temporal_history) {
      history = compute::CreateTexture(device12, mip0_w, mip0_h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    runtime.history_slot = 0u;
    runtime.history_valid = false;
    runtime.near_width = mip0_w;
    runtime.near_height = mip0_h;
  }
  if (runtime.output_source != out_tex) {
    D3D11_TEXTURE2D_DESC desc = {};
    out_tex->GetDesc(&desc);
    runtime.output_import = rendering::d3d12_bridge::SharedImage(
        device11, device12, out_tex.Get(), desc, D3D11_BIND_UNORDERED_ACCESS, out_shared.get());
    if (!runtime.output_import.direct) throw std::runtime_error("FFT bloom output was not directly shared");
    runtime.output_source = out_tex;
  }

  auto* out_d3d12 = runtime.output_import.resource.Get();
  auto* fft_result = runtime.fft_result.Get();
  auto* downsampled = runtime.downsampled.Get();
  auto* kernel_spatial = runtime.kernel_spatial.Get();
  auto* kernel_spectrum = runtime.kernel_spectrum.Get();
  const std::array<ID3D12Resource*, 3> spec_a = {runtime.spec_a[0].Get(), runtime.spec_a[1].Get(), runtime.spec_a[2].Get()};
  const std::array<ID3D12Resource*, 3> spec_b = {runtime.spec_b[0].Get(), runtime.spec_b[1].Get(), runtime.spec_b[2].Get()};

  const auto bind_and_dispatch = [&](const compute::Pipeline& pipeline,
                                     std::span<ID3D12Resource* const> srvs,
                                     std::span<ID3D12Resource* const> uavs,
                                     const void* constants, UINT constant_bytes,
                                     UINT groups_x, UINT groups_y) {
    const UINT first = frame->Allocate(static_cast<UINT>(srvs.size() + uavs.size()));
    UINT slot = first;
    for (auto* res : srvs) {
      device12->CreateShaderResourceView(res, nullptr, frame->Cpu(slot++));
    }
    for (auto* res : uavs) {
      device12->CreateUnorderedAccessView(res, nullptr, nullptr, frame->Cpu(slot++));
    }
    pipeline.Bind(commands, *frame, first);
    commands->SetComputeRootConstantBufferView(1u, frame->Upload(constants, constant_bytes));
    commands->Dispatch(groups_x, groups_y, 1u);
  };

  rendering::probe::BloomTuning tuning;
  if (rendering::probe::shared.data != nullptr) {
    const std::shared_lock lock(rendering::probe::shared.data->mutex);
    tuning = rendering::probe::shared.data->bloom_tuning;
  }
  suppress_native_flares.store(tuning.suppress_native_flares, std::memory_order_relaxed);

  const float aspect_scale = (static_cast<float>(output_width) / static_cast<float>(output_height))
                             / (static_cast<float>(ACTIVE_WIDTH) / static_cast<float>(ACTIVE_HEIGHT));
  const float iris_rotation_rad = tuning.iris_rotation_deg * 0.0174532925f;

  struct alignas(16) FftHConstants {
    uint32_t mode = 0u;
    float scatter_weight = 0.10f;
    float ghost_strength = 1.f;
    float ghost_chroma = 1.f;
    float ghost_bokeh_scale = 1.f;
    float aspect_scale = 1.f;
    int32_t iris_blades = 0;
    float iris_rotation_rad = 0.20943951f;
  };
  const FftHConstants h_mode0 = {
      .mode = 0u,
      .scatter_weight = tuning.scatter_weight,
      .ghost_strength = tuning.ghost_strength,
      .ghost_chroma = tuning.ghost_chroma,
      .ghost_bokeh_scale = tuning.ghost_bokeh_radius,
      .aspect_scale = aspect_scale,
      .iris_blades = tuning.iris_blades,
      .iris_rotation_rad = iris_rotation_rad,
  };
  const FftHConstants h_mode1 = {
      .mode = 1u,
      .scatter_weight = tuning.scatter_weight,
      .ghost_strength = tuning.ghost_strength,
      .ghost_chroma = tuning.ghost_chroma,
      .ghost_bokeh_scale = tuning.ghost_bokeh_radius,
      .aspect_scale = aspect_scale,
      .iris_blades = tuning.iris_blades,
      .iris_rotation_rad = iris_rotation_rad,
  };
  const FftHConstants h_mode2 = {.mode = 2u};

  // Build the frequency-domain wave-optics PSF once per aspect ratio or live tuning change.
  if (std::abs(aspect_scale - runtime.kernel_aspect_scale) > 1.0e-3f || tuning.revision != runtime.kernel_revision) {
    struct alignas(16) KernelConstants {
      float aspect_scale = 1.f;
      uint32_t stage = 0u;
      int32_t iris_blades = 0;
      float iris_radius = 175.f;
      float iris_rotation_rad = 0.20943951f;
      float diffraction_mix = 0.10f;
      float halo_inner_radius = 1.0f;
      float halo_outer_radius = 3.2f;
      float halo_half_power = 1.90f;
      float halo_outer_share = 0.45f;
      float taper_start = 20.0f;
      float inv_veil_sum = 0.0128511f;
      float iris_apodization = 0.65f;
      std::array<float, 3> padding = {};
    };
    const float r_inner = std::max(tuning.halo_inner_radius, 0.1f);
    const float r_outer = std::max(tuning.halo_outer_radius, 0.1f);
    const float half_power = std::max(tuning.halo_power, 0.5f) * 0.5f;
    const float outer_share = std::clamp(tuning.halo_outer_share, 0.f, 1.f);
    const float taper_begin = std::min(tuning.taper_start, 61.f);
    double veil_sum = 0.0;
    for (int dy = -61; dy <= 61; ++dy) {
      for (int dx = -61; dx <= 61; ++dx) {
        const float r = std::hypot(static_cast<float>(dx) * aspect_scale, static_cast<float>(dy));
        if (r >= 62.f) continue;
        const float t = std::clamp((r - taper_begin) / (62.f - taper_begin), 0.f, 1.f);
        const float w_lin = 1.f - ((t * t) * (3.f - (2.f * t)));
        const float rm1 = r / r_inner;
        const float rm2 = r / r_outer;
        const float v = ((1.f - outer_share) * std::pow(1.f + (rm1 * rm1), -half_power))
                        + (outer_share * std::pow(1.f + (rm2 * rm2), -half_power));
        veil_sum += static_cast<double>(v * w_lin * w_lin);
      }
    }
    const KernelConstants base_kernel_cb = {
        .aspect_scale = aspect_scale,
        .stage = 0u,
        .iris_blades = tuning.iris_blades,
        .iris_radius = std::clamp(tuning.iris_radius, 24.f, 220.f),
        .iris_rotation_rad = iris_rotation_rad,
        .diffraction_mix = std::clamp(tuning.diffraction_mix, 0.f, 1.f),
        .halo_inner_radius = r_inner,
        .halo_outer_radius = r_outer,
        .halo_half_power = half_power,
        .halo_outer_share = outer_share,
        .taper_start = taper_begin,
        .inv_veil_sum = (veil_sum > 1.0e-8 ? static_cast<float>(1.0 / veil_sum) : 1.f),
        .iris_apodization = std::clamp(tuning.iris_apodization, 0.f, 2.f),
    };
    const std::array<uint32_t, 4> mode1 = {1u, 0u, 0u, 0u};
    const std::array<uint32_t, 4> mode2 = {2u, 0u, 0u, 0u};
    const std::array<ID3D12Resource*, 1> k_srvs = {kernel_spectrum};
    const std::array<ID3D12Resource*, 1> k_uavs = {kernel_spatial};
    const std::array<ID3D12Resource*, 4> kh_srvs = {kernel_spatial, spec_b[0], spec_b[1], spec_b[2]};
    const std::array<ID3D12Resource*, 4> kh_uavs = {spec_a[0], spec_a[1], spec_a[2], fft_result};
    const std::array<ID3D12Resource*, 4> kv_srvs = {spec_a[0], spec_a[1], spec_a[2], downsampled};
    const std::array<ID3D12Resource*, 4> kv_uavs = {spec_b[0], spec_b[1], spec_b[2], kernel_spectrum};

    // Stage 0: build the cinema iris mask A(x, y).
    KernelConstants stage0_cb = base_kernel_cb;
    stage0_cb.stage = 0u;
    compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, kernel_spatial, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    bind_and_dispatch(runtime.kernel, k_srvs, k_uavs, &stage0_cb, sizeof(stage0_cb), FFT_SIZE / 8u, FFT_SIZE / 8u);

    // Monochromatic Fraunhofer diffraction: fftshifted |FFT2(A)|^2 -> kernel_spectrum.
    compute::Transition(commands, kernel_spatial, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (size_t i = 0u; i < 3u; ++i) {
      compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    bind_and_dispatch(runtime.fft_h, kh_srvs, kh_uavs, &h_mode2, sizeof(h_mode2), 1u, FFT_SIZE);

    compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (size_t i = 0u; i < 3u; ++i) {
      compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    bind_and_dispatch(runtime.fft_v, kv_srvs, kv_uavs, mode2.data(), sizeof(mode2), FFT_SIZE, 1u);

    // Stage 1: spectral Fraunhofer integration + steep inverse-power halo -> kernel_spatial.
    KernelConstants stage1_cb = base_kernel_cb;
    stage1_cb.stage = 1u;
    compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, kernel_spatial, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    bind_and_dispatch(runtime.kernel, k_srvs, k_uavs, &stage1_cb, sizeof(stage1_cb), FFT_SIZE / 8u, FFT_SIZE / 8u);

    // Final PSF 2D FFT -> kernel_spectrum (DC bin holds exact channel sums).
    compute::Transition(commands, kernel_spatial, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (size_t i = 0u; i < 3u; ++i) {
      compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    bind_and_dispatch(runtime.fft_h, kh_srvs, kh_uavs, &h_mode2, sizeof(h_mode2), 1u, FFT_SIZE);

    compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (size_t i = 0u; i < 3u; ++i) {
      compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    bind_and_dispatch(runtime.fft_v, kv_srvs, kv_uavs, mode1.data(), sizeof(mode1), FFT_SIZE, 1u);

    compute::Transition(commands, kernel_spatial, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    for (size_t i = 0u; i < 3u; ++i) {
      compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
      compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    }
    runtime.kernel_aspect_scale = aspect_scale;
    runtime.kernel_revision = tuning.revision;
  }

  // Pass 1: exact area-weighted downsample into mip 0 (reusing scene_pyramid when large enough).
  struct alignas(16) DownsampleConstants {
    std::array<uint32_t, 2> input_size = {};
    float exposure_scale = 1.f;
    uint32_t mode = 0u;
  };
  const UINT pyramid_mip1_w = scene_pyramid::MipWidth(1u);
  const UINT pyramid_mip1_h = scene_pyramid::MipHeight(1u);
  const UINT src_mip = ((pyramid_mip1_w >= ACTIVE_WIDTH && pyramid_mip1_h >= ACTIVE_HEIGHT) ? 1u : 0u);
  const bool use_pyramid = (scene_pyramid::MipWidth(src_mip) >= ACTIVE_WIDTH
                            && scene_pyramid::MipHeight(src_mip) >= ACTIVE_HEIGHT);
  const DownsampleConstants ds_cb = {
      .input_size = (use_pyramid ? std::array<uint32_t, 2>{scene_pyramid::MipWidth(src_mip), scene_pyramid::MipHeight(src_mip)}
                                 : std::array<uint32_t, 2>{output_width, output_height}),
      .exposure_scale = (use_pyramid ? 1.f : post_scene_exposure_scale),
      .mode = 0u,
  };
  if (use_pyramid) {
    compute::Transition(commands, pyramid_res, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, src_mip);
  }
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 0u);
  {
    const UINT first = frame->Allocate(2u);
    if (use_pyramid) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MostDetailedMip = src_mip, .MipLevels = 1u},
      };
      device12->CreateShaderResourceView(pyramid_res, &srv_desc, frame->Cpu(first));
    } else {
      device12->CreateShaderResourceView(linear_output, nullptr, frame->Cpu(first));
    }
    const D3D12_UNORDERED_ACCESS_VIEW_DESC mip0_uav = {
        .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = 0u},
    };
    device12->CreateUnorderedAccessView(downsampled, nullptr, &mip0_uav, frame->Cpu(first + 1u));
    runtime.downsample.Bind(commands, *frame, first);
    commands->SetComputeRootConstantBufferView(1u, frame->Upload(&ds_cb, sizeof(ds_cb)));
    commands->Dispatch(ACTIVE_WIDTH / 8u, ACTIVE_HEIGHT / 8u, 1u);
  }
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, 0u);
  if (use_pyramid) {
    compute::Transition(commands, pyramid_res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON, src_mip);
  }

  // Pass 1b: 4-tap bilinear mip chain (mips 1..6) for defocused HDR ghosts and wide veil.
  for (UINT mip = 1u; mip < 7u; ++mip) {
    const UINT dst_w = std::max(1u, ACTIVE_WIDTH >> mip);
    const UINT dst_h = std::max(1u, ACTIVE_HEIGHT >> mip);
    const DownsampleConstants mip_cb = {.input_size = {dst_w, dst_h}, .exposure_scale = 1.f, .mode = 1u};
    const std::array<D3D12_GPU_VIRTUAL_ADDRESS, 1> cb_addrs = {frame->Upload(&mip_cb, sizeof(mip_cb))};
    const std::array<compute::ImageView, 1> mip_in = {{{.resource = downsampled, .mip = mip - 1u, .mips = 1u}}};
    const std::array<compute::ImageView, 1> mip_out = {{{.resource = downsampled, .mip = mip, .mips = 1u}}};
    compute::DispatchPass(device12, commands, frame, runtime.downsample, cb_addrs, mip_in, mip_out, dst_w, dst_h);
  }

  // Pass 2: forward horizontal FFT over mirror-padded rows [0..343].
  const std::array<uint32_t, 4> mode0 = {0u, 0u, 0u, 0u};
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const std::array<ID3D12Resource*, 4> ih_srvs = {downsampled, spec_b[0], spec_b[1], spec_b[2]};
  const std::array<ID3D12Resource*, 4> ih_uavs = {spec_a[0], spec_a[1], spec_a[2], fft_result};
  bind_and_dispatch(runtime.fft_h, ih_srvs, ih_uavs, &h_mode0, sizeof(h_mode0), 1u, PADDED_HEIGHT);

  // Pass 3: fused vertical forward FFT, DC-normalized PSF multiply, and inverse vertical FFT.
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  const std::array<ID3D12Resource*, 4> iv_srvs = {spec_a[0], spec_a[1], spec_a[2], kernel_spectrum};
  const std::array<ID3D12Resource*, 4> iv_uavs = {spec_b[0], spec_b[1], spec_b[2], downsampled};
  bind_and_dispatch(runtime.fft_v, iv_srvs, iv_uavs, mode0.data(), sizeof(mode0), FFT_SIZE, 1u);

  // Pass 4: inverse horizontal FFT writing active 384x216 output into fft_result.
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  bind_and_dispatch(runtime.fft_h, ih_srvs, ih_uavs, &h_mode1, sizeof(h_mode1), 1u, ACTIVE_HEIGHT);

  if (timing != nullptr) {
    timing->Mark("fft bloom");
  }
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  }

  // Pass 5: energy-conserving near-field optical glare tent upsample fused with
  // the 384x216 FFT convolution output and motion-reprojected temporal EMA into
  // the half-res shared bloom texture and ping-pong history.
  {
    struct alignas(16) NearConstants {
      std::array<uint32_t, 2> dst_size = {};
      std::array<uint32_t, 2> fine_size = {};
      std::array<uint32_t, 2> coarse_size = {};
      uint32_t stage = 0u;
      float blend_weight = 0.5f;
      float scatter_weight = 0.10f;
      std::array<uint32_t, 2> fft_size = {};
      uint32_t history_valid = 0u;
      std::array<float, 2> current_jitter_uv = {};
      float exposure_ratio = 1.f;
      float padding = 0.f;
    };
    static_assert(sizeof(NearConstants) == 64u);

    auto* near_scratch = runtime.near_scratch.Get();
    auto* prev_history = runtime.temporal_history[runtime.history_slot].Get();
    auto* next_history = runtime.temporal_history[runtime.history_slot ^ 1u].Get();
    const float exposure_ratio = ((runtime.history_valid && runtime.last_exposure_scale > 1.0e-20f && post_scene_exposure_scale > 1.0e-20f)
                                      ? std::clamp(post_scene_exposure_scale / runtime.last_exposure_scale, 0.25f, 4.0f)
                                      : 1.f);
    const std::array<UINT, 5> widths = {
        mip0_w,
        scene_pyramid::MipWidth(1u),
        scene_pyramid::MipWidth(2u),
        scene_pyramid::MipWidth(3u),
        std::max(1u, mip0_w >> 4u),
    };
    const std::array<UINT, 5> heights = {
        mip0_h,
        scene_pyramid::MipHeight(1u),
        scene_pyramid::MipHeight(2u),
        scene_pyramid::MipHeight(3u),
        std::max(1u, mip0_h >> 4u),
    };
    constexpr std::array<float, 4> blend_weights = {0.45f, 0.58f, 0.68f, 0.78f};

    // Build 1/32 tail mip (near_scratch mip3) from scene_pyramid mip3 using bloom_downsample mode 1.
    {
      const DownsampleConstants tail_cb = {.input_size = {widths[4], heights[4]}, .exposure_scale = 1.f, .mode = 1u};
      const std::array<D3D12_GPU_VIRTUAL_ADDRESS, 1> cb_addrs = {frame->Upload(&tail_cb, sizeof(tail_cb))};
      const std::array<compute::ImageView, 1> tail_in = {{{.resource = pyramid_res, .mip = 3u, .mips = 1u}}};
      const std::array<compute::ImageView, 1> tail_out = {{{.resource = near_scratch, .mip = 3u, .mips = 1u}}};
      compute::DispatchPass(device12, commands, frame, runtime.downsample, cb_addrs, tail_in, tail_out, widths[4], heights[4]);
    }

    // motion_vectors is already in NON_PIXEL_SHADER_RESOURCE; do not transition it here.
    compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, prev_history, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, next_history, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    for (UINT stage = 0u; stage < 4u; ++stage) {
      const UINT fine_mip = 3u - stage;
      const UINT dst_w = widths[fine_mip];
      const UINT dst_h = heights[fine_mip];
      const bool use_history = (stage == 3u && allow_history && runtime.history_valid && motion_vectors != nullptr);
      const NearConstants cb = {
          .dst_size = {dst_w, dst_h},
          .fine_size = {dst_w, dst_h},
          .coarse_size = {widths[fine_mip + 1u], heights[fine_mip + 1u]},
          .stage = stage,
          .blend_weight = blend_weights[stage],
          .scatter_weight = tuning.scatter_weight,
          .fft_size = {ACTIVE_WIDTH, ACTIVE_HEIGHT},
          .history_valid = (use_history ? 1u : 0u),
          .current_jitter_uv = current_jitter_uv,
          .exposure_ratio = exposure_ratio,
      };
      compute::Transition(commands, pyramid_res, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fine_mip);
      compute::Transition(commands, near_scratch, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, fine_mip);
      if (stage < 3u) {
        compute::Transition(commands, near_scratch, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 2u - stage);
      }

      const UINT first = frame->Allocate(7u);
      const D3D12_SHADER_RESOURCE_VIEW_DESC fine_mip_srv = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MostDetailedMip = fine_mip, .MipLevels = 1u},
      };
      const D3D12_SHADER_RESOURCE_VIEW_DESC motion_null_srv = {
          .Format = DXGI_FORMAT_R16G16_FLOAT,
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
          .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MipLevels = 1u},
      };
      device12->CreateShaderResourceView(pyramid_res, &fine_mip_srv, frame->Cpu(first));
      device12->CreateShaderResourceView(near_scratch, &fine_mip_srv, frame->Cpu(first + 1u));
      device12->CreateShaderResourceView(fft_result, nullptr, frame->Cpu(first + 2u));
      device12->CreateShaderResourceView(motion_vectors, (motion_vectors != nullptr ? nullptr : &motion_null_srv), frame->Cpu(first + 3u));
      device12->CreateShaderResourceView(prev_history, nullptr, frame->Cpu(first + 4u));
      if (stage < 3u) {
        const D3D12_UNORDERED_ACCESS_VIEW_DESC scratch_uav = {
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
            .Texture2D = {.MipSlice = 2u - stage},
        };
        device12->CreateUnorderedAccessView(near_scratch, nullptr, &scratch_uav, frame->Cpu(first + 5u));
      } else {
        device12->CreateUnorderedAccessView(out_d3d12, nullptr, nullptr, frame->Cpu(first + 5u));
      }
      device12->CreateUnorderedAccessView(next_history, nullptr, nullptr, frame->Cpu(first + 6u));
      runtime.near_upsample.Bind(commands, *frame, first);
      commands->SetComputeRootConstantBufferView(1u, frame->Upload(&cb, sizeof(cb)));
      commands->Dispatch((dst_w + 7u) / 8u, (dst_h + 7u) / 8u, 1u);

      compute::Transition(commands, pyramid_res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON, fine_mip);
      compute::Transition(commands, near_scratch, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON, fine_mip);
      if (stage < 3u) {
        compute::Transition(commands, near_scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, 2u - stage);
      }
    }

    compute::Transition(commands, fft_result, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, prev_history, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, next_history, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);

    runtime.last_exposure_scale = post_scene_exposure_scale;
    runtime.pending_history_commit = true;
    if (timing != nullptr) {
      timing->Mark("near glare fuse");
    }
  }
  rendering::d3d12_capture::Capture(device12, commands, "recon_fft_bloom", out_d3d12, D3D12_RESOURCE_STATE_COMMON);
}

}  // namespace mgsv::postprocess::bloom::fft

#endif  // RENODX_GAMES_MGSV_POSTPROCESS_BLOOM_FFT_HPP_
