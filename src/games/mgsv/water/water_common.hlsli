// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_
#define SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_

// What the game's river and ocean shaders (river.hlsli, ocean.hlsli) have in
// common: their samplers, the scene's fog volume, depth and sun shadow atlas,
// and the nodes of the game's shader library that both families use. The math
// is the game's, step for step. With them, the inputs the mod adds to both on
// Enhanced.

#include "../atmosphere/fog/fog_read.hlsli"
#include "./water_constants.hlsli"

SamplerState g_samplerPoint_Clamp : register(s9);
SamplerState g_samplerLinear_Wrap : register(s10);
SamplerState g_samplerLinear_Clamp : register(s11);
SamplerState g_samplerAnisotropic_Wrap : register(s12);
SamplerComparisonState g_samplerComparisonLess_Linear_Clmap : register(s15);

Texture2D<float4> fog_volume : register(t12);
Texture2D<float4> depth_texture : register(t13);
Texture2D<float4> shadow_atlas : register(t14);
// On Enhanced (water.hpp), unbound without them: the sky environment map and
// its level texels (sky/sky_environment.cs_5_0.hlsl), and the clouds' shadow.
Texture2D<float4> sky_environment : register(t17);
Texture2D<float4> sky_level : register(t18);
Texture2D<float> cloud_shadow_map : register(t19);

// DecodeNormalTexture: a normal map with x in alpha and y in green.
float3 DecodeHnmNormal(float4 color) {
  float3 normal;
  normal.xyz = color.agb * 2.0 - 1.0;
  const float tmp = saturate(1.0 - normal.x * normal.x - normal.y * normal.y) + 0.0001;
  normal.z = tmp * rsqrt(tmp);
  return normal;
}

// NGetShadow: one comparison tap of the sun's cascade atlas, faded out with
// distance.
float CascadeShadow(float4 shadow_position, float view_z) {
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

  const float inverse_fade_range = g_psLight.m_lightParams[8].x;
  const float negative_fade_ratio = g_psLight.m_lightParams[8].y;
  const float fade = (view_z + negative_fade_ratio) * inverse_fade_range;
  const float shadow = lerp(lit * lit, 1.0, saturate(fade));
  return saturate(shadow - g_psLight.m_lightParams[8].w);
}

// GetVolumetricFog2D: the fog volume's in-scattering and transmittance at a
// pixel's view depth, 128 depth slices laid out as 32 x 4 tiles, the two
// nearest slices blended. The game reads each with one bilinear tap; cubic
// reads them as the mod's other ports do.
float4 FogAt(float2 pixel, float view_z, bool cubic) {
  float2 clip_position = pixel / g_psSystem.m_renderInfo.xy;
  clip_position = clip_position * float2(2.0, -2.0) + float2(-1.0, 1.0);

  float slice = saturate(g_psScene.m_fogParam[1].x * log2(view_z));
  slice *= (128.0 - 1.0);
  const float2 tile_size = float2(1.0 / 32.0, 1.0 / 4.0);
  // The game's half-texel inset is for its tiles of 16 x 64 cells.
  const float2 uv = float2(0.5 / 32.0 - 0.5 / (32.0 * 16.0), 0.5 / 4.0 - 0.5 / (4.0 * 64.0)) * clip_position + float2(0.5 / 32.0, 0.5 / 4.0);
  const float2 slices = floor(float2(slice, clamp(slice + 1, 0, 128.0 - 1.0)));
  float4 tiles;
  tiles.xz = frac(slices.xy / 32.0) * 32.0;
  tiles.yw = floor(slices.xy / 32.0);
  const float4 tile_uv = uv.xyxy + tile_size.xyxy * tiles.xyzw;
  const float4 slice_blend = frac(slice);
  float4 near_slice = fog_volume.Sample(g_samplerLinear_Clamp, tile_uv.xy);
  float4 far_slice = fog_volume.Sample(g_samplerLinear_Clamp, tile_uv.zw);
  if (cubic) {
    near_slice = FogVolumeSample(fog_volume, g_samplerLinear_Clamp, tile_uv.xy);
    far_slice = FogVolumeSample(fog_volume, g_samplerLinear_Clamp, tile_uv.zw);
  }
  float4 fog = (1.0 - slice_blend) * near_slice + slice_blend * far_slice;
  fog.xyz *= g_psScene.m_fogParam[1].y;
  return fog;
}

// GammaCorrection: the game's sRGB encode.
float3 EncodeSrgb(float3 linear_color) {
  const float3 below_knee = step(linear_color, 0.0031308);
  return below_knee * (linear_color * 12.92) + (1 - below_knee) * (1.055 * pow(max(linear_color, 0.00001), (1.0 / 2.4)) - 0.055);
}

#endif  // SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_
