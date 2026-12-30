// SPDX-License-Identifier: MIT
// Maintains a camera-orbit-invariant world-space 512x512 XZ overhead deck
// height map centered on the camera snapped to 2 m cells (ocean.hpp,
// ocean.hlsli). Two passes share this shader:
// - Shift pass (history_map bound at t0, scene_depth unbound): copies the
//   previous map shifted by the integer texel delta between origins, clearing
//   exposed border cells.
// - Stamp pass (scene_depth bound at t1, object_motion optional at t2):
//   scatters static overhead geometry above the sea level into deck_map using
//   InterlockedMax of height above sea (asuint float bits).
#include "../rendering/game_shader_common.hlsli"

Texture2D<float> history_map : register(t0);
Texture2D<float> scene_depth : register(t1);
Texture2D<float4> object_motion : register(t2);
Texture2D<float4> history_origin : register(t3);
RWTexture2D<uint> deck_map : register(u0);
RWTexture2D<float4> current_origin : register(u1);

static const int DECK_MAP_TEXELS = 512;
static const float DECK_CELL_METERS = 2.0;
static const float DECK_MIN_VIEW_Z = 4.0;
static const float DECK_MAX_VIEW_Z = 450.0;
static const float DECK_MIN_HEIGHT = 2.5;
static const float DECK_MAX_HEIGHT = 200.0;

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const float2 snapped_origin = floor(g_psScene.m_eyepos.xz / DECK_CELL_METERS) * DECK_CELL_METERS;
  const float sea_y = g_psMaterial.m_materials[0].z;

  uint hist_width, hist_height;
  history_map.GetDimensions(hist_width, hist_height);
  if (hist_width > 0u) {
    if (any(id.xy >= uint2(DECK_MAP_TEXELS, DECK_MAP_TEXELS))) return;
    if (all(id.xy == 0u)) {
      current_origin[uint2(0u, 0u)] = float4(snapped_origin, sea_y, 1.0);
    }
    const float4 prev_origin = history_origin.Load(int3(0, 0, 0));
    uint copied = 0u;
    if (prev_origin.w > 0.5 && abs(prev_origin.z - sea_y) < 1.0) {
      const int2 delta = int2(round((snapped_origin - prev_origin.xy) / DECK_CELL_METERS));
      const int2 src = int2(id.xy) + delta;
      if (all(src >= 0) && all(src < DECK_MAP_TEXELS)) {
        const float held = history_map.Load(int3(src, 0));
        if (held > 0.0 && isfinite(held)) {
          copied = asuint(held);
        }
      }
    }
    deck_map[id.xy] = copied;
    return;
  }

  uint depth_width, depth_height;
  scene_depth.GetDimensions(depth_width, depth_height);
  if (depth_width == 0u || depth_height == 0u) return;

  // Subsample every 4x4 render pixels (1/16th threads) for low overhead while
  // still densely populating 2 m world cells.
  const uint2 pixel = id.xy * 4u + 1u;
  if (any(pixel >= uint2(depth_width, depth_height))) return;

  uint motion_width, motion_height;
  object_motion.GetDimensions(motion_width, motion_height);
  if (motion_width == depth_width && motion_height == depth_height) {
    if (object_motion.Load(int3(pixel, 0)).r > 0.5) return;
  }

  const float raw_depth = scene_depth.Load(int3(pixel, 0));
  if (!(raw_depth > 0.0)) return;
  const float view_z = ReconstructViewZ(raw_depth, g_psScene.m_projectionParam);
  if (!(view_z >= DECK_MIN_VIEW_Z && view_z <= DECK_MAX_VIEW_Z) || !isfinite(view_z)) return;

  const float2 clip = ScreenToClipCoordinate(float2(pixel)) - g_psScene.m_cameraCenterOffset.xy;
  const float3 view_pos = ReconstructViewPos2(clip, raw_depth, g_psScene.m_projectionParam);
  const float3 world_pos = g_psScene.m_eyepos.xyz + RotateToWorld(view_pos);
  const float height_above_sea = world_pos.y - sea_y;
  if (!(height_above_sea >= DECK_MIN_HEIGHT && height_above_sea <= DECK_MAX_HEIGHT) || !isfinite(height_above_sea)) return;

  const int2 cell = int2(floor((world_pos.xz - snapped_origin) / DECK_CELL_METERS)) + (DECK_MAP_TEXELS / 2);
  if (any(cell < 0) || any(cell >= DECK_MAP_TEXELS)) return;
  InterlockedMax(deck_map[cell], asuint(height_above_sea));
}
