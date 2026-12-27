// SPDX-License-Identifier: MIT
// Updates the panorama (water.hpp, panorama.hlsli) in a river or ocean draw's
// command list, with the draw's constants bound: per texel, what the panorama
// holds along the texel's direction from the camera's new place, then what
// the screen shows there now. The scene copy holds the scene without the
// rivers or the sea, encoded for display.
#include "../shared.h"
#include "./panorama.hlsli"

Texture2D<float4> scene_copy : register(t0);
Texture2D<float4> scene_depth : register(t1);
Texture2D<float4> history : register(t2);
// One texel: the camera's position at the history's update, 1 in alpha.
// Both are copied from the outputs after each update.
Texture2D<float4> history_center : register(t3);
// The engine's object motion image (rendering/motion.hlsli), 1 in red where
// something that moves drew. Not bound while temporal reconstruction is off.
Texture2D<float4> object_motion : register(t4);
// The sky environment map's level texels, in an ocean draw's list only
// (SeaPanoramaLight).
Texture2D<float4> sky_level : register(t5);
RWTexture2D<float4> panorama : register(u0);
RWTexture2D<float4> center : register(u1);

// What moves adds nothing: it would stay where it was seen once it has left.
// Without the object motion image, the screen nearer than this to the camera
// adds no surface instead, only light to a surface the texel already holds,
// which keeps the player out. What the camera comes close to was seen from
// farther away first.
static const float PANORAMA_NEAR = 7.0;
// Past this much camera movement since the last update, the few steps below
// would misplace what is kept, and it starts again.
static const float PANORAMA_RESET = 5.0;
// What is kept starts this far from the camera's new place.
static const float PANORAMA_KEEP_FIRST = 1.0;
static const uint PANORAMA_KEEP_STEPS = 4u;

// How far away the screen shows the scene along a direction, and at which
// pixel: PANORAMA_SKY for the sky, 0 off the screen. The offset reads the pixels
// beside it.
float ScreenDistance(float3 direction, int2 offset, out float2 position) {
  // The scene's distance per unit of view depth along the direction is
  // 1 / clip.w.
  const float4 clip = mul(float4(mul(float4(direction, 0.0), g_psScene.m_view).xyz, 0.0), g_psScene.m_projection);
  position = (clip.xy / clip.w * float2(0.5, -0.5) + 0.5) * g_psSystem.m_renderInfo.xy;
  if (!(clip.w > 1e-4 && all(position >= 0.0) && all(position < g_psSystem.m_renderInfo.xy))) return 0.0;
  const float raw_depth = scene_depth.Load(int3(int2(position) + offset, 0)).x;
  return raw_depth > 0.0 ? g_psScene.m_projectionParam.z / (raw_depth - g_psScene.m_projectionParam.w) / clip.w : PANORAMA_SKY;
}

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  uint size, height;
  panorama.GetDimensions(size, height);
  if (all(id.xy == 0u)) center[id.xy] = float4(g_psScene.m_eyepos.xyz, 1.0);
  const float3 direction = SkyEnvironmentDirection((float2(id.xy) + 0.5) / float(size));

  // What the history holds along the direction from the camera's new place.
  float4 kept = 0.0;
  const float4 previous_center = history_center.Load(int3(0, 0, 0));
  const float3 moved = g_psScene.m_eyepos.xyz - previous_center.xyz;
  if (previous_center.w > 0.0 && dot(moved, moved) < PANORAMA_RESET * PANORAMA_RESET) {
    if (dot(moved, moved) < 1e-8) {
      kept = history.Load(int3(id.xy, 0));
    } else {
      int2 met;
      float travel;
      const int found = MarchPanorama(history, moved, direction, PANORAMA_KEEP_FIRST, PANORAMA_KEEP_STEPS, met, travel);
      if (found == PANORAMA_SURFACE) kept = float4(history.Load(int3(met, 0)).rgb, travel);
      if (found == PANORAMA_OPEN) kept.a = PANORAMA_SKY;
    }
  }

  // What the screen shows there now.
  float2 position;
  const float distance = ScreenDistance(direction, 0, position);
  const bool held = abs(kept.a - distance) <= 0.1 * distance;
  // The frames' jitter swaps what an edge's texel shows, and the far shadows
  // would flicker with it. The nearer surface stays while a pixel beside still
  // shows it.
  bool stays = false;
  if (!held && kept.a > 0.0 && kept.a < distance) {
    for (int beside = 0; beside < 9; ++beside) {
      stays = stays || abs(kept.a - ScreenDistance(direction, int2(beside % 3, beside / 3) - 1, position)) <= 0.1 * kept.a;
    }
  }
  if (distance > 0.0 && !stays) {
    uint motion_width, motion_height;
    object_motion.GetDimensions(motion_width, motion_height);
    const bool moving = object_motion.Load(int3(position, 0)).r > 0.5;
    if (distance == PANORAMA_SKY) {
      kept = float4(0.0, 0.0, 0.0, PANORAMA_SKY);
    } else if (!moving && (motion_width > 0u || distance >= PANORAMA_NEAR || held)) {
      uint level_width, level_height;
      sky_level.GetDimensions(level_width, level_height);
      float3 light = renodx::color::srgb::Decode(max(0.0, scene_copy.Load(int3(position, 0)).rgb));
      if (level_width > 0u) {
        light /= SeaPanoramaLight(sky_level);
        // The sea never faces the top of a deck, and the light there says
        // nothing of its underside, which counts as dark: how level the surface
        // is shows in how much a second point, a little higher in the view,
        // rises over the first.
        if (direction.y < 0.0) {
          const float3 higher = normalize(direction + float3(0.0, 0.004, 0.0));
          float2 higher_position;
          const float3 along = higher * ScreenDistance(higher, 0, higher_position) - direction * distance;
          light *= abs(along.y) / max(length(along), 1e-3);
        }
      } else {
        light /= PanoramaLight();
      }
      light = min(light, 1000.0);
      // Part of what a surface the texel held shows now, which smooths the pixels
      // a texel spans over the frames' jitter.
      kept = held ? lerp(kept, float4(light, distance), float4(0.5, 0.5, 0.5, 0.1)) : float4(light, distance);
    }
  }
  panorama[id.xy] = kept;
}
