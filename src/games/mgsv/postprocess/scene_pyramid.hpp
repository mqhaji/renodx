// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_POSTPROCESS_SCENE_PYRAMID_HPP_
#define RENODX_GAMES_MGSV_POSTPROCESS_SCENE_PYRAMID_HPP_

#include <algorithm>
#include <array>
#include <cstdint>

#include <d3d12.h>
#include <wrl/client.h>

#include <embed/scene_pyramid.h>

#include "../rendering/d3d12_capture.hpp"
#include "../rendering/d3d12_compute.hpp"
#include "../rendering/d3d12_timing.hpp"
#include "../rendering/live_shaders.hpp"

// Shared Block 2 D3D12 linear HDR scene mip pyramid (1/2, 1/4, 1/8, 1/16) built
// once per frame in a single SM 6.8 compute dispatch from the reconstruction
// output. Reused by near-field optical glare/FFT bloom and upcoming Block 2
// post-processing such as Depth of Field.
namespace mgsv::postprocess::scene_pyramid {

namespace compute = rendering::d3d12_compute;

inline constexpr UINT MIP_COUNT = 4u;

struct Runtime {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  compute::Pipeline build;
  Microsoft::WRL::ComPtr<ID3D12Resource> pyramid;
  UINT output_width = 0u;
  UINT output_height = 0u;
  uint32_t shader_revision = 0u;
  bool ready = false;
};
inline Runtime runtime;

inline UINT MipWidth(UINT mip) {
  return std::max(1u, (runtime.output_width / 2u) >> mip);
}

inline UINT MipHeight(UINT mip) {
  return std::max(1u, (runtime.output_height / 2u) >> mip);
}

inline ID3D12Resource* Resource() {
  return runtime.pyramid.Get();
}

inline bool NeedsResize(UINT output_width, UINT output_height) {
  return runtime.pyramid != nullptr && (runtime.output_width != output_width || runtime.output_height != output_height);
}

inline bool NeedsShaderReload() {
  return runtime.ready && runtime.shader_revision != rendering::live_shaders::Revision();
}

inline void InvalidatePipeline() {
  runtime.build = {};
  runtime.ready = false;
}

inline void InvalidateSize() {
  runtime.pyramid.Reset();
  runtime.output_width = 0u;
  runtime.output_height = 0u;
}

inline void Destroy() {
  runtime = {};
}

// Builds mips 0..3 on D3D12 while linear_output, scene_alpha_input, and
// optional rain_layer are in NON_PIXEL_SHADER_RESOURCE. Leaves inputs in
// NON_PIXEL_SHADER_RESOURCE and all mips of pyramid in COMMON.
inline void Record(ID3D12Device* device12, ID3D12GraphicsCommandList* commands,
                   compute::Frame* frame, ID3D12Resource* linear_output,
                   ID3D12Resource* scene_alpha_input, ID3D12Resource* rain_layer,
                   UINT output_width, UINT output_height,
                   std::array<float, 2> current_jitter_uv,
                   float post_scene_exposure_scale, rendering::d3d12_timing::Scope* timing) {
  if (device12 == nullptr || commands == nullptr || frame == nullptr || linear_output == nullptr
      || scene_alpha_input == nullptr || output_width < 32u || output_height < 32u) {
    return;
  }

  if (runtime.device.Get() != device12) {
    runtime = {};
    runtime.device = device12;
  }
  if (!runtime.ready) {
    runtime.build.Create(device12, rendering::live_shaders::Bytes("scene_pyramid", __scene_pyramid), 3u, MIP_COUNT, 1u);
    runtime.shader_revision = rendering::live_shaders::Revision();
    runtime.ready = true;
  }
  if (runtime.pyramid == nullptr || runtime.output_width != output_width || runtime.output_height != output_height) {
    const UINT mip0_width = std::max(1u, output_width / 2u);
    const UINT mip0_height = std::max(1u, output_height / 2u);
    runtime.pyramid = compute::CreateTexture(device12, mip0_width, mip0_height, DXGI_FORMAT_R16G16B16A16_FLOAT, MIP_COUNT);
    runtime.output_width = output_width;
    runtime.output_height = output_height;
  }

  struct alignas(16) ScenePyramidConstants {
    std::array<uint32_t, 2> mip0_size = {};
    std::array<uint32_t, 2> mip1_size = {};
    std::array<uint32_t, 2> mip2_size = {};
    std::array<uint32_t, 2> mip3_size = {};
    float exposure_scale = 1.f;
    std::array<float, 2> jitter_uv = {};
    float padding = 0.f;
  };
  static_assert(sizeof(ScenePyramidConstants) == 48u);

  const UINT mip0_w = MipWidth(0u);
  const UINT mip0_h = MipHeight(0u);
  const ScenePyramidConstants constants = {
      .mip0_size = {mip0_w, mip0_h},
      .mip1_size = {MipWidth(1u), MipHeight(1u)},
      .mip2_size = {MipWidth(2u), MipHeight(2u)},
      .mip3_size = {MipWidth(3u), MipHeight(3u)},
      .exposure_scale = post_scene_exposure_scale,
      .jitter_uv = current_jitter_uv,
  };

  auto* pyramid = runtime.pyramid.Get();
  compute::Transition(commands, pyramid, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const UINT first = frame->Allocate(3u + MIP_COUNT);
  device12->CreateShaderResourceView(linear_output, nullptr, frame->Cpu(first));
  device12->CreateShaderResourceView(scene_alpha_input, nullptr, frame->Cpu(first + 1u));
  const D3D12_SHADER_RESOURCE_VIEW_DESC rain_null_srv = {
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Texture2D = {.MipLevels = 1u},
  };
  device12->CreateShaderResourceView(rain_layer, (rain_layer != nullptr ? nullptr : &rain_null_srv), frame->Cpu(first + 2u));
  for (UINT mip = 0u; mip < MIP_COUNT; ++mip) {
    const D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = mip},
    };
    device12->CreateUnorderedAccessView(pyramid, nullptr, &uav, frame->Cpu(first + 3u + mip));
  }
  runtime.build.Bind(commands, *frame, first);
  commands->SetComputeRootConstantBufferView(1u, frame->Upload(&constants, sizeof(constants)));
  commands->Dispatch((mip0_w + 15u) / 16u, (mip0_h + 15u) / 16u, 1u);
  if (timing != nullptr) {
    timing->Mark("scene pyramid");
  }
  compute::Transition(commands, pyramid, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  rendering::d3d12_capture::Capture(device12, commands, "recon_scene_pyramid", pyramid, D3D12_RESOURCE_STATE_COMMON);
}

}  // namespace mgsv::postprocess::scene_pyramid

#endif  // RENODX_GAMES_MGSV_POSTPROCESS_SCENE_PYRAMID_HPP_
