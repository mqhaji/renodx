// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_EFFECTS_FIRE_HPP_
#define RENODX_GAMES_MGSV_EFFECTS_FIRE_HPP_

#include <d3d11.h>

#include <atomic>

#include <include/reshade.hpp>

#include "../engine/views.hpp"
#include "../rendering/scene_copy.hpp"

// Gives flames the scene behind them, so that they blend with it in linear light
// (rendering/linear_light_blend.hlsli). The game draws a view's particles in one
// list, flames and smoke in turn, so one copy of the scene serves them all.
namespace mgsv::effects::fire {

// Present stores here whether Fire is Enhanced.
inline std::atomic<bool> enhanced = false;

// The pixel shader input slot the self-lit particle ports read the copy at. The
// game binds nothing there.
inline constexpr UINT SCENE_COPY_SLOT = 28u;

// Draw callbacks of the self-lit particle shaders. Without the copy the ports
// blend flames as the game does.
inline bool OnParticleDraw(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return true;
  const auto scene = rendering::scene_copy::CopyTargetOnce(cmd_list);
  reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->PSSetShaderResources(SCENE_COPY_SLOT, 1u, scene.GetAddressOf());  // NOLINT(performance-no-int-to-ptr)
  return true;
}

inline void OnParticleDrawn(reshade::api::command_list* cmd_list) {
  ID3D11ShaderResourceView* const none = nullptr;
  reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->PSSetShaderResources(SCENE_COPY_SLOT, 1u, &none);  // NOLINT(performance-no-int-to-ptr)
}

}  // namespace mgsv::effects::fire

#endif  // RENODX_GAMES_MGSV_EFFECTS_FIRE_HPP_
