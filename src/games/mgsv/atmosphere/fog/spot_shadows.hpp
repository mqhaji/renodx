// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_FOG_SPOT_SHADOWS_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_FOG_SPOT_SHADOWS_HPP_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../engine/views.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "state.hpp"

// The shadowed spot lights' shadow maps, kept for the fog.
namespace mgsv::atmosphere::fog {

// Called for the main view's draws of a shadowed spot light. Copies the light's
// shadow map, which the next shadowed light overwrites, into a tile of the
// fog's atlas, and the light's position and shadow projection into the
// tile's record, both in the draw's command list.
inline void OnShadowedSpotDraw(reshade::api::command_list* cmd_list) {
  const auto owner = engine::views::GetScope().owner;
  if (!volumetric.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  // A light draws twice with this shader: first its stencil with color
  // writes off, then its light. One copy serves.
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  UINT sample_mask = 0u;
  context->OMGetBlendState(&blend, nullptr, &sample_mask);
  if (blend != nullptr) {
    D3D11_BLEND_DESC description = {};
    blend->GetDesc(&description);
    if ((description.RenderTarget[0].RenderTargetWriteMask & 0x7u) == 0u) return;
  }
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadow_map;
  context->PSGetShaderResources(3u, 1u, &shadow_map);
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
  if (shadow_map == nullptr || FAILED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) return;
  // The draw's scene (b2) and light (b3) constants.
  std::array<ID3D11Buffer*, 2> bound = {};
  std::array<UINT, 2> first = {};
  std::array<UINT, 2> counts = {};
  ranged->PSGetConstantBuffers1(2u, static_cast<UINT>(bound.size()), bound.data(), first.data(), counts.data());
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 2> constants;
  constants[0].Attach(bound[0]);
  constants[1].Attach(bound[1]);
  if (constants[0] == nullptr || constants[1] == nullptr) return;
  for (size_t index = 0u; index < constants.size(); ++index) {
    D3D11_BUFFER_DESC description = {};
    constants[index]->GetDesc(&description);
    if ((static_cast<uint64_t>(first[index]) * 16u) + (index == 0u ? 256u : 64u) > description.ByteWidth) return;
  }
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
  Microsoft::WRL::ComPtr<ID3D11Buffer> records;
  Microsoft::WRL::ComPtr<ID3D11Buffer> tile_constants;
  UINT tile = 0u;
  {
    const std::unique_lock lock(state.mutex);
    if (state.controls.local_lights <= 0.f || state.spot_shadow_shader.shader == nullptr || state.spot_shadows.output == nullptr
        || state.spot_shadow_records == nullptr) return;
    if (state.spot_shadow_scene != owner.scene) {
      state.spot_shadow_scene = owner.scene;
      state.spot_shadow_count = 0u;
    }
    if (state.spot_shadow_count == SPOT_SHADOWS) return;
    tile = state.spot_shadow_count++;
    shader = state.spot_shadow_shader.shader;
    output = state.spot_shadows.output;
    records = state.spot_shadow_records;
    tile_constants = state.spot_shadow_tiles[tile];
  }
  // The record: the light's position (b3 vector 3), then its shadow
  // projection (b2 vectors 12 to 15).
  const D3D11_BOX position = {.left = (first[1] * 16u) + 48u, .top = 0u, .front = 0u, .right = (first[1] * 16u) + 64u, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(records.Get(), 0u, tile * SPOT_SHADOW_RECORD_BYTES, 0u, 0u, constants[1].Get(), 0u, &position);
  const D3D11_BOX projection = {.left = (first[0] * 16u) + 192u, .top = 0u, .front = 0u, .right = (first[0] * 16u) + 256u, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(records.Get(), 0u, (tile * SPOT_SHADOW_RECORD_BYTES) + 16u, 0u, 0u, constants[0].Get(), 0u, &projection);
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> om_uavs = {};
  context->OMGetRenderTargetsAndUnorderedAccessViews(
      0u,
      nullptr,
      nullptr,
      0u,
      static_cast<UINT>(om_uavs.size()),
      om_uavs.data());
  bool has_om_uav = false;
  for (auto* uav : om_uavs) {
    if (uav != nullptr) {
      has_om_uav = true;
      uav->Release();
    }
  }
  const std::array<ID3D11UnorderedAccessView*, 1> no_output = {};
  if (has_om_uav) {
    const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
    context->CSSetShader(shader.Get(), nullptr, 0u);
    context->CSSetConstantBuffers(11u, 1u, tile_constants.GetAddressOf());
    context->CSSetShaderResources(0u, 1u, shadow_map.GetAddressOf());
    context->CSSetUnorderedAccessViews(0u, 1u, output.GetAddressOf(), nullptr);
    context->Dispatch(SPOT_SHADOW_TEXELS / 8u, SPOT_SHADOW_TEXELS / 8u, 1u);
    context->CSSetUnorderedAccessViews(0u, 1u, no_output.data(), nullptr);
    rendering::d3d11_compute_state::Restore(cmd_list, saved);
    return;
  }

  ID3D11ComputeShader* raw_cs = nullptr;
  std::array<ID3D11ClassInstance*, 256> raw_classes = {};
  UINT class_count = static_cast<UINT>(raw_classes.size());
  context->CSGetShader(&raw_cs, raw_classes.data(), &class_count);
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> prev_cs;
  prev_cs.Attach(raw_cs);
  std::array<Microsoft::WRL::ComPtr<ID3D11ClassInstance>, 256> prev_classes;
  for (UINT index = 0u; index < class_count; ++index) {
    prev_classes[index].Attach(raw_classes[index]);
  }
  ID3D11Buffer* raw_cb11 = nullptr;
  UINT cb11_first = 0u;
  UINT cb11_count = 0u;
  ranged->CSGetConstantBuffers1(11u, 1u, &raw_cb11, &cb11_first, &cb11_count);
  Microsoft::WRL::ComPtr<ID3D11Buffer> prev_cb11;
  prev_cb11.Attach(raw_cb11);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prev_srv0;
  context->CSGetShaderResources(0u, 1u, &prev_srv0);
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> prev_uav0;
  context->CSGetUnorderedAccessViews(0u, 1u, &prev_uav0);

  context->CSSetShader(shader.Get(), nullptr, 0u);
  context->CSSetConstantBuffers(11u, 1u, tile_constants.GetAddressOf());
  context->CSSetShaderResources(0u, 1u, shadow_map.GetAddressOf());
  context->CSSetUnorderedAccessViews(0u, 1u, output.GetAddressOf(), nullptr);
  context->Dispatch(SPOT_SHADOW_TEXELS / 8u, SPOT_SHADOW_TEXELS / 8u, 1u);
  context->CSSetUnorderedAccessViews(0u, 1u, no_output.data(), nullptr);
  if (prev_uav0 != nullptr) {
    context->CSSetUnorderedAccessViews(0u, 1u, prev_uav0.GetAddressOf(), nullptr);
  }
  context->CSSetShaderResources(0u, 1u, prev_srv0.GetAddressOf());
  if (prev_cb11 != nullptr) {
    ranged->CSSetConstantBuffers1(11u, 1u, prev_cb11.GetAddressOf(), &cb11_first, &cb11_count);
  } else {
    context->CSSetConstantBuffers(11u, 1u, prev_cb11.GetAddressOf());
  }
  context->CSSetShader(prev_cs.Get(), (class_count > 0u ? raw_classes.data() : nullptr), class_count);
}

}  // namespace mgsv::atmosphere::fog

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_FOG_SPOT_SHADOWS_HPP_
