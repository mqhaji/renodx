// SPDX-License-Identifier: MIT
// The screen-space ray march through a reverse-Z depth pyramid that the
// reflection trace (lighting/reflections/sssr_trace.cs_6_8.hlsl) and water
// (water/river_mirror.hlsli) share. The includer defines, before including this file,
//   float2 DepthTraceCell(int2 cell, int level)
// which returns a cell's nearest and farthest raw depth; at level 0 both are
// the pixel's depth.

#ifndef SRC_GAMES_MGSV_RENDERING_DEPTH_TRACE_HLSLI_
#define SRC_GAMES_MGSV_RENDERING_DEPTH_TRACE_HLSLI_

#if __SHADER_TARGET_MAJOR >= 6
#define DEPTH_TRACE_SELECT(condition, a, b) select(condition, a, b)
#else
#define DEPTH_TRACE_SELECT(condition, a, b) ((condition) ? (a) : (b))
#endif

struct DepthTraceRay {
  // The segment on screen in pixels, and reciprocal view depth at its ends.
  float2 start;
  float2 end;
  float inverse_start;
  float inverse_end;
  // The traced area in pixels, and the pyramid's level 0 size.
  float2 size;
  int2 grid;
  int maximum_level;
  uint maximum_steps;
  // Reciprocal view depth is (raw depth - depth_offset) / depth_scale.
  float depth_scale;
  float depth_offset;
  // A surface is a slab this deep plus footprint times its view depth.
  float thickness;
  float footprint;
  // A hit within a pixel of this one does not count.
  int2 receiver;
};

struct DepthTraceResult {
  // In pixels, inside the hit pixel.
  float2 position;
  float raw_depth;
  // How far along the segment the march got, and where it leaves the area.
  float current;
  float last;
  // The ray passed behind every surface of the last cell it left.
  bool behind;
};

// Trace the projected segment through the depth pyramid's cells, moving up a
// level after a cell the ray cannot hit in and down when a cell may hold a
// hit. A cell cannot hold a hit when the ray stays in front of its nearest
// surface or stays behind the back of its farthest one. Without the second
// test a ray behind foreground geometry would cross it one pixel at a time.
// Reciprocal view depth is linear along the screen-space segment; view depth
// itself is not.
bool TraceDepth(DepthTraceRay ray, out DepthTraceResult result) {
  result.position = 0.0;
  result.raw_depth = 0.0;
  result.current = 0.0;
  result.last = 0.0;
  result.behind = false;
  const float2 delta = ray.end - ray.start;
  if (!all(isfinite(delta)) || dot(delta, delta) < 1e-8) return false;
  const bool2 moving = abs(delta) >= 1e-8;
  const float2 inverse_delta = DEPTH_TRACE_SELECT(moving, rcp(delta), 0.0);
  float last = 1.0;
  [unroll]
  for (uint axis = 0u; axis < 2u; ++axis) {
    if (moving[axis]) last = min(last, max(-ray.start[axis] * inverse_delta[axis], (ray.size[axis] - ray.start[axis]) * inverse_delta[axis]));
  }
  result.last = last;
  const float epsilon = 1e-3 / max(length(delta), 1.0);
  float current = epsilon;
  int level = 0;
  [loop]
  for (uint step = 0u; step < ray.maximum_steps && current < last; ++step) {
    const float2 position = ray.start + current * delta;
    if (any(position < 0.0) || any(position >= ray.size)) {
      result.current = current;
      return false;
    }
    const int2 pixel = int2(position);
    const int2 mip_size = max(ray.grid >> level, 1);
    const int2 cell = min(pixel >> level, mip_size - 1);
    const float2 lower = float2(cell << level);
    const float2 upper = float2(cell.x + 1 == mip_size.x ? ray.grid.x : (cell.x + 1) << level,
                                cell.y + 1 == mip_size.y ? ray.grid.y : (cell.y + 1) << level);
    const float2 boundary = float2(delta.x > 0.0 ? upper.x : lower.x, delta.y > 0.0 ? upper.y : lower.y);
    const float2 crossing = DEPTH_TRACE_SELECT(moving, (boundary - ray.start) * inverse_delta, 1e30);
    const float next = min(last, max(min(crossing.x, crossing.y), current + epsilon));
    const float2 cell_depth = DepthTraceCell(cell, level);
    const float surface_inverse_z = (cell_depth.x - ray.depth_offset) / ray.depth_scale;
    const float inverse_z0 = lerp(ray.inverse_start, ray.inverse_end, current);
    const float inverse_z1 = lerp(ray.inverse_start, ray.inverse_end, next);
    // Background, or a depth that is not a number, has no surface to hit.
    const bool in_front = !(cell_depth.x > 0.0) || min(inverse_z0, inverse_z1) > surface_inverse_z;
    const bool behind = cell_depth.y > 0.0 && max(inverse_z0, inverse_z1) * (ray.depth_scale / max(cell_depth.y - ray.depth_offset, 1e-7) * ray.footprint + ray.thickness) < 1.0;
    if (in_front || behind) {
      result.behind = behind;
      current = next + epsilon;
      level = min(level + 1, ray.maximum_level);
      continue;
    }
    if (level > 0) {
      --level;
      continue;
    }
    // Neither in front of this pixel's surface nor behind its slab: a hit,
    // unless the pixel is the receiver's own neighborhood.
    if (max(abs(pixel.x - ray.receiver.x), abs(pixel.y - ray.receiver.y)) > 1) {
      const float t = saturate((surface_inverse_z - ray.inverse_start) / (ray.inverse_end - ray.inverse_start));
      // Kept inside the pixel that was tested: the segment ends on its border,
      // and the caller reads the hit's color at this position.
      result.position = clamp(abs(ray.inverse_end - ray.inverse_start) > 1e-10 ? ray.start + clamp(t, current, next) * delta : position,
                              float2(pixel) + 0.001, float2(pixel) + 0.999);
      result.raw_depth = cell_depth.x;
      result.current = current;
      return true;
    }
    current = next + epsilon;
  }
  result.current = current;
  return false;
}

#endif  // SRC_GAMES_MGSV_RENDERING_DEPTH_TRACE_HLSLI_
