// SPDX-License-Identifier: MIT
// Builds one level of water's depth pyramid (water.hpp) from the level below:
// each cell's nearest raw depth in red and its farthest in green. Depth is
// reverse-Z, so the nearest is the maximum and the farthest the minimum;
// background is 0. The first level reads the scene depth, bound at t0; the
// others read the level below at t1, with t0 unbound.
Texture2D<float> scene_depth : register(t0);
Texture2D<float2> input_level : register(t1);
RWTexture2D<float2> output_level : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  uint width, height;
  output_level.GetDimensions(width, height);
  if (any(id.xy >= uint2(width, height))) return;
  uint2 depth_size, level_size;
  scene_depth.GetDimensions(depth_size.x, depth_size.y);
  input_level.GetDimensions(level_size.x, level_size.y);
  const bool from_depth = depth_size.x > 0u;
  // At odd sizes the last cell also takes the trailing texel. Every source
  // texel then belongs to a cell, so thin surfaces cannot drop out.
  const uint2 first = id.xy * 2u;
  const uint2 last = min(first + 2u + uint2(id.x + 1u == width, id.y + 1u == height), from_depth ? depth_size : level_size);
  float2 range = float2(0.0, 1.0);
  for (uint y = first.y; y < last.y; ++y) {
    for (uint x = first.x; x < last.x; ++x) {
      const float2 cell = from_depth ? scene_depth.Load(int3(x, y, 0)).xx : input_level.Load(int3(x, y, 0));
      range = float2(max(range.x, cell.x), min(range.y, cell.y));
    }
  }
  output_level[id.xy] = range;
}
