// SPDX-License-Identifier: MIT

// Port of the game's cloud shader (tpp3dfw_generativeClouds), which replaces
// it in the main view while Sky is Enhanced (atmosphere/clouds).
//
// The clouds are the game's: its march, its far fog, and its light before
// the sky's change. The game blends them over the sky in sRGB-encoded values,
// which thins bright cloud edges and thickens dark ones; here they are blended
// in linear light (cloud_blend.hlsli), and their light follows the sky's
// change from the game's sky to the physical one (SkyChange), so they stay as
// bright against the sky as the game has them. The game's dither is left out,
// as in the sky ports under temporal reconstruction: it is a fixed pattern on
// the screen, and the float target has no steps for it to hide.

#include "../../../rendering/game_shader_common.hlsli"
#include "../../fog/fog_read.hlsli"
#include "../cloud_blend.hlsli"
#include "../cloud_march.hlsli"

Texture2D<float4> inLowEnergyTexture : register(t0);
Texture2D<float4> inPotentialTexture : register(t2);
Texture2D<float4> g_tex_fog : register(t12);

void main(
    float4 opacity : COLOR0,  // In x.
    float4 texcoord : TEXCOORD0,
    float4 world_position : TEXCOORD1,
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  float3 ray = normalize(world_position.xyz - g_psScene.m_eyepos.xyz);
  ray.y = max(0.0, ray.y);
  const float2 marched = CloudMarch(inLowEnergyTexture, inPotentialTexture, g_samplerLinear_Wrap, g_psMaterial.m_materials, world_position.xyz, ray, opacity.x);
  const float cover = opacity.x * (1.0 - marched.y);
  const float2 clip_position = (position.xy - 0.5) / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
  const float4 fog = ReadFurthestFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, g_psScene.m_fogParam[1].y, false);
  const float3 sky_change = SkyChange(cloud_sky_change, g_samplerLinear_Clamp, ray);
  output = CloudBlendOutput(position, CloudColor(g_psMaterial.m_materials, g_psObject.m_localParam[1].xyz, g_psScene.m_exposure.z, ray, marched.x, fog, sky_change), cover);
}
