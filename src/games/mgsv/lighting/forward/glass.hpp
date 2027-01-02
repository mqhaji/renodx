// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_LIGHTING_FORWARD_GLASS_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_FORWARD_GLASS_HPP_

#include <array>
#include <cstdint>
#include <span>

#include <d3d11.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../atmosphere/clouds/runtime.hpp"
#include "../../atmosphere/sky/environment.hpp"
#include "../../engine/views.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../rendering/scene_copy.hpp"
#include "../../rendering/texture_maps.hpp"
#include "../indirect_lighting_mode.hpp"

// The game draws glass with one forward shader family (glass.hlsli). With Global
// Illumination and Sky on Enhanced, the ports in the presented main view mirror the sky's
// light; without the inputs bound here they draw as the game does.
namespace mgsv::lighting::forward {

// The glass draws' pixel shader input slots for the game's cubes: a material's or the area's.
inline constexpr UINT MATERIAL_CUBE_SLOT = 2u;
inline constexpr UINT AREA_CUBE_SLOT = 11u;

struct GlassShader {
  uint32_t hash;
  std::span<const uint8_t> code;
  UINT cube_slot;
};

inline constexpr auto GLASS_SHADERS = std::to_array<GlassShader>({
    {.hash = 0xE8162B56u, .code = __0xE8162B56, .cube_slot = MATERIAL_CUBE_SLOT},  // fox3dfw_glass
    {.hash = 0xA8CEE145u, .code = __0xA8CEE145, .cube_slot = MATERIAL_CUBE_SLOT},  // fox3dfw_glass_color
    {.hash = 0xF10C0EF2u, .code = __0xF10C0EF2, .cube_slot = MATERIAL_CUBE_SLOT},  // fox3dfw_glass_prim
    {.hash = 0x9E13D9F8u, .code = __0x9E13D9F8, .cube_slot = MATERIAL_CUBE_SLOT},  // fox3dfw_glass_color_prim
    {.hash = 0x435F181Du, .code = __0x435F181D, .cube_slot = AREA_CUBE_SLOT},      // fox3dfw_glass_commonref
    {.hash = 0x8BEEE980u, .code = __0x8BEEE980, .cube_slot = AREA_CUBE_SLOT},      // fox3dfw_glass_commonref_color
    {.hash = 0xEDDAD3E3u, .code = __0xEDDAD3E3, .cube_slot = AREA_CUBE_SLOT},      // fox3dfw_glass_commonref_prim
    {.hash = 0x9CA74948u, .code = __0x9CA74948, .cube_slot = AREA_CUBE_SLOT},      // fox3dfw_glass_cnmref_col_prim
    {.hash = 0x7790263Du, .code = __0x7790263D, .cube_slot = AREA_CUBE_SLOT},      // tpp3dfw_MetalicBacteriaGlass
    {.hash = 0x8D8CF70Cu, .code = __0x7790263D, .cube_slot = AREA_CUBE_SLOT},      // tpp3dfw_MetalicBacteriaGlass (twin)
    {.hash = 0x223360FAu, .code = __0x223360FA, .cube_slot = AREA_CUBE_SLOT},      // tpp3dfw_MetalicBacteriaGlass_prm
    {.hash = 0x9E0B0D2Du, .code = __0x223360FA, .cube_slot = AREA_CUBE_SLOT},      // tpp3dfw_MetalicBacteriaGlass_prm (twin)
});

// What the mod adds, from this slot on: the sky environment map, its level texels, the
// clouds' shadow, the cube's sky and the scene behind the glass (glass.hlsli).
inline constexpr UINT ADDED_INPUT_SLOT = 17u;
inline constexpr UINT ADDED_INPUTS = 5u;
static thread_local rendering::d3d11_resources::DisplacedInputs<ADDED_INPUT_SLOT, ADDED_INPUTS> displaced_inputs;

inline bool OnGlassDraw(reshade::api::command_list* cmd_list, UINT cube_slot) {
  if (!UsesEnhancedIndirectLighting() || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return true;
  const auto sky = atmosphere::sky::GetEnvironmentInputs();
  if (sky.level == nullptr) return true;
  const auto scene = rendering::scene_copy::CopyTargetOnce(cmd_list);
  if (scene == nullptr) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const auto cloud_shadow = atmosphere::clouds::GetShadowMap();
  const auto cube_sky = rendering::texture_maps::Find(context, cube_slot, rendering::texture_maps::CUBE_SKY);
  displaced_inputs.Replace(context, {sky.map.Get(), sky.level.Get(), cloud_shadow.Get(), cube_sky.Get(), scene.Get()});
  return true;
}

inline void OnGlassDrawn(reshade::api::command_list* cmd_list) {
  displaced_inputs.Restore(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
}

}  // namespace mgsv::lighting::forward

#endif  // RENODX_GAMES_MGSV_LIGHTING_FORWARD_GLASS_HPP_
