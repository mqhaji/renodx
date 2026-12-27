// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_

// The ports of the game's two cloud draws blend in linear light. The scene
// target holds sRGB-encoded values, and the host binds a copy of what it held
// just before the draw (runtime.hpp).

#include "../../shared.h"
#include "../sky/atmosphere.hlsli"

Texture2D<float4> cloud_scene_behind : register(t20);
// The sky change map (atmosphere/sky/sky_change.cs_5_0.hlsl), which the ports
// put on the clouds' light (SkyChange); null until the sky draw has made it.
Texture2D<float4> cloud_sky_change : register(t21);

// What the draws' blend (one, inverse source alpha) turns into color over the
// scene by cover, in linear light. Without cover the scene stays as it is, as
// with the game's shaders. Where the physical sky drew the sun or moon, the
// scene's alpha is minus the share of the pixel's light their beams make
// (atmosphere/sky/sky.hlsli): the clouds pass that part as a beam
// (SkyBeamShare), a disc shown below its beam's level stays until the beam
// falls under it, and the alpha written leaves the beams' new share behind.
float4 CloudBlendOutput(float4 position, float3 color, float cover) {
  if (cover <= 0.0) return 0.0;
  const float4 behind = cloud_scene_behind.Load(int3(position.xy, 0));
  const float3 scene = renodx::color::srgb::DecodeSafe(behind.rgb);
  if (behind.a >= 0.0) return float4(renodx::color::srgb::EncodeSafe(lerp(scene, color, cover)) - behind.rgb * (1.0 - cover), cover);
  const float beams = -behind.a * SkyBeamShare(1.0 - cover);
  const float discs_share = min(-behind.a, 1.0);
  const float3 blended = lerp(scene * (1.0 - discs_share), color, cover) + scene * min(beams, discs_share);
  const float alpha = (-behind.a - beams * dot(scene, 1.0) / max(dot(blended, 1.0), 1e-20)) / (1.0 - behind.a);
  return float4(renodx::color::srgb::EncodeSafe(blended) - behind.rgb * (1.0 - alpha), alpha);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_
