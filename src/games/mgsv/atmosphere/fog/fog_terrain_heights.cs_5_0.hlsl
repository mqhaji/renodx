// SPDX-License-Identifier: MIT

// The map's ground heights as one image, for the terrain shadow pass: the
// engine's height pages (rendering/terrain.hlsli) at a grid of points across
// the whole map. Heights stay as the atlas stores them: a share of the map's
// height range above its lowest point.

#include "../../rendering/terrain.hlsli"
#include "./fog_volume.hlsli"

Texture2D<float4> tile_map : register(t0);
Texture2D<float> height_atlas : register(t1);
RWTexture2D<float> heights : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  heights.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  TerrainPages pages;
  // The lowest height casts no shadow.
  if (!ReadTerrainPages(terrain_tiles, tile_map, height_atlas, pages)) {
    heights[id.xy] = 0.0;
    return;
  }
  heights[id.xy] = TerrainHeightAt(tile_map, height_atlas, pages, id.xy * (pages.tiles * pages.page) / uint2(width, height));
}
