// SPDX-License-Identifier: MIT

// The game's sheets of dust in a sandstorm (Primitive_TppFxSmoke.shdr), kept out
// of shelters by the map that keeps the rain out.
//
// Mod edit: they get the whole sun, not the share the closed sky leaves
// (engine/sky_state.hpp). It stands in for the light inside the storm, and they
// take little of the ambient light that the rest went into.

#include "../../atmosphere/rain_cover.hlsli"
#include "./particle.hlsli"

Texture2D<float4> inInterruptTexture : register(t1);

ParticleOutput main(
    float4 position : SV_Position,
    float3 base_uv : TEXCOORD0,  // z: not read.
    float3 view_position : TEXCOORD1,
    float3 world_position : TEXCOORD2,
    float4 color : TEXCOORD3) {
  // NAmbientAndLight_LitOmni
  const float4 rates = g_psMaterial.m_materials[0];  // x: of the ambient light. y: of the sun. z: of the lamps.
  const float3 sun = g_psObject.m_localParam[1].xyz / CUSTOM_MGSV_SUN_BEAM_SHARE * g_psScene.m_exposure.z;
  const float3 lamps = GetPointLight(0, world_position, 1.5) + GetPointLight(1, world_position, 1.5);
  const float3 ambient = (g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz) * g_psScene.m_exposure.z;

  float4 particle = inTexture.Sample(inTextureSampler, base_uv.xy);
  particle.rgb = GammaDecode(particle.rgb);
  particle.a *= color.a;
  particle.rgb *= color.rgb;
  particle.rgb *= sun * rates.y + lamps * rates.z + ambient * rates.x;
  particle.a *= ReadRainOpenness(inInterruptTexture, g_samplerLinear_Clamp, world_position, g_psMaterial.m_materials[2], 0.1, -0.5 * g_psSystem.m_renderBuffer.zw);
  return DrawParticle(particle, position.xy - 0.5, view_position.z, IsParticleAdditive(), true, false, true, LINEAR_LIGHT_NONE);
}
