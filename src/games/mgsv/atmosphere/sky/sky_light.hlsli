// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_LIGHT_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_LIGHT_HLSLI_

// The sky's light for what the game draws forward, water, glass and liquids, from the inputs
// the host binds to those draws on Enhanced.

#include "../../rendering/game_shader_common.hlsli"
#include "./atmosphere.hlsli"

// The sky environment map and its level texels (sky_environment.cs_5_0.hlsl), and the
// clouds' shadow (../clouds/cloud_shadow.hlsli).
Texture2D<float4> sky_environment : register(t17);
Texture2D<float4> sky_level : register(t18);
Texture2D<float> cloud_shadow_map : register(t19);

// The sky environment map's texels per radian, about.
static const float SKY_TEXELS_PER_RADIAN = 72.0;
// A lamp's radius in meters. The game stores none.
static const float LAMP_RADIUS = 0.1;

// The sky along a direction, y up, over a width in radians, in exposed light.
float3 ReadSky(float3 direction, float width) {
  return sky_environment.SampleLevel(g_samplerAnisotropic_Clamp, SkyEnvironmentUv(direction), clamp(log2(width * SKY_TEXELS_PER_RADIAN), 0.0, 8.0)).rgb;
}

// The sky's light over pi on level ground, exposed, from the sky environment
// map's level texels: their three matrices at the world's up
// (sky_environment.cs_5_0.hlsl).
float3 SkyLevelLight(Texture2D<float4> sky_level) {
  float3 light;
  [unroll]
  for (int channel = 0; channel < 3; ++channel) {
    light[channel] = dot(sky_level.Load(int3(3 + 4 * channel, 0, 0)).zw + sky_level.Load(int3(4 + 4 * channel, 0, 0)).zw, 1.0);
  }
  return max(light, 0.0) * g_psScene.m_exposure.z;
}

// How open the sky is at the draw, from 0 to 1. The engine's ambient light on a surface that
// faces up is what its light probes let through of the sky's.
float GetSkyOpenness() {
  return saturate(dot(g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz, 1.0) * g_psScene.m_exposure.z / max(dot(SkyLevelLight(sky_level), 1.0), 1e-6));
}

// The mirrored image of a round light over what a white surface that faces it shows. radius:
// the light's, and width: a pixel's across the mirrored directions, both in radians.
float GetMirroredLight(float3 mirror, float3 light_direction, float radius, float width) {
  const float3 offset = mirror - light_direction;
  const float variance = 0.25 * (radius * radius + width * width);
  return exp(-0.5 * dot(offset, offset) / variance) / (2.0 * variance);
}

// The share of light that a drop of water reflects (Schlick), 2% of it head on.
float GetWaterFresnel(float cosine) {
  return 0.02 + 0.98 * pow(1.0 - saturate(cosine), 5.0);
}

// The light a round drop of water sends to the eye, averaged over the drop, as a share of what
// a white surface that faces the light shows. Fitted to rays traced through a sphere.
// light_cosine: between the way the eye looks and the way to the light.
float GetDropScatter(float light_cosine) {
  return 4.05 * exp(9.0 * (light_cosine - 1.0)) + 0.025;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_LIGHT_HLSLI_
