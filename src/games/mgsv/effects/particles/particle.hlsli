// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_PARTICLE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_PARTICLE_HLSLI_

// What the game's lit and self-lit particles share: their textures, the fog over
// them and how they meet the scene.

#include "../../atmosphere/fog/fog_read.hlsli"
#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"

Texture2D<float4> inTexture : register(t0);
SamplerState inTextureSampler : register(s0);
Texture2D<float4> g_tex_fog : register(t12);
Texture2D<float4> inDepthTexture : register(t13);  // x, y: the scene's depth for each of the two targets.
// Mod edit: the scene before the view's first self-lit particle, for flames. Black where
// the host made no copy (effects/fire.hpp).
Texture2D<float4> scene_behind : register(t28);

struct ParticleOutput {
  float4 color : SV_Target0;
  float4 color_sub : SV_Target1;
};

// CalculatePointLightDist, CalculatePointLightDist2: a lamp's light by distance alone,
// which stops rising nearer than nearest, in meters.
float3 GetPointLight(int index, float3 world_position, float nearest) {
  const float4 lamp = g_psLight.m_lightParams[2 + 2 * index];  // xyz: position. w: attenuation.
  const float3 color = g_psLight.m_lightParams[3 + 2 * index].xyz * g_psScene.m_exposure.z;
  const float dist = max(length(lamp.xyz - world_position), nearest);
  const float d2 = dist * dist;
  return color * max(1.0 / d2 - lamp.w * d2, 0.0);
}

// The signs of a particle's base color choose how it is drawn.
bool IsParticleAdditive() {
  return g_psObject.m_localParam[3].y < 0.0;
}

// Mod edit: which particles blend in linear light, and how.
static const uint LINEAR_LIGHT_NONE = 0;
static const uint LINEAR_LIGHT_COVER = 1;  // The game draws it over what is behind it.
static const uint LINEAR_LIGHT_FLAME = 2;  // The game adds it, but it hides some of what is behind it.
static const uint LINEAR_LIGHT_ADD = 3;    // It hides nothing.

// The blend unit mixes the scene's sRGB-encoded values as they are. The color and alpha this
// returns make it give the linear-light mix over the copied scene.
float4 BlendInLinearLight(float3 light, float opacity, float3 behind, uint linear_light) {
  const float passed = linear_light == LINEAR_LIGHT_ADD ? 1.0 : 1.0 - opacity;
  const float3 blended = renodx::color::srgb::EncodeSafe(renodx::color::srgb::DecodeSafe(behind) * passed + light * opacity);
  // Other sprites are not in the copy. What covers hides as much of them as in the game.
  float alpha = 1.0 - renodx::color::srgb::Encode(passed);
  if (linear_light == LINEAR_LIGHT_FLAME) {
    // Flames in front of flames would add up to too much light on encoded values, so they
    // hide as much of each other as of the scene's red, their strongest channel.
    const float range = renodx::color::srgb::EncodeSafe(light.r) - behind.r;
    if (abs(range) > 1e-4) alpha = saturate((blended.r - behind.r) / range);
  }
  return float4(blended - behind * (1.0 - alpha), alpha);
}

// particle: linear light and alpha. pixel: SV_Position less 0.5. additive: it adds
// to what is behind it. fogged: seen through the fog volume. can_be_opaque: the
// particle can be cut out by its alpha. soft: it fades out where it meets the scene.
// linear_light: one of the constants above.
ParticleOutput DrawParticle(float4 particle, float2 pixel, float view_z, bool additive, bool fogged, bool can_be_opaque, bool soft, uint linear_light) {
  const bool opaque = g_psObject.m_localParam[3].z < 0.0;

  if (fogged) {
    const float2 clip_position = ScreenToClipCoordinate(pixel);
    const float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, view_z, g_psScene.m_fogParam[1].xy, true);
    particle = ApplyVolumetricFog(particle, fog, additive);
  }

  if (can_be_opaque && opaque) clip(particle.a - (0.5 - 1.0 / 255.0));
  const float3 light = particle.rgb;
  particle.rgb = GammaCorrection(particle.rgb);

  // m_localParam[2].x: how fast it fades out at the scene. zw: one over the targets' size.
  const float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psObject.m_localParam[2].zw;
  const float2 scene_depth = inDepthTexture.Sample(g_samplerPoint_Clamp, uv).xy;
  const float2 scene_view_z = g_psScene.m_projectionParam.z / (scene_depth - g_psScene.m_projectionParam.w);
  float2 fade = float2(1.0, view_z <= scene_view_z.y ? 1.0 : 0.0);  // The depth test covers the first target.
  if (soft) fade = saturate((scene_view_z - view_z) * g_psObject.m_localParam[2].x);
  ParticleOutput output;
  if (linear_light != LINEAR_LIGHT_NONE) {
    // The alpha and the fade are shares of encoded values.
    const float2 opacity = renodx::color::srgb::Decode(particle.a * fade);
    output.color = BlendInLinearLight(light, opacity.x, scene_behind.Load(int3(pixel, 0)).rgb, linear_light);
    output.color_sub = BlendInLinearLight(light, opacity.y, 0.0, linear_light);
    return output;
  }
  // The game's additive blending does not read alpha. Mod edit: flames that add draw
  // with the blending that covers (engine/fire_materials.hpp), which adds at alpha 0.
  const float2 cover = additive ? 0.0 : particle.a * fade;
  output.color = float4(particle.rgb * (particle.a * fade.x), cover.x);
  output.color_sub = float4(particle.rgb * (particle.a * fade.y), cover.y);
  return output;
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_PARTICLE_HLSLI_
