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
// shader divides by it. Mod edit: flames, fireballs and embers give off the light of real
// ones instead (effects/fire.hlsli). engine/particle_materials.hpp tells which particles they are,
// and draws the flames whose light the game states in cd/m2 with these shaders too.

#ifdef VOLUMETRIC_FOG
#include "../../atmosphere/fog/fog_particle.hlsli"
#endif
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
  return sqrt(abs(pixel_size.x * pixel_size.y / max(abs(determinant(float2x2(ddx(uv), ddy(uv)))), 1.0e-12)));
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
  // Mod edit. x: one over the luminance of the texture's brightest texels. y: where the game
  // adds a flame to what is behind it, the flame's depth over the texture's size; where it
  // covers, minus how much it hides at most. z: how many times as red as blue a fire's tint
  // is at least, or as green an ember's. w: whether it is a flame or an ember, below zero for
  // a flame whose light the game states in cd/m2.
#ifdef VIEW_ANGLE_ALPHA
  // One effect uses this shader, a flame around the Man on Fire (fire/fx_firuv01_mk_alp).
  const float4 fire = float4(1.0 / 0.590, additive ? 0.495 : -1.0, 0.2, FLAME_MATERIAL_MARK);
#else
  const float4 fire = g_psMaterial.m_materials[2];
#endif
  const bool ember = fire.w == EMBER_MATERIAL_MARK;
  const bool is_fire = ember || abs(fire.w) == FLAME_MATERIAL_MARK;
  const bool enhanced = CUSTOM_ENHANCED_FIRE && is_fire && input.color.r >= (ember ? input.color.g : input.color.b) * fire.z;
  const float texture_size = ComputeTextureSize(input.base_uv, input.params.z);
  uint linear_light = LINEAR_LIGHT_NONE;
  if (is_fire) {
    additive = fire.y > 0.0;
    if (enhanced) {
      if (ember) {
        // An ember also reflects light, which these shaders do not know, so it only adds its
        // glow. If it hid what is behind it, it would turn dark in daylight.
        additive = true;
        linear_light = LINEAR_LIGHT_ADD;
        particle.rgb = ComputeCharLight(texture_color * (fire.x * renodx::math::Max(input.color.rgb)));
      } else if (additive) {
        // The game states no opacity. The brightest texels hide what the flame's whole depth of
        // soot does. Soot gives off as much light as it hides, so darker ones hide less by as
        // much. Only the tint's strongest channel counts, since a red tint is not less soot.
        const float level = saturate(renodx::color::y::from::BT709(texture_color) * fire.x)
                            * renodx::math::Max(input.color.rgb) * particle.a;
#ifdef VIEW_ANGLE_ALPHA
        linear_light = LINEAR_LIGHT_ADD;
#else
        linear_light = LINEAR_LIGHT_FLAME;
        additive = false;
#endif
        particle.rgb = FLAME_LIGHT;
        particle.a = renodx::color::srgb::Encode(saturate(level) * (1.0 - exp(-SOOT_ABSORPTION * fire.y * texture_size)));
      } else {
        // The game blends encoded values, where an alpha hides more of what is behind than it
        // shows of the flame.
        linear_light = LINEAR_LIGHT_COVER;
        const float shown = renodx::color::srgb::Decode(particle.a);
        const float hidden = 1.0 - renodx::color::srgb::Decode(1.0 - particle.a);
        particle.rgb = ComputeFlameLight(saturate(renodx::color::y::from::BT709(texture_color * input.color.rgb) * fire.x))
                       * (shown / max(hidden, 1e-4));
        particle.a = renodx::color::srgb::Encode(hidden * -fire.y);
      }
      particle.rgb *= GetFireExposure();
    } else if (fire.w < 0.0) {
      // The vertex shader gave it a brightness of 1. The base color's x is the cd/m2.
      particle.rgb *= abs(g_psObject.m_localParam[3].x) * CUSTOM_TRUE_EXPOSURE(g_psScene.m_exposure.z);
    }
  }
  if (CUSTOM_ENHANCED_FIRE && !enhanced && fire.w != SHAFT_MATERIAL_MARK) particle.rgb = LimitBlueToBlackBody(particle.rgb);
#ifdef VOLUMETRIC_FOG
  if (fire.w == SHAFT_MATERIAL_MARK) {
    if (CUSTOM_FOG_NEAR_FIELD_ACTIVE) {
      particle.rgb = 0.0;
      particle.a = 0.0;
    } else {
      particle.rgb *= saturate(CUSTOM_MGSV_SUN_BEAM_SHARE);
      uint vis_w = 0u, vis_h = 0u;
      fog_particle_visibility.GetDimensions(vis_w, vis_h);
      if (vis_w > 0u) {
        particle.rgb *= FogParticleSunVisibility(input.position.xy, input.params.z, g_psSystem.m_renderInfo.xy, g_psScene.m_fogParam[1].x, g_samplerLinear_Clamp);
      }
    }
  }
#endif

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
