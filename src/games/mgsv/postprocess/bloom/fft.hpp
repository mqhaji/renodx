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
#include <stdexcept>
#include <utility>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/bloom_downsample.h>
#include <embed/bloom_fft_h.h>
#include <embed/bloom_fft_v.h>
#include <embed/bloom_kernel.h>

#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_capture.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/d3d12_timing.hpp"
#include "../../rendering/probe_api.hpp"
#include "../../rendering/shared_texture.hpp"

// 2D FFT optical convolution bloom run on D3D12 inside Block 2's existing
// reconstruction submission (zero extra API round trips) using SM 6.8 (DXC)
// compute shaders. Uses a 512x512 FP32 radix-2 FFT with wave-shuffle sub-FFTs
// and 64-texel mirror padding around a 384x216 active image, a GPU-computed
// apodized circular Fraunhofer + steep 1/r^3 halo DC-normalized PSF
// (R_MAX = 62; polygonal blades live-tunable), a 5-mip energy-conserving tent
// chain, and 37-tap multi-element HDR optical ghosts.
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
  Microsoft::WRL::ComPtr<ID3D12Resource> downsampled;
  Microsoft::WRL::ComPtr<ID3D12Resource> kernel_spatial;
  Microsoft::WRL::ComPtr<ID3D12Resource> kernel_spectrum;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> spec_a;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> spec_b;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> output_source;
  rendering::d3d12_bridge::SharedImage output_import;
  float kernel_aspect_scale = -1.f;
  uint32_t kernel_revision = std::numeric_limits<uint32_t>::max();
  bool ready = false;
};
inline Runtime runtime;

inline void EnsureOutput(ID3D11Device* device11, Microsoft::WRL::ComPtr<ID3D11Texture2D>* out_texture,
                         std::shared_ptr<rendering::SharedTexture>* out_shared) {
  {
    const std::shared_lock lock(output.mutex);
    if (output.device11 == device11 && output.texture != nullptr) {
      *out_texture = output.texture;
      *out_shared = output.shared;
      return;
    }
  }
  const std::unique_lock lock(output.mutex);
  if (output.device11 != device11 || output.texture == nullptr) {
    output.texture.Reset();
    output.srv.Reset();
    output.uav.Reset();
    output.shared.reset();
    output.device11 = device11;
    const D3D11_TEXTURE2D_DESC desc = {
        .Width = ACTIVE_WIDTH,
        .Height = ACTIVE_HEIGHT,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
    };
    const std::array<uint16_t, ACTIVE_WIDTH * ACTIVE_HEIGHT * 4u> zeros = {};
    const D3D11_SUBRESOURCE_DATA init = {.pSysMem = zeros.data(), .SysMemPitch = ACTIVE_WIDTH * 8u};
    rendering::d3d12_bridge::Check(device11->CreateTexture2D(&desc, &init, &output.texture), "Create FFT bloom output");
    rendering::d3d12_bridge::Check(device11->CreateShaderResourceView(output.texture.Get(), nullptr, &output.srv), "Create FFT bloom SRV");
    rendering::d3d12_bridge::Check(device11->CreateUnorderedAccessView(output.texture.Get(), nullptr, &output.uav), "Create FFT bloom UAV");
    output.shared = rendering::ExportTexture(output.texture.Get());
    if (output.shared == nullptr) throw std::runtime_error("Cannot export FFT bloom output");
  }
  *out_texture = output.texture;
  *out_shared = output.shared;
}

inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetBloomView(ID3D11Device* device11) {
  if (device11 == nullptr) return nullptr;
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

inline void Destroy() {
  runtime = {};
  const std::unique_lock lock(output.mutex);
  output.texture.Reset();
  output.srv.Reset();
  output.uav.Reset();
  output.shared.reset();
  output.device11 = nullptr;
}

// Records FFT bloom on D3D12 while linear_output is in NON_PIXEL_SHADER_RESOURCE.
// Leaves linear_output in NON_PIXEL_SHADER_RESOURCE and all FFT resources in COMMON.
inline void Record(ID3D12Device* device12, ID3D11Device* device11, ID3D12GraphicsCommandList* commands,
                   compute::Frame* frame, ID3D12Resource* linear_output, UINT output_width, UINT output_height,
                   float post_scene_exposure_scale, rendering::d3d12_timing::Scope* timing) {
  if (!active.load(std::memory_order_acquire) || device12 == nullptr || device11 == nullptr
      || commands == nullptr || frame == nullptr || linear_output == nullptr
      || output_width == 0u || output_height == 0u) return;

  Microsoft::WRL::ComPtr<ID3D11Texture2D> out_tex;
  std::shared_ptr<rendering::SharedTexture> out_shared;
  EnsureOutput(device11, &out_tex, &out_shared);

  if (runtime.device.Get() != device12) {
    runtime = {};
    runtime.device = device12;
  }
  if (!runtime.ready) {
    runtime.downsample.Create(device12, __bloom_downsample, 1u, 1u, 1u);
    runtime.kernel.Create(device12, __bloom_kernel, 1u, 1u, 1u);
    runtime.fft_h.Create(device12, __bloom_fft_h, 4u, 4u, 1u);
    runtime.fft_v.Create(device12, __bloom_fft_v, 4u, 4u, 1u);
    runtime.downsampled = compute::CreateTexture(device12, ACTIVE_WIDTH, ACTIVE_HEIGHT, DXGI_FORMAT_R32G32B32A32_FLOAT, 5u);
    runtime.kernel_spatial = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32B32A32_FLOAT);
    runtime.kernel_spectrum = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32B32A32_FLOAT);
    for (size_t i = 0u; i < 3u; ++i) {
      runtime.spec_a[i] = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32_FLOAT);
      runtime.spec_b[i] = compute::CreateTexture(device12, FFT_SIZE, FFT_SIZE, DXGI_FORMAT_R32G32_FLOAT);
    }
    runtime.ready = true;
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
    float scatter_weight = 0.08f;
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
      float diffraction_mix = 0.55f;
      float halo_inner_radius = 2.4f;
      float halo_outer_radius = 7.2f;
      float halo_half_power = 1.5f;
      float halo_outer_share = 0.30f;
      float taper_start = 27.9f;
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
        const float w_lin = 1.f - t * t * (3.f - 2.f * t);
        const float rm1 = r / r_inner;
        const float rm2 = r / r_outer;
        const float v = (1.f - outer_share) * std::pow(1.f + rm1 * rm1, -half_power)
                        + outer_share * std::pow(1.f + rm2 * rm2, -half_power);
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
    const std::array<ID3D12Resource*, 4> kh_uavs = {spec_a[0], spec_a[1], spec_a[2], out_d3d12};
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
    compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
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
    compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    for (size_t i = 0u; i < 3u; ++i) {
      compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
      compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    }
    runtime.kernel_aspect_scale = aspect_scale;
    runtime.kernel_revision = tuning.revision;
  }

  // Pass 1: exact area-weighted downsample of linear HDR scene into mip 0 (no clamp).
  struct alignas(16) DownsampleConstants {
    std::array<uint32_t, 2> input_size = {};
    float exposure_scale = 1.f;
    uint32_t mode = 0u;
  };
  const DownsampleConstants ds_cb = {.input_size = {output_width, output_height}, .exposure_scale = post_scene_exposure_scale, .mode = 0u};
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 0u);
  {
    const UINT first = frame->Allocate(2u);
    device12->CreateShaderResourceView(linear_output, nullptr, frame->Cpu(first));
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

  // Pass 1b: 4-tap energy-conserving tent mip chain (mips 1..4) for defocused HDR ghosts.
  for (UINT mip = 1u; mip < 5u; ++mip) {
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
  compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const std::array<ID3D12Resource*, 4> ih_srvs = {downsampled, spec_b[0], spec_b[1], spec_b[2]};
  const std::array<ID3D12Resource*, 4> ih_uavs = {spec_a[0], spec_a[1], spec_a[2], out_d3d12};
  bind_and_dispatch(runtime.fft_h, ih_srvs, ih_uavs, &h_mode0, sizeof(h_mode0), 1u, PADDED_HEIGHT);

  // Pass 3: fused vertical forward FFT, DC-normalized PSF multiply, and inverse vertical FFT.
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  const std::array<ID3D12Resource*, 4> iv_srvs = {spec_a[0], spec_a[1], spec_a[2], kernel_spectrum};
  const std::array<ID3D12Resource*, 4> iv_uavs = {spec_b[0], spec_b[1], spec_b[2], downsampled};
  bind_and_dispatch(runtime.fft_v, iv_srvs, iv_uavs, mode0.data(), sizeof(mode0), FFT_SIZE, 1u);

  // Pass 4: inverse horizontal FFT writing active 384x216 output.
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(commands, kernel_spectrum, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  bind_and_dispatch(runtime.fft_h, ih_srvs, ih_uavs, &h_mode1, sizeof(h_mode1), 1u, ACTIVE_HEIGHT);

  if (timing != nullptr) {
    timing->Mark("fft bloom");
  }
  compute::Transition(commands, downsampled, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(commands, out_d3d12, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  for (size_t i = 0u; i < 3u; ++i) {
    compute::Transition(commands, spec_a[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    compute::Transition(commands, spec_b[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  }
  rendering::d3d12_capture::Capture(device12, commands, "recon_fft_bloom", out_d3d12, D3D12_RESOURCE_STATE_COMMON);
}

}  // namespace mgsv::postprocess::bloom::fft

#endif  // RENODX_GAMES_MGSV_POSTPROCESS_BLOOM_FFT_HPP_
