// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_RENDERING_TERRAIN_HLSLI_
#define SRC_GAMES_MGSV_RENDERING_TERRAIN_HLSLI_

// The map's ground heights, looked up as the terrain vertex shader
// (NewTerrain_Depth_vs) does. The engine keeps the ground as pages of 16-bit
// heights in an atlas, at full detail around the player and coarser pages for
// the rest of the map. A tile map gives each tile's page and level: a page
// holds the same number of heights a side at every level and covers one tile
// at level 0, twice as many a side with each level. Heights are a share of the
// map's height range above its lowest point.
//
// Points are counted in level 0 heights from the map's first corner; the
// terrain draw's material constants hold the map's tiles across (xy) and a
// page's share of the atlas (zw).

struct TerrainPages {
  uint2 page;   // Heights a side in a page.
  uint2 tiles;  // Tiles across the map.
};

// False while the terrain draw's constants have not been copied yet (they read
// as zero) or do not fit the bound tile map.
bool ReadTerrainPages(float4 terrain_tiles, Texture2D<float4> tile_map, Texture2D<float> height_atlas, out TerrainPages pages) {
  uint atlas_width, atlas_height;
  height_atlas.GetDimensions(atlas_width, atlas_height);
  uint tiles_width, tiles_height;
  tile_map.GetDimensions(tiles_width, tiles_height);
  pages.page = uint2(terrain_tiles.zw * float2(atlas_width, atlas_height) + 0.5);
  pages.tiles = uint2(terrain_tiles.xy + 0.5);
  return all(pages.page != 0u) && all(pages.tiles != 0u) && pages.tiles.x <= tiles_width && pages.tiles.y <= tiles_height;
}

// The stored height at a level 0 point, from the page of the tile it lies in,
// at that tile's level: the level's height at or before the point.
float TerrainHeightAt(Texture2D<float4> tile_map, Texture2D<float> height_atlas, TerrainPages pages, uint2 point_index) {
  // xyz: the tile's page column, page row and level, each as value / 255.
  const uint3 entry = uint3(tile_map.Load(int3(point_index / pages.page, 0)).xyz * 255.4);
  return height_atlas.Load(int3(entry.xy * pages.page + (point_index >> entry.z) % pages.page, 0));
}

// The height at any place, in level 0 heights from the first corner, as the
// bilinear blend of the four heights of its tile's level around it. Clamped to
// the map.
float TerrainHeightSmooth(Texture2D<float4> tile_map, Texture2D<float> height_atlas, TerrainPages pages, float2 position) {
  const float2 last = float2(pages.tiles * pages.page - 1u);
  position = clamp(position, 0.0, last);
  const uint level = uint(tile_map.Load(int3(uint2(position) / pages.page, 0)).z * 255.4);
  const float spacing = float(1u << level);
  const float2 lattice = position / spacing;
  const float2 base = floor(lattice);
  const float2 blend = lattice - base;
  const uint2 low = uint2(min(base * spacing, last));
  const uint2 high = uint2(min((base + 1.0) * spacing, last));
  const float h00 = TerrainHeightAt(tile_map, height_atlas, pages, low);
  const float h10 = TerrainHeightAt(tile_map, height_atlas, pages, uint2(high.x, low.y));
  const float h01 = TerrainHeightAt(tile_map, height_atlas, pages, uint2(low.x, high.y));
  const float h11 = TerrainHeightAt(tile_map, height_atlas, pages, high);
  return lerp(lerp(h00, h10, blend.x), lerp(h01, h11, blend.x), blend.y);
}

#endif  // SRC_GAMES_MGSV_RENDERING_TERRAIN_HLSLI_
