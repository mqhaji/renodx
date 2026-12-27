// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_RAIN_COVER_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_RAIN_COVER_HLSLI_

// How much of the rain reaches a world position, from 0 to 1, by the game's
// rain cover map: a top-down image of the authored shelters around the camera,
// in two layers of height (x, z) and openness (y, w), which fades in as the
// rain starts. It spans 67 units, with an open border that holds outside it,
// and 50 units of height. map_position: across the map and down from its top.
// margin: how far above a shelter its cover ends, as a share of those 50 units;
// the game takes 0.04 for wet ground and 0.001 for fog.
float ReadRainOpenness(Texture2D<float4> rain_cover, SamplerState linear_clamp, float3 map_position, float margin) {
  const float4 shelter = rain_cover.SampleLevel(linear_clamp, map_position.xy * float2(0.015, -0.015) + 0.5, 0.0);
  const float2 below = saturate((shelter.xz + margin - (1.0 - saturate(0.02 * map_position.z))) / margin);
  const float2 open = below * shelter.yw + (1.0 - below);
  return open.x * open.y;
}

// The same from a world position. place: the map's center and top (x, y, w), as
// the game's materials hold it.
float ReadRainOpenness(Texture2D<float4> rain_cover, SamplerState linear_clamp, float3 world_position, float4 place, float margin) {
  return ReadRainOpenness(rain_cover, linear_clamp, float3(-world_position.x, world_position.z, -world_position.y) + place.xyw, margin);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_RAIN_COVER_HLSLI_
