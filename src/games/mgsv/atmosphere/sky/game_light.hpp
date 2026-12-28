// SPDX-License-Identifier: MIT
// Copyright and license notices: ../../lighting/indirect/README.md#credits-and-license.

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_SKY_GAME_LIGHT_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_SKY_GAME_LIGHT_HPP_

#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../rendering/inputs.hpp"

namespace mgsv::atmosphere::sky {

// The sky's light as the game last drew it (every frame), for directional AO
// and for the ambient light to follow the physical sky. Rows 0 to 11 are
// PsWork (b7) of SH_SphereMap_ps's tile 0, the sky: one 4x4 matrix per channel
// of the sky's unexposed irradiance over pi. Rows 12 to 14 are rows 8 to 10 of
// that draw's cPSScene (b2), view space to world space, and row 15 is its
// row 23, m_exposure.
inline constexpr UINT GAME_LIGHT_BYTES = 16u * 16u;
inline constexpr UINT GAME_LIGHT_EXPOSURE = 15u * 16u;

struct GameLight {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  reshade::api::device* device = nullptr;
  uint64_t generation = 0u;
};

inline GameLight game_light;

// Draw callback of SH_SphereMap_ps, which draws each 16x16 tile of the SH
// sphere maps; tile 0 is at the viewport's origin. The copies are recorded in
// the draw's command list, so a replayed list refreshes the record too.
inline void OnSkyTileDrawn(reshade::api::command_list* cmd_list) {
  const auto selected = rendering::inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  context->RSGetViewports(&viewport_count, &viewport);
  if (viewport_count == 0u || viewport.TopLeftX != 0.f || viewport.TopLeftY != 0.f) return;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context1)))) return;
  Microsoft::WRL::ComPtr<ID3D11Buffer> work;
  Microsoft::WRL::ComPtr<ID3D11Buffer> scene;
  UINT work_first = 0u;
  UINT work_count = 0u;
  UINT scene_first = 0u;
  UINT scene_count = 0u;
  context1->PSGetConstantBuffers1(7u, 1u, &work, &work_first, &work_count);
  context1->PSGetConstantBuffers1(2u, 1u, &scene, &scene_first, &scene_count);
  if (work == nullptr || scene == nullptr) return;
  D3D11_BUFFER_DESC work_desc = {};
  D3D11_BUFFER_DESC scene_desc = {};
  work->GetDesc(&work_desc);
  scene->GetDesc(&scene_desc);
  const UINT work_begin = work_first * 16u;
  const UINT scene_begin = (scene_first + 8u) * 16u;
  const UINT exposure_begin = (scene_first + 23u) * 16u;
  if (work_begin + (12u * 16u) > work_desc.ByteWidth || exposure_begin + 16u > scene_desc.ByteWidth) return;
  const std::unique_lock lock(game_light.mutex);
  if (game_light.device != selected.device || game_light.buffer == nullptr) {
    auto* device = reinterpret_cast<ID3D11Device*>(selected.device->get_native());  // NOLINT(performance-no-int-to-ptr)
    const D3D11_BUFFER_DESC record = {.ByteWidth = GAME_LIGHT_BYTES, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    game_light.buffer.Reset();
    if (FAILED(device->CreateBuffer(&record, nullptr, &game_light.buffer))) return;
    game_light.device = selected.device;
  }
  const D3D11_BOX work_box = {.left = work_begin, .top = 0u, .front = 0u, .right = work_begin + (12u * 16u), .bottom = 1u, .back = 1u};
  const D3D11_BOX scene_box = {.left = scene_begin, .top = 0u, .front = 0u, .right = scene_begin + (3u * 16u), .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(game_light.buffer.Get(), 0u, 0u, 0u, 0u, work.Get(), 0u, &work_box);
  context->CopySubresourceRegion(game_light.buffer.Get(), 0u, 12u * 16u, 0u, 0u, scene.Get(), 0u, &scene_box);
  const D3D11_BOX exposure_box = {.left = exposure_begin, .top = 0u, .front = 0u, .right = exposure_begin + 16u, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(game_light.buffer.Get(), 0u, GAME_LIGHT_EXPOSURE, 0u, 0u, scene.Get(), 0u, &exposure_box);
  game_light.generation = selected.generation;
}

inline void ResetGameLight() {
  const std::unique_lock lock(game_light.mutex);
  game_light.buffer.Reset();
  game_light.device = nullptr;
}

}  // namespace mgsv::atmosphere::sky

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_SKY_GAME_LIGHT_HPP_
