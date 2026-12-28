// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_HLSLI_

// The game's particles that give off light (the _DL shaders of Prim_Poly_FastDraw,
// Softblend, TexAnmSoftBlend and Prim_Trail_Softblend, and Primitive_TppFxFire),
// such as flames, embers, sparks and glows. One source for nine shaders. A shader's
// file defines its variant:
//   VOLUMETRIC_FOG         seen through the fog
//   HARD_EDGES             it does not fade out where it meets the scene
//   TEXTURE_BLEND          the texture is animated, and its next frame fades in
//   TRAIL                  a trail behind something that moves
//   VIEW_ANGLE_ALPHA       a surface whose alpha depends on the angle it is seen at
//
// The game gives them a brightness on the screen, whatever the exposure: the vertex
// shader divides by it. Mod edit: flames and fireballs give off the light of real ones
// instead (ComputeFlameLight). engine/fire_materials.hpp tells which particles they are,
// and draws the flames whose light the game states in cd/m2 with these shaders too.

#include "../../shared.h"
#include "../fire.hlsli"
#include "./particle.hlsli"

struct ParticleInput {
  float4 position : SV_Position;
  float2 base_uv : TEXCOORD0;
#if defined(HARD_EDGES)
  float4 color : TEXCOORD1;
  float4 params : TEXCOORD2;  // x, y: brightness and exposure, whose product stays the same. z: view depth. w: not read.
#elif defined(TEXTURE_BLEND)
  float3 next_uv : TEXCOORD1;  // z: how far the next frame has faded in.
  float4 params : TEXCOORD2;
  float4 color : TEXCOORD3;
#elif defined(TRAIL)
  float4 params : TEXCOORD1;
  float3 world_position : TEXCOORD2;  // Not read.
  float4 color : TEXCOORD3;
#else
  float4 params : TEXCOORD1;
  float4 color : TEXCOORD2;
#endif
#ifdef VIEW_ANGLE_ALPHA
  float3 world_normal : TEXCOORD3;
  float3 camera_direction : TEXCOORD4;
#endif
};

// Soot absorbs 2.3 to 4.4 per meter across the visible in wood fires (Bard and Pagni
// 1981, escholarship.org/uc/item/29s67571), so 0.3 m of flame hides 55% of what is
// behind it. Particles that add in the game are such sheets of 18,800 cd/m2. A torch's
// flame then gives off 6,000 to 10,000 lm, where the lamp the game puts in it gives
// 15,000 and the game's flame 150. The scene is gamma encoded while particles blend, so
// the share is too.
static const float FLAME_SHEET_COVER = pow(0.55, 1.0 / 2.4);

ParticleOutput main(ParticleInput input) {
  // NComputePrimitiveColor
  float4 particle = inTexture.Sample(inTextureSampler, input.base_uv);
#ifdef TEXTURE_BLEND
  particle = lerp(particle, inTexture.Sample(inTextureSampler, input.next_uv.xy), input.next_uv.z);
#endif
  particle.rgb = GammaDecode(particle.rgb);
  particle *= input.color;
  const float3 authored_color = particle.rgb;
  particle.rgb *= input.params.x * input.params.y;

  bool additive = IsParticleAdditive();
  // Mod edit. x: one over the luminance of the texture's brightest texels. y: 1 where the
  // game adds the flame to what is behind it. z: how many times as red as blue a fire's
  // tint is at least. w: the mark, below zero where the game states the light in cd/m2.
#ifdef VIEW_ANGLE_ALPHA
  // One effect uses this shader, a flame around the Man on Fire (fire/fx_firuv01_mk_alp).
  const float4 flame = float4(1.0 / 0.590, additive ? 1.0 : 0.0, 0.2, FLAME_MATERIAL_MARK);
#else
  const float4 flame = g_psMaterial.m_materials[2];
#endif
  if (abs(flame.w) == FLAME_MATERIAL_MARK) {
    additive = flame.y > 0.0;
    if (CUSTOM_ENHANCED_FIRE && input.color.r >= input.color.b * flame.z) {
      particle.rgb = ComputeFlameLight(authored_color * flame.x) * GetFireExposure();
      if (additive) particle.a *= FLAME_SHEET_COVER;
#ifndef VIEW_ANGLE_ALPHA
      additive = false;
#endif
    } else if (flame.w < 0.0) {
      // The vertex shader gave it a brightness of 1. The base color's x is the cd/m2.
      particle.rgb *= abs(g_psObject.m_localParam[3].x) * g_psScene.m_exposure.z;
    }
  }

#ifdef VIEW_ANGLE_ALPHA
  // NComputeNormalAlphaBlend. angle_alpha: from the back, the front and the edge, and the exponent.
  const float4 angle_alpha = g_psMaterial.m_materials[1];
  const float facing = dot(input.camera_direction, normalize(input.world_normal));
  const float face_alpha = facing > 0.0 ? angle_alpha.y * facing : angle_alpha.x * abs(facing);
  particle.a = pow(saturate(particle.a * face_alpha + particle.a * (angle_alpha.z * (1.0 - abs(facing)))), angle_alpha.w);
#endif

  bool fogged = false;
#ifdef VOLUMETRIC_FOG
  fogged = true;
#endif
  bool can_be_opaque = true;
#ifdef VIEW_ANGLE_ALPHA
  can_be_opaque = false;
#endif
  bool soft = true;
#ifdef HARD_EDGES
  soft = false;
#endif
  return DrawParticle(particle, input.position.xy - 0.5, input.params.z, additive, fogged, can_be_opaque, soft);
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_HLSLI_
