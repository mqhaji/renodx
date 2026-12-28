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

// A flame's light is the glow of its soot, a black body: its temperature gives both its
// color and its luminance. Soot in pool, jet and wood fires is mostly 1500 to 1800 K
// (osti.gov/servlets/purl/1399500, osti.gov/servlets/purl/1078917), so the brightest
// texels are 1650 K. Darker ones are cooler. By Wien's law a wavelength's light falls as
// a power of another's, so each channel is a power of the authored luminance.
static const float3 FLAME_LIGHT = float3(92500.0, 20400.0, 0.0);  // Linear BT.709 in cd/m2, where soot hides all behind it.
static const float3 FLAME_COOLING = float3(0.946, 1.101, 1.0);
// Soot absorbs 2.3 to 4.4 per meter across the visible in wood fires (Bard and Pagni
// 1981, escholarship.org/uc/item/29s67571), so 0.3 m of flame hides 55% of what is
// behind it. Particles that add in the game are such sheets of 18,800 cd/m2. A torch's
// flame then gives off 6,000 to 10,000 lm, where the lamp the game puts in it gives
// 15,000 and the game's flame 150. The scene is gamma encoded while particles blend, so
// the share is too.
static const float FLAME_SHEET_COVER = pow(0.55, 1.0 / 2.4);
// The game's exposure does not react to flames, so in a dark place a view full of them
// would burn out to white. Photographers expose fires and burning buildings at EV 9 (ANSI
// PH2.7, en.wikipedia.org/wiki/Exposure_value), where white is 1.2 * 2^9 cd/m2 (ISO 12232).
// Flames get no more exposure than that.
static const float FLAME_EXPOSURE_MAX = 1.0 / (1.2 * exp2(9.0));

// color: the authored color over the brightest its texture has.
float3 ComputeFlameLight(float3 color) {
  return FLAME_LIGHT * pow(saturate(renodx::color::y::from::BT709(color)), FLAME_COOLING);
}

ParticleOutput main(ParticleInput input) {
  // NComputePrimitiveColor
  float4 particle = inTexture.Sample(inTextureSampler, input.base_uv);
#ifdef TEXTURE_BLEND
  particle = lerp(particle, inTexture.Sample(inTextureSampler, input.next_uv.xy), input.next_uv.z);
#endif
  particle.rgb = GammaDecode(particle.rgb);
  particle *= input.color;
  particle.rgb *= input.params.x * input.params.y;

  bool additive = IsParticleAdditive();
  // Mod edit. x: one over the luminance of the texture's brightest texels. y: 1 where the
  // game adds the flame to what is behind it. z: 1 where it states the light in cd/m2,
  // -1 where the texture is smoke.
#ifdef VIEW_ANGLE_ALPHA
  // One effect uses this shader, a flame around the Man on Fire (fire/fx_firuv01_mk_alp).
  const float4 flame = float4(1.0 / 0.590, additive ? 1.0 : 0.0, 0.0, FLAME_MATERIAL_MARK);
#else
  const float4 flame = g_psMaterial.m_materials[2];
#endif
  if (flame.w == FLAME_MATERIAL_MARK) {
    additive = flame.y > 0.0;
    // The brightness the vertex shader gave it. xy: a range of exposure values. zw: the brightness at each end.
    const float4 authored = g_psMaterial.m_materials[0];
    const float2 brightness_range = max(authored.zw, 0.0);
    const float exposure_value = -log2(g_psScene.m_exposure.z);
    const float exposure = CUSTOM_ENHANCED_FIRE ? min(g_psScene.m_exposure.z, FLAME_EXPOSURE_MAX) : g_psScene.m_exposure.z;
    float brightness = lerp(brightness_range.x, brightness_range.y, saturate((exposure_value - authored.x) / (authored.y - authored.x)));
    if (flame.z > 0.0) {
      // The vertex shader gave it 1. The base color's x is the cd/m2.
      brightness = abs(g_psObject.m_localParam[3].x) * exposure;
      particle.rgb *= brightness;
    }
    // Flame textures that never reach white are faint glows in smoke and on walls. A flame
    // with a blue tint has no soot. The textures have about 10 times as much red as blue, so
    // a weaker tint only makes them yellower. Smoke is white, and is fire where the game
    // tints it red to orange and makes it brighter than its glowing smoke. The rest keeps
    // the game's color.
    const bool smoke = flame.z < 0.0;
    const bool has_soot = input.color.r >= input.color.b * (smoke ? 3.0 : 0.1);
    const bool burns = brightness > 0.0 && max(brightness_range.x, brightness_range.y) >= (smoke ? 2.0 : 1.0) && has_soot;
    if (CUSTOM_ENHANCED_FIRE && burns) {
      particle.rgb = ComputeFlameLight(particle.rgb * (flame.x / brightness)) * exposure;
      if (additive) particle.a *= FLAME_SHEET_COVER;
#ifndef VIEW_ANGLE_ALPHA
      additive = false;
#endif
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
