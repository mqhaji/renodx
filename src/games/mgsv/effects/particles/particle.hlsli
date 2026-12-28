// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_PARTICLE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_PARTICLE_HLSLI_

// What the game's lit and self-lit particles share: their textures, the fog over
// them and how they meet the scene.

#include "../../atmosphere/fog/fog_read.hlsli"
#include "../../rendering/game_shader_common.hlsli"

Texture2D<float4> inTexture : register(t0);
SamplerState inTextureSampler : register(s0);
Texture2D<float4> g_tex_fog : register(t12);
Texture2D<float4> inDepthTexture : register(t13);  // x, y: the scene's depth for each of the two targets.

struct ParticleOutput {
  float4 color : SV_Target0;
  float4 color_sub : SV_Target1;
};

// The signs of a particle's base color choose how it is drawn.
bool IsParticleAdditive() {
  return g_psObject.m_localParam[3].y < 0.0;
}

// particle: linear light and alpha. pixel: SV_Position less 0.5. additive: it adds
// to what is behind it. fogged: seen through the fog volume. can_be_opaque: the
// particle can be cut out by its alpha. soft: it fades out where it meets the scene.
ParticleOutput DrawParticle(float4 particle, float2 pixel, float view_z, bool additive, bool fogged, bool can_be_opaque, bool soft) {
  const bool opaque = g_psObject.m_localParam[3].z < 0.0;

  if (fogged) {
    const float2 clip_position = ScreenToClipCoordinate(pixel);
    const float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, view_z, g_psScene.m_fogParam[1].xy, true);
    particle = ApplyVolumetricFog(particle, fog, additive);
  }

  if (can_be_opaque && opaque) clip(particle.a - (0.5 - 1.0 / 255.0));
  particle.rgb = GammaCorrection(particle.rgb);

  // m_localParam[2].x: how fast it fades out at the scene. zw: one over the targets' size.
  const float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psObject.m_localParam[2].zw;
  const float2 scene_depth = inDepthTexture.Sample(g_samplerPoint_Clamp, uv).xy;
  const float2 scene_view_z = g_psScene.m_projectionParam.z / (scene_depth - g_psScene.m_projectionParam.w);
  float2 fade = float2(1.0, view_z <= scene_view_z.y ? 1.0 : 0.0);  // The depth test covers the first target.
  if (soft) fade = saturate((scene_view_z - view_z) * g_psObject.m_localParam[2].x);
  // The game's additive blending does not read alpha. Mod edit: flames that add draw
  // with the blending that covers (engine/fire_materials.hpp), which adds at alpha 0.
  const float2 cover = additive ? 0.0 : particle.a * fade;
  ParticleOutput output;
  output.color = float4(particle.rgb * (particle.a * fade.x), cover.x);
  output.color_sub = float4(particle.rgb * (particle.a * fade.y), cover.y);
  return output;
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_PARTICLE_HLSLI_
