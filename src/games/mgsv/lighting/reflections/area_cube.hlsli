// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_AREA_CUBE_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_AREA_CUBE_HLSLI_

// The game's cube maps of places, which water and glass mirror, under today's light:
// the sky environment map takes the place of the sky they show, and the rest is relit.

#include "../../rendering/game_shader_common.hlsli"

// Where the cube shows sky (cube_sky.cs_5_0.hlsl): the share in alpha, the cube's
// color there times that share. Its last level holds each face's mean. Bound with the
// sky environment map.
TextureCube<float4> cube_sky : register(t20);
static const float CUBE_SKY_LAST_LEVEL = 6.0;
static const float CUBE_SKY_TEXELS_PER_RADIAN = 41.0;

// The cubes are captures of clear days with a high sun. The game's sun times its
// height over its ambient light on an upward surface then, and the physical sky's
// change of that ambient light (measured at 12:00 clear in Afghanistan, the sun 49
// degrees high).
static const float3 CAPTURE_SUN_OVER_AMBIENT = float3(6.37, 3.28, 1.41);
static const float3 CAPTURE_SKY_CHANGE = float3(0.569, 0.641, 0.770);

static const float3 CUBE_FACES[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

// The mean of the cube's sky; no share without the map.
float4 GetCubeSkyMean() {
  float4 mean = 0.0;
  [unroll]
  for (int face = 0; face < 6; ++face) {
    mean += cube_sky.SampleLevel(g_samplerAnisotropic_Wrap, CUBE_FACES[face], CUBE_SKY_LAST_LEVEL) / 6.0;
  }
  return mean;
}

// The share of sky in the cube along a direction over a width in radians.
float GetCubeSkyShare(float3 direction, float width) {
  return cube_sky.SampleLevel(g_samplerAnisotropic_Wrap, direction, log2(width * CUBE_SKY_TEXELS_PER_RADIAN)).a;
}

// The cube's surroundings were lit by the capture's sun and sky, and its own sky gives
// the sky's part: they take the live light on an upward surface over the capture's.
float3 RelightCube(float3 cube, float4 cube_sky_mean, float3 upward_light, bool ambient_follows_sky) {
  const float3 capture_light = 1.0 + CAPTURE_SUN_OVER_AMBIENT / (ambient_follows_sky ? CAPTURE_SKY_CHANGE : float3(1.0, 1.0, 1.0));
  return cube * upward_light * cube_sky_mean.a / (max(cube_sky_mean.rgb, 1e-4) * capture_light);
}

#endif  // SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_AREA_CUBE_HLSLI_
