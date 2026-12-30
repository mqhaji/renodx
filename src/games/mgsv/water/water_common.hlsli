// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_
#define SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_

// What the river and ocean shaders (river.hlsli, ocean.hlsli) have in common:
// the game's inputs and shader library nodes, whose math is the game's step for
// step, and what the mod adds to both on Enhanced.

#include "../atmosphere/fog/fog_read.hlsli"
#include "../atmosphere/sky/sky_light.hlsli"
#include "../lighting/shadows/cascade_shadow.hlsli"
#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"

// Levels the mod chooses are read through g_samplerAnisotropic_Clamp and, on
// rivers, g_samplerAnisotropic_Wrap. The game's water shaders leave those alone,
// so they carry no mip bias (rendering/game_shader_common.hlsli). At a chosen
// level their filter is linear.

Texture2D<float4> fog_volume : register(t12);
Texture2D<float4> depth_texture : register(t13);
Texture2D<float4> shadow_atlas : register(t14);

static const float TWO_OVER_PI = 0.63662;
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

// The fog at a pixel's view depth.
float4 FogAt(float2 pixel, float view_z, bool cubic) {
  return ReadVolumetricFog(fog_volume, g_samplerLinear_Clamp, ScreenToClipCoordinate(pixel), view_z, g_psScene.m_fogParam[1].xy, cubic);
}

// On Vanilla, the game's sRGB encode.
float3 EncodeSrgb(float3 linear_color) {
  if (CUSTOM_MGSV_ENHANCED_WATER) return renodx::color::srgb::EncodeSafe(linear_color);
  return GammaCorrection(linear_color);
}

#endif  // SRC_GAMES_MGSV_WATER_WATER_COMMON_HLSLI_
