// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_PANORAMA_HPP_
#define RENODX_GAMES_MGSV_WATER_PANORAMA_HPP_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../engine/exposure.hpp"
#include "../engine/frame_state.hpp"
#include "../engine/render_targets.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../shared.h"
#include "state.hpp"

// The panorama: what the screen has shown around the camera (panorama.hlsli),
// for the rivers' reflections and the structures' shadow on the sea.
namespace mgsv::water {

// Texels along a side of the panorama (panorama.hlsli): about 290 per radian.
inline constexpr UINT PANORAMA_TEXELS = 1024u;
// The water draws' pixel shader constant buffers that the panorama's update
// reads too (rendering/game_shader_common.hlsli): b0 to b5.
inline constexpr UINT PANORAMA_CONSTANT_BUFFERS = 6u;

// Records the panorama's update (panorama.cs_5_0.hlsl) from the scene depth and
// a scene copy, with a water draw's constants. The caller keeps the list's
// compute state. sky_level: the sky's level texels for a draw of the sea,
// nothing for a river's. fog_volume: optional volumetric fog texture to unfog
// stored radiance. Returns the panorama, or nothing without one.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> UpdatePanorama(
    ID3D11DeviceContext* context, ID3D11ShaderResourceView* scene_depth, ID3D11ShaderResourceView* scene_copy,
    ID3D11ShaderResourceView* sky_level, ID3D11ShaderResourceView* fog_volume) {
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  PanoramaImage panorama;
  PanoramaImage panorama_center;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> panorama_shader;
  const uint64_t cut_generation = engine::frame_state::Get().cut_generation;
  {
    const std::unique_lock lock(state.mutex);
    // Setting Water to Vanilla since the draw's check has released the state.
    if (!enhanced.load(std::memory_order_acquire)) return nullptr;
    if (state.panorama.input == nullptr && !state.panorama_failed) {
      // Zeros: nothing seen yet, and no position.
      const std::vector<uint8_t> zeros(static_cast<size_t>(PANORAMA_TEXELS) * PANORAMA_TEXELS * 16u);
      const D3D11_SUBRESOURCE_DATA nothing_seen = {.pSysMem = zeros.data(), .SysMemPitch = PANORAMA_TEXELS * 16u};
      for (auto* image : {&state.panorama, &state.panorama_center}) {
        const UINT texels = image == &state.panorama ? PANORAMA_TEXELS : 1u;
        // Full floats: half floats hold neither a position in the game's
        // world nor a far distance finely enough to follow a slow camera.
        const D3D11_TEXTURE2D_DESC description = {
            .Width = texels,
            .Height = texels,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        };
        state.panorama_failed = state.panorama_failed
                                || FAILED(device->CreateTexture2D(&description, &nothing_seen, &image->kept))
                                || FAILED(device->CreateShaderResourceView(image->kept.Get(), nullptr, &image->input))
                                || FAILED(device->CreateTexture2D(&description, &nothing_seen, &image->updated))
                                || FAILED(device->CreateUnorderedAccessView(image->updated.Get(), nullptr, &image->output));
      }
      if (state.panorama_failed) {
        state.panorama = {};
        state.panorama_center = {};
        reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the panorama; rivers reflect only what is on screen, and far platforms cast no shadow on the sea.");
      } else {
        state.panorama_cut_generation = cut_generation;
      }
    }
    if (state.panorama_settings == nullptr && !state.panorama_failed) {
      constexpr UINT bytes = static_cast<UINT>((sizeof(ShaderInjectData) + 15u) & ~15u);
      alignas(16) std::array<uint8_t, bytes> initial_bytes = {};
      ShaderInjectData initial_settings = {};
      const auto exposure = engine::exposure::Latest();
      initial_settings.post_scene_exposure_scale = ((exposure.active && exposure.post_scale > 0.f) ? exposure.post_scale : 1.f);
      std::memcpy(initial_bytes.data(), &initial_settings, sizeof(initial_settings));
      const D3D11_BUFFER_DESC settings_desc = {.ByteWidth = bytes, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_SUBRESOURCE_DATA initial_data = {.pSysMem = initial_bytes.data()};
      device->CreateBuffer(&settings_desc, &initial_data, &state.panorama_settings);
    }
    rendering::live_shaders::Update(device.Get(), "panorama", __panorama, &state.panorama_shader);
    if (state.panorama.input != nullptr) {
      panorama = state.panorama;
      panorama_center = state.panorama_center;
      panorama_shader = state.panorama_shader.shader;
    }
  }
  Microsoft::WRL::ComPtr<ID3D11Buffer> panorama_settings;
  {
    const std::shared_lock lock(state.mutex);
    panorama_settings = state.panorama_settings;
  }
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
  if (panorama_shader != nullptr && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
    const std::array<ID3D11UnorderedAccessView*, 2> outputs = {panorama.output.Get(), panorama_center.output.Get()};
    // The draw's constants, each from where its bound range starts.
    std::array<ID3D11Buffer*, PANORAMA_CONSTANT_BUFFERS> constants = {};
    std::array<UINT, PANORAMA_CONSTANT_BUFFERS> first_constants = {};
    std::array<UINT, PANORAMA_CONSTANT_BUFFERS> constant_counts = {};
    ranged->PSGetConstantBuffers1(0u, PANORAMA_CONSTANT_BUFFERS, constants.data(), first_constants.data(), constant_counts.data());
    ranged->CSSetConstantBuffers1(0u, PANORAMA_CONSTANT_BUFFERS, constants.data(), first_constants.data(), constant_counts.data());
    for (auto* buffer : constants) {
      if (buffer != nullptr) {
        buffer->Release();
      }
    }
    if (panorama_settings != nullptr) {
      context->CSSetConstantBuffers(13u, 1u, panorama_settings.GetAddressOf());
    }
    // The engine draws its object motion image while temporal reconstruction is on (engine/motion_vectors.hpp).
    const auto object_motion = reconstruction::state::IsEnabled()
                                   ? engine::render_targets::ReadFrameImages()[static_cast<size_t>(engine::render_targets::FrameTarget::OBJECT_VELOCITY)].shader_view
                                   : Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>();
    const auto linear_clamp = EnsureLinearClampSampler(device.Get());
    if (linear_clamp != nullptr) {
      context->CSSetSamplers(11u, 1u, linear_clamp.GetAddressOf());
    }
    const std::array<ID3D11ShaderResourceView*, 7> sources = {scene_copy, scene_depth, panorama.input.Get(), panorama_center.input.Get(), object_motion.Get(), sky_level, fog_volume};
    context->CSSetShader(panorama_shader.Get(), nullptr, 0u);
    context->CSSetShaderResources(0u, static_cast<UINT>(sources.size()), sources.data());
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
    context->Dispatch(PANORAMA_TEXELS / 8u, PANORAMA_TEXELS / 8u, 1u);
    context->CopyResource(panorama.kept.Get(), panorama.updated.Get());
    context->CopyResource(panorama_center.kept.Get(), panorama_center.updated.Get());
    return panorama.input;
  }
  return nullptr;
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_PANORAMA_HPP_
