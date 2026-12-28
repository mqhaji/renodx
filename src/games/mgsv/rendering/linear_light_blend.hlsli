// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_RENDERING_LINEAR_LIGHT_BLEND_HLSLI_
#define SRC_GAMES_MGSV_RENDERING_LINEAR_LIGHT_BLEND_HLSLI_

// Blending in linear light over a copy of the scene (scene_copy.hpp), for flames and glass.

#include "../shared.h"

// Which draws blend in linear light, and how.
static const uint LINEAR_LIGHT_NONE = 0;
static const uint LINEAR_LIGHT_COVER = 1;  // The game draws it over what is behind it.
static const uint LINEAR_LIGHT_FLAME = 2;  // The game adds it, but it hides some of what is behind it.
static const uint LINEAR_LIGHT_ADD = 3;    // It hides nothing.

// The blend unit mixes the scene's sRGB-encoded values as they are. The color and alpha this
// returns make it give the linear-light mix over the copied scene.
float4 BlendInLinearLight(float3 light, float opacity, float3 behind, uint linear_light) {
  const float passed = linear_light == LINEAR_LIGHT_ADD ? 1.0 : 1.0 - opacity;
  const float3 blended = renodx::color::srgb::EncodeSafe(renodx::color::srgb::DecodeSafe(behind) * passed + light * opacity);
  // What was drawn since the copy is not in it. What covers hides as much of them as in the game.
  float alpha = 1.0 - renodx::color::srgb::Encode(passed);
  if (linear_light == LINEAR_LIGHT_FLAME) {
    // Flames in front of flames would add up to too much light on encoded values, so they
    // hide as much of each other as of the scene's red, their strongest channel.
    const float range = renodx::color::srgb::EncodeSafe(light.r) - behind.r;
    if (abs(range) > 1e-4) alpha = saturate((blended.r - behind.r) / range);
  }
  return float4(blended - behind * (1.0 - alpha), alpha);
}

#endif  // SRC_GAMES_MGSV_RENDERING_LINEAR_LIGHT_BLEND_HLSLI_
