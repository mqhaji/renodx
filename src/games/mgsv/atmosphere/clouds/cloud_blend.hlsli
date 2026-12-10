// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_

// The ports of the game's two cloud draws blend in linear light. The scene
// target holds sRGB-encoded values, and the host binds a copy of what it held
// just before the draw (runtime.hpp).

#include "../../shared.h"

Texture2D<float4> cloud_scene_behind : register(t20);

// What the draws' blend (one, inverse source alpha) turns into color over the
// scene by cover, in linear light. Without cover the scene stays as it is, as
// with the game's shaders.
float4 CloudBlendOutput(float4 position, float3 color, float cover) {
  if (cover <= 0.0) return 0.0;
  const float3 behind = cloud_scene_behind.Load(int3(position.xy, 0)).rgb;
  return float4(renodx::color::srgb::EncodeSafe(lerp(renodx::color::srgb::DecodeSafe(behind), color, cover)) - behind * (1.0 - cover), cover);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_
