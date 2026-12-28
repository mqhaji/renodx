// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIT_PARTICLE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIT_PARTICLE_HLSLI_

// The game's lit particles (Prim_Poly_LitOmniBase.shdr), such as smoke, dust and
// spray. They have no normal: ambient light, the sun or moon and nearby lamps
// light them from every side alike. One source for eight shaders. A shader's file
// defines its variant:
//   POINT_LIGHT_COUNT      the nearby lamps, up to 3
//   TEXTURE_BLEND          the texture is animated, and its next frame fades in
//   AMBIENT_SUN_SHADOW     no sun where ambient light is below a tenth of it
//
// The game does not shadow the sun on them. Mod edit: the fog volume's visibility
// at the particle does, so smoke and dust in shade lose the sun as the fog does.

#include "../../atmosphere/fog/fog_particle.hlsli"
#include "./particle.hlsli"

#ifndef POINT_LIGHT_COUNT
#define POINT_LIGHT_COUNT 0
#endif

struct ParticleInput {
  float4 position : SV_Position;
  float2 base_uv : TEXCOORD0;
  float3 view_position : TEXCOORD1;
  float3 world_position : TEXCOORD2;
  float4 color : TEXCOORD3;
#ifdef AMBIENT_SUN_SHADOW
  float4 shadow_position : TEXCOORD4;  // Not read.
#endif
#ifdef TEXTURE_BLEND
  float3 next_uv : TEXCOORD5;  // z: how far the next frame has faded in.
#endif
};

// CalculatePointLightDist: a lamp's light by distance alone.
float3 GetPointLight(int index, float3 world_position) {
  const float4 lamp = g_psLight.m_lightParams[2 + 2 * index];  // xyz: position. w: attenuation.
  const float3 color = g_psLight.m_lightParams[3 + 2 * index].xyz * g_psScene.m_exposure.z;
  const float dist = max(length(lamp.xyz - world_position), 0.01);
  const float d2 = dist * dist;
  return color * max(1.0 / d2 - lamp.w * d2, 0.0);
}

// NAmbientAndLight_LitOmni
float3 GetParticleLight(ParticleInput input) {
  const float3 ambient = g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz;
  const float3 sun_color = g_psObject.m_localParam[1].xyz;
  const float4 rates = g_psMaterial.m_materials[0];  // x: of the ambient light. y: of the sun. z: of the lamps.
  float sun_visibility = 1.0;
#ifdef AMBIENT_SUN_SHADOW
  if (length(g_psLight.m_lightParams[1].xyz) < length(sun_color) * 0.1) sun_visibility = 0.0;
#endif
  float3 sun = sun_color * g_psScene.m_exposure.z;
  // Mod edit.
  sun *= FogParticleSunVisibility(input.position.xy, input.view_position.z, g_psSystem.m_renderInfo.xy, g_psScene.m_fogParam[1].x, g_samplerLinear_Clamp);
  float3 lamps = 0.0;
  [unroll]
  for (int i = 0; i < POINT_LIGHT_COUNT; ++i) lamps += GetPointLight(i, input.world_position);
  return sun * rates.y * sun_visibility + lamps * rates.z + ambient * g_psScene.m_exposure.z * rates.x;
}

ParticleOutput main(ParticleInput input) {
  // NCalcPrimitiveAlbedo_LitOmni
  float4 particle = inTexture.Sample(inTextureSampler, input.base_uv);
#ifdef TEXTURE_BLEND
  particle = lerp(particle, inTexture.Sample(inTextureSampler, input.next_uv.xy), input.next_uv.z);
#endif
  particle.rgb = GammaDecode(particle.rgb);
  particle.a *= input.color.a;
  particle.rgb *= input.color.rgb;
  particle.rgb *= GetParticleLight(input);
  return DrawParticle(particle, input.position.xy - 0.5, input.view_position.z, IsParticleAdditive(), true, true, true, LINEAR_LIGHT_NONE);
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIT_PARTICLE_HLSLI_
