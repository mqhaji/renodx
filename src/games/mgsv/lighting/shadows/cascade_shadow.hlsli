// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_SHADOWS_CASCADE_SHADOW_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_SHADOWS_CASCADE_SHADOW_HLSLI_

// The sun's or moon's shadow in what the game draws forward, water, glass and liquids,
// step for step as the game's shaders take it.

#include "../../rendering/game_shader_common.hlsli"

// How far the sun's cascades have faded out with distance.
float PastCascades(float view_z) {
  const float inverse_fade_range = g_psLight.m_lightParams[8].x;
  const float negative_fade_ratio = g_psLight.m_lightParams[8].y;
  return saturate((view_z + negative_fade_ratio) * inverse_fade_range);
}

// NGetShadow: one comparison tap of the sun's cascade atlas, faded out with
// distance.
float CascadeShadow(Texture2D<float4> shadow_atlas, float4 shadow_position, float view_z) {
  // CalcCascadeShadowUV: the first cascade that holds the point.
  const float4x4 cascades = g_psScene.m_shadowProjection2;
  const float shadow_depth = cascades[3][0];
  const float uv_area = pow(1.0f - ((1.0 / g_psScene.m_shadowMapResolutions.x) * 4), 2);
  float4 cascade_uv[4];
  cascade_uv[0] = float4(shadow_position.xyz, 0);
  cascade_uv[1] = float4(shadow_position.xyz * cascades[0].w + cascades[0].xyz, 1);
  cascade_uv[2] = float4(shadow_position.xyz * cascades[1].w + cascades[1].xyz, 2);
  cascade_uv[3] = float4(shadow_position.xyz * cascades[2].w + cascades[2].xyz, 3);
  cascade_uv[0].z = (cascade_uv[0].z + 1.0f) * shadow_depth;
  cascade_uv[1].z = (cascade_uv[1].z + 1.0f) * shadow_depth;
  cascade_uv[2].z = (cascade_uv[2].z + 1.0f) * shadow_depth;
  cascade_uv[3].z = (cascade_uv[3].z + 1.0f) * shadow_depth;
  const float3 inside0 = float3(step(cascade_uv[0].xy * cascade_uv[0].xy, uv_area), step(0, cascade_uv[0].z));
  const float3 inside1 = float3(step(cascade_uv[1].xy * cascade_uv[1].xy, uv_area), step(0, cascade_uv[1].z));
  const float3 inside2 = float3(step(cascade_uv[2].xy * cascade_uv[2].xy, uv_area), step(0, cascade_uv[2].z));
  float4 mask = float4(inside0.x * inside0.y * inside0.z, inside1.x * inside1.y * inside1.z, inside2.x * inside2.y * inside2.z, 1);
  float miss = 1.0 - mask.x;
  mask.y = mask.y * miss;
  miss = miss * (1.0 - mask.y);
  mask.z = mask.z * miss;
  miss = miss * (1.0 - mask.z);
  mask.w = mask.w * miss;
  float4 shadow_uv = cascade_uv[0] * mask.x + cascade_uv[1] * mask.y + cascade_uv[2] * mask.z + cascade_uv[3] * mask.w;
  shadow_uv.z = max(0.000001, shadow_uv.z);

  // The four cascades are the quarters of the atlas.
  const float cascade = shadow_uv.w;
  const float2 half_texel = float2(0.5 / g_psScene.m_shadowMapResolutions.x, 0.5 / g_psScene.m_shadowMapResolutions.x);
  shadow_uv.xy = shadow_uv.xy * 0.5 + 0.5;
  shadow_uv.y = 1.0 - shadow_uv.y;
  shadow_uv.xy = shadow_uv.xy * 0.5;
  shadow_uv.xy = min(shadow_uv.xy, 1.0 - 2.0 * half_texel);
  float2 quarter;
  quarter.y = saturate(cascade - 1);
  quarter.x = cascade / 2.0 - quarter.y;
  quarter.y = quarter.y * 0.5;
  shadow_uv.xy += quarter;
  shadow_uv.xy += half_texel;
  const float lit = 1.0 - shadow_atlas.SampleCmp(g_samplerComparisonLess_Linear_Clmap, shadow_uv.xy, shadow_uv.z);

  const float shadow = lerp(lit * lit, 1.0, PastCascades(view_z));
  return saturate(shadow - g_psLight.m_lightParams[8].w);
}

#endif  // SRC_GAMES_MGSV_LIGHTING_SHADOWS_CASCADE_SHADOW_HLSLI_
