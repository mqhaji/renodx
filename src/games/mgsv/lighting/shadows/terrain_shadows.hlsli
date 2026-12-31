// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HLSLI_

// The terrain's sun shadow at a distance (terrain_shadows.hpp). Two
// levels of lines run along the light's horizontal direction: one over the
// whole map and a finer one around the camera. A texel holds the shadow's top,
// the height a point there must reach to see the light over the ground toward
// it, and the horizontal distance to the ground that sets that top.
//
// The record holds:
//   [0] the horizontal direction toward the light (xy as world x and z), the
//       tangent of its elevation, and 1 when this frame's levels are valid;
//   [1] the whole-map level and [2] the near level: where texel (0, 0) lies
//       (world x and z), the world distance between texels, texels a side
//       (0 when the level was not swept).
// A texel's x runs along its line toward the light, its y across the lines.

#include "../../shared.h"

static const uint TERRAIN_SHADOW_SWEEP_THREADS = 256u;
// The top where no ground toward the light lies on the map.
static const float TERRAIN_SHADOW_NONE = -1.0e9;
// The near level hands over to the whole-map level over this many of its
// texels before its edge.
static const float TERRAIN_SHADOW_BLEND_TEXELS = 32.0;

// The texel position of a world place on a level, with the light's horizontal
// direction.
float2 TerrainShadowTexel(float4 level, float2 toward_light, float2 world_xz) {
  const float2 offset = (world_xz - level.xy) / level.z;
  return float2(dot(offset, toward_light), dot(offset, float2(-toward_light.y, toward_light.x)));
}

// Bilinearly samples a terrain shadow level while ignoring TERRAIN_SHADOW_NONE
// sentinel texels so -1e9 never contaminates footprints near map rims.
float2 SampleTerrainShadow(Texture2D<float2> map, SamplerState linear_clamp, float2 texel, float size) {
  const float2 clamped = clamp(texel, 0.0, size - 1.0);
  const float2 base = floor(clamped);
  const float2 f = clamped - base;
  const float2 corner = (base + 1.0) / size;
  const float4 tops = map.GatherRed(linear_clamp, corner);
  const float4 distances = map.GatherGreen(linear_clamp, corner);
  const float4 bilinear = float4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
  const float4 weights = bilinear * float4(tops > 0.5 * TERRAIN_SHADOW_NONE);
  const float weight_sum = dot(weights, 1.0);
  if (weight_sum <= 1e-6) return float2(TERRAIN_SHADOW_NONE, 0.0);
  return float2(dot(weights, tops), dot(weights, distances)) / weight_sum;
}

#ifndef TERRAIN_SHADOW_SWEEP

#include "./pcss.hlsli"

Texture2D<float2> terrain_shadow_near : register(t21);
Texture2D<float2> terrain_shadow_far : register(t22);
StructuredBuffer<float4> terrain_shadow_record : register(t23);

// A point is lit above the shadow's top and shaded below it. The light's disk
// (PCSS's source size) sets the width over which it fades: the angle it spans
// times the distance to the ground that casts the shadow, in height at that distance. A texel's
// worth of the light's climb is the least width and the bias, since the
// levels know the ground only at their texels.
float TerrainShadowVisibility(float2 top_and_distance, float height, float spacing, float tan_elevation) {
  const float texel_climb = spacing * tan_elevation;
  const float disk = 2.0 * SHADOW_DIRECTIONAL_ANGULAR_RADIUS * CUSTOM_SHADOW_SOFTNESS * top_and_distance.y * (1.0 + tan_elevation * tan_elevation);
  return saturate(0.5 + (height + texel_climb - top_and_distance.x) / max(disk, texel_climb));
}

// The sun's or moon's visibility over the terrain and the horizontal distance
// to the ground that casts it (0 when unshaded or unavailable).
float2 TerrainSunShadow(float3 world_position, SamplerState linear_clamp) {
  if (!CUSTOM_MGSV_ENHANCED_SHADOWS) return float2(1.0, 0.0);
  const float4 light = terrain_shadow_record[0];
  if (light.w < 0.5) return float2(1.0, 0.0);
  const float4 far_level = terrain_shadow_record[1];
  const float4 near_level = terrain_shadow_record[2];
  const float2 near_texel = TerrainShadowTexel(near_level, light.xy, world_position.xz);
  const float near_edge = min(min(near_texel.x, near_texel.y), min(near_level.w - 1.0 - near_texel.x, near_level.w - 1.0 - near_texel.y));
  const float near_weight = (near_level.w > 0.0 ? saturate(near_edge / TERRAIN_SHADOW_BLEND_TEXELS) : 0.0);
  float visibility = 1.0;
  float caster_distance = 0.0;
  [branch]
  if (near_weight < 1.0) {
    const float2 far_texel = TerrainShadowTexel(far_level, light.xy, world_position.xz);
    if (all(far_texel >= 0.0) && all(far_texel <= far_level.w - 1.0)) {
      const float2 top = SampleTerrainShadow(terrain_shadow_far, linear_clamp, far_texel, far_level.w);
      visibility = TerrainShadowVisibility(top, world_position.y, far_level.z, light.z);
      caster_distance = top.x > 0.5 * TERRAIN_SHADOW_NONE ? top.y : 0.0;
    }
  }
  [branch]
  if (near_weight > 0.0) {
    const float2 top = SampleTerrainShadow(terrain_shadow_near, linear_clamp, near_texel, near_level.w);
    visibility = lerp(visibility, TerrainShadowVisibility(top, world_position.y, near_level.z, light.z), near_weight);
    caster_distance = lerp(caster_distance, top.x > 0.5 * TERRAIN_SHADOW_NONE ? top.y : 0.0, near_weight);
  }
  return float2(visibility, caster_distance);
}

// The sun's or moon's visibility over the terrain at a world position: 1
// without valid levels or past their reach. Its inputs are bound only under
// Enhanced shadows.
float TerrainSunVisibility(float3 world_position, SamplerState linear_clamp) {
  return TerrainSunShadow(world_position, linear_clamp).x;
}

// How much the terrain's shadow counts inside the cascades too. They can miss
// hills far toward the light, which even Cascade 0 culls when the sun is low.
// Gate by caster distance so nearby bumps stay driven by the cascades while
// distant hills shade seamlessly right up to the camera.
float TerrainShadowShare(float3 view_position, float caster_distance) {
  return max(saturate((length(view_position) - 90.0) / 20.0), smoothstep(20.0, 45.0, caster_distance));
}

// Terrain Shadow Debug View: the sun's direct light shows the terrain's
// visibility, magenta where the levels are not valid.
#define CUSTOM_TERRAIN_SHADOW_DEBUG (CUSTOM_MGSV_ENHANCED_SHADOWS && CUSTOM_TERRAIN_SHADOW_DEBUG_VIEW >= 0.5)

float3 TerrainShadowDebug(float visibility) {
  return terrain_shadow_record[0].w >= 0.5 ? visibility.xxx : float3(1.0, 0.0, 1.0);
}

#endif  // TERRAIN_SHADOW_SWEEP

#endif  // SRC_GAMES_MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HLSLI_
