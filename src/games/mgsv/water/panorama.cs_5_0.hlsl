// SPDX-License-Identifier: MIT
// Updates the panorama (water.hpp, panorama.hlsli) in a river draw's
// command list, with the draw's constants bound: per texel, what the panorama
// holds along the texel's direction from the camera's new place, then what
// the screen shows there now. The scene copy holds the scene without the
// rivers, encoded for display.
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
RWTexture2D<float4> panorama : register(u0);
RWTexture2D<float4> center : register(u1);

// What moves adds nothing: it would stay where it was seen once it has left,
// and the player covers what is behind them. Without the object motion image,
// the screen nearer than this to the camera adds no surface instead, only
// light to a surface the texel already holds, which keeps the player out on
// foot. What the camera comes close to was seen from farther away first.
static const float PANORAMA_NEAR = 7.0;
// A camera that moved farther than this since the last update went somewhere
// else, or the rivers were out of view on the way: the few steps below would
// misplace what is kept.
static const float PANORAMA_RESET = 5.0;
// What is kept starts this far from the camera's new place.
static const float PANORAMA_KEEP_FIRST = 1.0;
static const uint PANORAMA_KEEP_STEPS = 4u;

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

  // What the screen shows there now. The scene's distance per unit of view
  // depth along the direction is 1 / clip.w.
  const float4 clip = mul(float4(mul(float4(direction, 0.0), g_psScene.m_view).xyz, 0.0), g_psScene.m_projection);
  const float2 position = (clip.xy / clip.w * float2(0.5, -0.5) + 0.5) * g_psSystem.m_renderInfo.xy;
  if (clip.w > 1e-4 && all(position >= 0.0) && all(position < g_psSystem.m_renderInfo.xy)) {
    const float raw_depth = scene_depth.Load(int3(position, 0)).x;
    const float distance = g_psScene.m_projectionParam.z / (raw_depth - g_psScene.m_projectionParam.w) / clip.w;
    const bool held = abs(kept.a - distance) <= 0.1 * distance;
    uint motion_width, motion_height;
    object_motion.GetDimensions(motion_width, motion_height);
    const bool moving = object_motion.Load(int3(position, 0)).r > 0.5;
    if (!(raw_depth > 0.0)) {
      kept = float4(0.0, 0.0, 0.0, PANORAMA_SKY);
    } else if (!moving && (motion_width > 0u || distance >= PANORAMA_NEAR || held)) {
      const float3 light = min(renodx::color::srgb::Decode(max(0.0, scene_copy.Load(int3(position, 0)).rgb)) / PanoramaLight(), 1000.0);
      // Half of the light of a surface the texel held, which smooths the
      // pixels a texel spans over the frames' jitter.
      kept = float4(held ? lerp(kept.rgb, light, 0.5) : light, distance);
    }
  }
  panorama[id.xy] = kept;
}
