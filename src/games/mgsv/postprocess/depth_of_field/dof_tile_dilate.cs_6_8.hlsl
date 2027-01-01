// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 2: dilates near and far tile CoC so a disc can reach past its silhouette.
// Dilated far lets background blur continue under a foreground edge.
Texture2D<float4> tile_coc : register(t0);
RWTexture2D<float4> tile_dilated : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= tile_size)) return;

  const int2 self_coord = int2(id.xy);
  const float4 self = tile_coc.Load(int3(self_coord, 0));
  float dilated_near = self.x;
  float dilated_far = self.y;

  const int radius = int(min(dilate_tiles, 16u));
  if (radius > 0) {
    const int2 max_tile = int2(tile_size) - 1;
    for (int dy = -radius; dy <= radius; ++dy) {
      for (int dx = -radius; dx <= radius; ++dx) {
        if (dx == 0 && dy == 0) continue;
        const int2 neighbor_coord = clamp(self_coord + int2(dx, dy), 0, max_tile);
        const float4 neighbor = tile_coc.Load(int3(neighbor_coord, 0));
        const float2 gap_tiles = float2(max(abs(int2(dx, dy)) - 1, 0));
        const float dist_px = length(gap_tiles) * 16.0;
        if (neighbor.x > smallest_blur_px && neighbor.x > dilated_near && neighbor.x > dist_px) {
          dilated_near = max(dilated_near, neighbor.x);
        }
        if (neighbor.y > smallest_blur_px && neighbor.y > dilated_far && neighbor.y > dist_px) {
          dilated_far = max(dilated_far, neighbor.y);
        }
      }
    }
  }

  // .x = dilated near, .y = tile far, .z = tile near, .w = dilated far, in output pixels.
  tile_dilated[id.xy] = float4(dilated_near, self.y, self.x, dilated_far);
}
