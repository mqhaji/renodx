// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_EFFECTS_LIQUIDS_HPP_
#define RENODX_GAMES_MGSV_EFFECTS_LIQUIDS_HPP_

#include <array>
#include <cstdint>
#include <span>

#include <d3d11.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../atmosphere/clouds/runtime.hpp"
#include "../atmosphere/sky/environment.hpp"
#include "../engine/views.hpp"
#include "../lighting/indirect_lighting_mode.hpp"
#include "../rendering/d3d11_resources.hpp"

// Gives splashes, spray and raindrops the sky's light (particles/liquid.hlsli). With Global
// Illumination and Sky on Enhanced, the ports in the presented main view reflect it; without
// the inputs bound here they draw as the game does.
namespace mgsv::effects::liquids {

// The game holds each shader twice, for its two ways to read the sun's shadow.
struct LiquidShader {
  std::array<uint32_t, 2> hashes;
  std::span<const uint8_t> code;
};

inline constexpr auto LIQUID_SHADERS = std::to_array<LiquidShader>({
    {.hashes = {0x061E2812u, 0xA5CF9E98u}, .code = __0x061E2812},  // Primitive_Liquid2Final
    {.hashes = {0xF7053A78u, 0xB8A452A8u}, .code = __0xF7053A78},  // Primitive_LiqSprt2Final
    {.hashes = {0xCB0DD04Eu, 0x4C280302u}, .code = __0xCB0DD04E},  // Primitive_TppFxRain_Boost
});

// What the mod adds, from this slot on: the sky environment map, its level texels and the
// clouds' shadow (atmosphere/sky/sky_light.hlsli).
inline constexpr UINT ADDED_INPUT_SLOT = 17u;
inline constexpr UINT ADDED_INPUTS = 3u;
inline thread_local rendering::d3d11_resources::DisplacedInputs<ADDED_INPUT_SLOT, ADDED_INPUTS> displaced_inputs;

inline bool OnLiquidDraw(reshade::api::command_list* cmd_list) {
  if (!lighting::UsesEnhancedIndirectLighting() || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return true;
  const auto sky = atmosphere::sky::GetEnvironmentInputs();
  if (sky.level == nullptr) return true;
  const auto cloud_shadow = atmosphere::clouds::GetShadowMap();
  displaced_inputs.Replace(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), {sky.map.Get(), sky.level.Get(), cloud_shadow.Get()});  // NOLINT(performance-no-int-to-ptr)
  return true;
}

inline void OnLiquidDrawn(reshade::api::command_list* cmd_list) {
  displaced_inputs.Restore(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
}

}  // namespace mgsv::effects::liquids

#endif  // RENODX_GAMES_MGSV_EFFECTS_LIQUIDS_HPP_
