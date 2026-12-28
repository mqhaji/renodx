// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_LIGHT_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_LIGHT_HLSLI_

// The sky's light for what the game draws forward, water and glass, from the inputs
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

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_LIGHT_HLSLI_
