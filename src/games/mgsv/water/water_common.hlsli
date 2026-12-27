// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_
#define SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_

// What the river and ocean shaders (river.hlsli, ocean.hlsli) have in common:
// the game's samplers, inputs and shader library nodes, whose math is the
// game's step for step, and what the mod adds to both on Enhanced.

#include "../atmosphere/fog/fog_read.hlsli"
#include "../shared.h"
#include "./water_constants.hlsli"

SamplerState g_samplerPoint_Clamp : register(s9);
SamplerState g_samplerLinear_Wrap : register(s10);
SamplerState g_samplerLinear_Clamp : register(s11);
SamplerState g_samplerAnisotropic_Wrap : register(s12);
// With DLSS or FSR, the samplers that the game's shader reads at automatic
// levels carry a mip bias (reconstruction/mip_bias.hpp), which Direct3D adds to
// SampleLevel's level too. The levels the mod chooses are read through samplers
// that shader leaves alone: this one, and on rivers the one above. At a chosen
// level their filter is linear.
SamplerState g_samplerAnisotropic_Clamp : register(s13);
SamplerComparisonState g_samplerComparisonLess_Linear_Clmap : register(s15);

Texture2D<float4> fog_volume : register(t12);
Texture2D<float4> depth_texture : register(t13);
Texture2D<float4> shadow_atlas : register(t14);
// Bound on Enhanced only (AddedInput in state.hpp): the sky environment map and
// its level texels (atmosphere/sky/sky_environment.cs_5_0.hlsl), and the
// clouds' shadow.
Texture2D<float4> sky_environment : register(t17);
Texture2D<float4> sky_level : register(t18);
Texture2D<float> cloud_shadow_map : register(t19);

static const float TWO_OVER_PI = 0.63662;
// The sky environment map's texels per radian, about.
static const float SKY_TEXELS_PER_RADIAN = 72.0;
// The least variance of the slopes that blurs a reflection of the sun, or the
// sky's on the sea, so that calm water does not sparkle.
static const float WATER_LEAST_VARIANCE = 0.0004;

// Fresnel's equations for water (1.34, whose square less one is 0.7956): the
// share of the light it reflects, by the cosine of the angle to its normal.
float WaterReflectance(float cosine) {
  const float refracted = sqrt(0.7956 + cosine * cosine);
  const float across = (refracted - cosine) / (refracted + cosine);
  const float along = (cosine * (refracted + cosine) - 1.0) / (cosine * (refracted - cosine) + 1.0);
  return 0.5 * across * across * (1.0 + along * along);
}

// Smith's function for Gaussian slopes of a variance along any direction: the
// waves leave 1 / (1 + it) of the surface that faces along a direction in sight
// from there, and 1 / (1 + the sum) in sight from two. rise: the direction's
// height over its level length.
float WaveMasking(float rise, float variance) {
  return 0.5 * (sqrt(1.0 + TWO_OVER_PI * variance / max(rise * rise, 1e-8)) - 1.0);
}

// The sun's or moon's reflection over what a white level surface under it
// shows: its light off the facets that turn it to the eye, by their share of
// the slopes (Cox and Munk 1954). half_rise: the height of the half vector
// between the light and the eye over the surface's plane. slope_offset: how far
// that facet's slope is from the slope the pixel shows. variance: that of the
// slopes around it, along any direction. in_view: the cosine to the eye
// over the share of the facets in sight.
float SunReflection(float half_rise, float slope_offset_squared, float variance, float in_view, float light_cosine) {
  return WaterReflectance(light_cosine) * exp(-0.5 * slope_offset_squared / variance)
         / (8.0 * variance * half_rise * half_rise * half_rise * half_rise * in_view);
}

// DecodeNormalTexture: a normal map with x in alpha and y in green.
float3 DecodeHnmNormal(float4 color) {
  float3 normal;
  normal.xyz = color.agb * 2.0 - 1.0;
  const float tmp = saturate(1.0 - normal.x * normal.x - normal.y * normal.y) + 0.0001;
  normal.z = tmp * rsqrt(tmp);
  return normal;
}

// How far the sun's cascades have faded out with distance.
float PastCascades(float view_z) {
  const float inverse_fade_range = g_psLight.m_lightParams[8].x;
  const float negative_fade_ratio = g_psLight.m_lightParams[8].y;
  return saturate((view_z + negative_fade_ratio) * inverse_fade_range);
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

  const float shadow = lerp(lit * lit, 1.0, PastCascades(view_z));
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

// On Vanilla, the game's sRGB encode (GammaCorrection).
float3 EncodeSrgb(float3 linear_color) {
  if (CUSTOM_MGSV_ENHANCED_WATER) return renodx::color::srgb::Encode(linear_color);
  const float3 below_knee = step(linear_color, 0.0031308);
  return below_knee * (linear_color * 12.92) + (1 - below_knee) * (1.055 * pow(max(linear_color, 0.00001), (1.0 / 2.4)) - 0.055);
}

#endif  // SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_
