// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_SHADOW_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_SHADOW_HLSLI_

// The shadow of the game's clouds on the world (runtime.hpp,
// cloud_shadow.cs_5_0.hlsl). The map covers one repeat of the game's cloud
// pattern on the level plane at the camera's height: a texel holds the share
// of the sun's or moon's light that reaches the plane there through the
// clouds. The pattern repeats, so the map needs no origin.
//
// Readers get the map from its second mip on: the pass samples the game's noise
// more coarsely than its texels, and the average steadies the shadow as it
// drifts. As the first mip in their view, no sampler's mip bias can sharpen it.

static const float CLOUD_SHADOW_TEXELS = 512.0;
// The mip of one texel, the map's mean, in the readers' view.
static const int CLOUD_SHADOW_MEAN_MIP = 8;
// The pattern repeats every 40 km over the cloud material's noise scale,
// which is 9 in the game's data. The pass writes no shadow for another scale.
static const float CLOUD_SHADOW_NOISE_SCALE = 9.0;
static const float CLOUD_SHADOW_REPEAT = 40000.0 / CLOUD_SHADOW_NOISE_SCALE;

// The light at a place as a share of the light the game's weather sets. The
// artists' light color is the light under that weather's clouds, so the
// clouds move it between their shadows and their gaps and keep its mean. 1
// without a map. In the world: eye is the camera's place, from_eye the place
// from it, toward_light the direction toward the light.
float CloudShadowWorld(Texture2D<float> shadow_map, SamplerState linear_wrap, float3 eye, float3 from_eye, float3 toward_light) {
  const float mean = shadow_map.Load(int3(0, 0, CLOUD_SHADOW_MEAN_MIP));
  if (mean <= 0.0) return 1.0;
  // Where the light that reaches the place passed the camera's height.
  const float2 passed = eye.xz + from_eye.xz - toward_light.xz * (from_eye.y / max(toward_light.y, 0.05));
  return shadow_map.SampleLevel(linear_wrap, passed / CLOUD_SHADOW_REPEAT, 0.0) / mean;
}

float CloudShadowMean(Texture2D<float> shadow_map) {
  return shadow_map.Load(int3(0, 0, CLOUD_SHADOW_MEAN_MIP));
}

// Raw un-normalized cloud transmittance [0.35, 1.0] (1.0 without a map), in world space.
float CloudShadowRawWorld(Texture2D<float> shadow_map, SamplerState linear_wrap, float3 eye, float3 from_eye, float3 toward_light) {
  if (CloudShadowMean(shadow_map) <= 0.0) return 1.0;
  const float2 passed = eye.xz + from_eye.xz - toward_light.xz * (from_eye.y / max(toward_light.y, 0.05));
  return shadow_map.SampleLevel(linear_wrap, passed / CLOUD_SHADOW_REPEAT, 0.0);
}

// Raw un-normalized cloud transmittance [0.35, 1.0] (1.0 without a map).
float CloudShadowRaw(Texture2D<float> shadow_map, SamplerState linear_wrap, float3 view_position, float4x4 view_to_world, float3 view_toward_light) {
  return CloudShadowRawWorld(shadow_map, linear_wrap, mul(float4(0.0, 0.0, 0.0, 1.0), view_to_world).xyz, mul(float4(view_position, 0.0), view_to_world).xyz,
                             normalize(mul(float4(view_toward_light, 0.0), view_to_world).xyz));
}

// The same with the place and the direction toward the light in view space;
// view_to_world is the scene constants' m_view.
float CloudShadow(Texture2D<float> shadow_map, SamplerState linear_wrap, float3 view_position, float4x4 view_to_world, float3 view_toward_light) {
  return CloudShadowWorld(shadow_map, linear_wrap, mul(float4(0.0, 0.0, 0.0, 1.0), view_to_world).xyz, mul(float4(view_position, 0.0), view_to_world).xyz,
                          normalize(mul(float4(view_toward_light, 0.0), view_to_world).xyz));
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_SHADOW_HLSLI_
