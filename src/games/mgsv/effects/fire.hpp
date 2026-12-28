// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_EFFECTS_FIRE_HPP_
#define RENODX_GAMES_MGSV_EFFECTS_FIRE_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>

#include <include/reshade.hpp>

#include "../engine/views.hpp"
#include "../rendering/scene_copy.hpp"

// Gives flames the scene behind them, so that they blend with it in linear light
// (BlendInLinearLight in particles/particle.hlsli). The game draws a view's
// particles in one list, flames and smoke in turn, so the scene is copied once,
// at the list's first self-lit particle.
namespace mgsv::effects::fire {

// Present stores here whether Fire is Enhanced.
inline std::atomic<bool> enhanced = false;

// The pixel shader input slot the self-lit particle ports read the copy at. The
// game binds nothing there.
inline constexpr UINT SCENE_COPY_SLOT = 28u;

struct __declspec(uuid("8E2B6D41-07C9-4F53-9A1E-64D3B85F20C7")) ParticleList {
  bool copied = false;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->create_private_data<ParticleList>();
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* list = cmd_list->get_private_data<ParticleList>()) {
    *list = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->destroy_private_data<ParticleList>();
}

// Draw callbacks of the self-lit particle shaders. Without the copy the ports
// blend flames as the game does.
inline bool OnParticleDraw(reshade::api::command_list* cmd_list) {
  auto* list = cmd_list->get_private_data<ParticleList>();
  if (list == nullptr || !enhanced.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (!list->copied) {
    list->copied = true;
    list->scene = rendering::scene_copy::CopyTarget(context);
  }
  context->PSSetShaderResources(SCENE_COPY_SLOT, 1u, list->scene.GetAddressOf());
  return true;
}

inline void OnParticleDrawn(reshade::api::command_list* cmd_list) {
  ID3D11ShaderResourceView* const none = nullptr;
  reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->PSSetShaderResources(SCENE_COPY_SLOT, 1u, &none);  // NOLINT(performance-no-int-to-ptr)
}

}  // namespace mgsv::effects::fire

#endif  // RENODX_GAMES_MGSV_EFFECTS_FIRE_HPP_
