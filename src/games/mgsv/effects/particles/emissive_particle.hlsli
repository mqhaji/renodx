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
// instead (effects/fire.hlsli). engine/fire_materials.hpp tells which particles they are,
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

// The size in meters that the whole texture has on the sprite: the square root of its area.
float ComputeTextureSize(float2 uv, float view_z) {
  const float2 pixel_size = g_psScene.m_projectionParam.xy * (2.0 * view_z) * g_psObject.m_localParam[2].zw;
  return sqrt(abs(pixel_size.x * pixel_size.y / determinant(float2x2(ddx(uv), ddy(uv)))));
}

ParticleOutput main(ParticleInput input) {
  // NComputePrimitiveColor
  float4 particle = inTexture.Sample(inTextureSampler, input.base_uv);
#ifdef TEXTURE_BLEND
  particle = lerp(particle, inTexture.Sample(inTextureSampler, input.next_uv.xy), input.next_uv.z);
#endif
  particle.rgb = GammaDecode(particle.rgb);
  const float3 texture_color = particle.rgb;
  particle *= input.color;
  particle.rgb *= input.params.x * input.params.y;

  bool additive = IsParticleAdditive();
  // Mod edit. x: one over the luminance of the texture's brightest texels. y: the flame's
  // depth over the texture's size where the game adds the flame to what is behind it, or 0.
  // z: how many times as red as blue a fire's tint is at least. w: the mark, below zero
  // where the game states the light in cd/m2.
#ifdef VIEW_ANGLE_ALPHA
  // One effect uses this shader, a flame around the Man on Fire (fire/fx_firuv01_mk_alp).
  const float4 flame = float4(1.0 / 0.590, additive ? 0.389 : 0.0, 0.2, FLAME_MATERIAL_MARK);
#else
  const float4 flame = g_psMaterial.m_materials[2];
#endif
  const float texture_size = ComputeTextureSize(input.base_uv, input.params.z);
  bool linear_light = false;
  if (abs(flame.w) == FLAME_MATERIAL_MARK) {
    additive = flame.y > 0.0;
    if (CUSTOM_ENHANCED_FIRE && input.color.r >= input.color.b * flame.z) {
      if (additive) {
        // The game states no opacity; the flame's depth and soot give one. Only the tint's
        // strongest channel counts, since a red tint is not less soot.
        const float soot = saturate(renodx::color::y::from::BT709(texture_color) * flame.x)
                           * renodx::math::Max(input.color.rgb) * particle.a;
        particle.rgb = FLAME_LIGHT;
        particle.a = renodx::color::srgb::Encode(1.0 - exp(-SOOT_ABSORPTION * flame.y * texture_size * soot));
      } else {
        particle.rgb = ComputeFlameLight(saturate(renodx::color::y::from::BT709(texture_color * input.color.rgb) * flame.x));
      }
      particle.rgb *= GetFireExposure();
      linear_light = true;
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
  return DrawParticle(particle, input.position.xy - 0.5, input.params.z, additive, fogged, can_be_opaque, soft, linear_light);
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_HLSLI_
