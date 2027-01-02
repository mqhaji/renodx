// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_FOG_PARTICLES_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_FOG_PARTICLES_HPP_

#include <atomic>
#include <shared_mutex>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../engine/views.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "state.hpp"

// The lit particles' reading of the fog's sun visibility.
namespace mgsv::atmosphere::fog {

// The pixel shader input slot the lit particle ports read the visibility
// image at (fog_particle.hlsli), and the input that the particle draw in
// progress on this thread displaced there.
inline constexpr UINT PARTICLE_VISIBILITY_SLOT = 22u;
static thread_local rendering::d3d11_resources::DisplacedInputs<PARTICLE_VISIBILITY_SLOT, 1u> displaced_particle_input;

// Draw callbacks of the lit particle shaders. In the main view, once the
// passes have run, the draw gets the visibility image and the port that reads
// it; otherwise the game's shader stays.
inline bool OnParticleDraw(reshade::api::command_list* cmd_list) {
  const auto owner = engine::views::GetScope().owner;
  if (!volumetric.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return true;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> visibility;
  {
    // Only in a view build whose volume the passes fill: another build's
    // image would be an old frame's.
    const std::shared_lock lock(state.mutex);
    if (state.particle_visibility_filled && state.fog_scenes.Has(owner.scene)) {
      visibility = state.particle_visibility_input;
    }
  }
  if (visibility == nullptr) return true;
  displaced_particle_input.Replace(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), {visibility.Get()});  // NOLINT(performance-no-int-to-ptr)
  return true;
}

inline bool IsParticleInputBound(reshade::api::command_list* /*cmd_list*/) {
  return displaced_particle_input.active;
}

inline void OnParticleDrawn(reshade::api::command_list* cmd_list) {
  displaced_particle_input.Restore(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
}

}  // namespace mgsv::atmosphere::fog

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_FOG_PARTICLES_HPP_
