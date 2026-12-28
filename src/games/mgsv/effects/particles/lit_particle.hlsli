// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIT_PARTICLE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIT_PARTICLE_HLSLI_

// The game's lit particles (Prim_Poly_LitOmniBase.shdr, Prim_Poly_LitOmniBaseEx.shdr)
// and trails (Prim_Trail_Lit1.shdr), such as smoke, dust and spray. They have no
// normal: ambient light, the sun or moon and nearby lamps light them from every side
// alike. A shader's file defines its variant:
//   POINT_LIGHT_COUNT   the nearby lamps, up to 3
//   TEXTURE_BLEND       the texture is animated, and its next frame fades in
//   SHADOW_POSITION     the inputs have a place in the shadow maps before the next frame's
//   TRAIL               a trail, which has no authored rates and no lamps
//
// Mod edit: the fog volume's visibility at the particle shadows the sun, so smoke and
// dust in shade lose it as the fog does. The game shadows some variants with its shadow
// maps, which end with distance and lack the clouds' shadows. One leaves the sun out
// where the ambient light is low, and the others are never in shade.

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
#ifdef SHADOW_POSITION
  float4 shadow_position : TEXCOORD4;  // Not read.
#endif
#ifdef TEXTURE_BLEND
  float3 next_uv : TEXCOORD5;  // z: how far the next frame has faded in.
#endif
};

// NAmbientAndLight_LitOmni, NAmbientAndSunlightTrail
float3 GetParticleLight(ParticleInput input) {
  float3 sun = g_psObject.m_localParam[1].xyz * g_psScene.m_exposure.z;
  // Mod edit.
  sun *= FogParticleSunVisibility(input.position.xy, input.view_position.z, g_psSystem.m_renderInfo.xy, g_psScene.m_fogParam[1].x, g_samplerLinear_Clamp);
#ifdef TRAIL
  return sun * 0.5 + (g_psLight.m_lightParams[0].xyz * 0.5 + g_psLight.m_lightParams[1].xyz) * g_psScene.m_exposure.z;
#else
  const float3 ambient = g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz;
  const float4 rates = g_psMaterial.m_materials[0];  // x: of the ambient light. y: of the sun. z: of the lamps.
  float3 lamps = 0.0;
  [unroll]
  for (int i = 0; i < POINT_LIGHT_COUNT; ++i) lamps += GetPointLight(i, input.world_position, 0.01);
  return sun * rates.y + lamps * rates.z + ambient * g_psScene.m_exposure.z * rates.x;
#endif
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
