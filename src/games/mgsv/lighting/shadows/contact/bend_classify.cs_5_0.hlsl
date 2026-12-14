// SPDX-License-Identifier: MIT
// MGSV tile culling for Bend shadows. See ../BEND_LICENSE.md for the trace it feeds.

#include "bend_common.hlsli"

// Depth ranges of pixel blocks and of cells of 8 x 8 blocks (bend_depth_tiles), unbound for the sun.
Texture2D<float4> bend_depth_tiles : register(t0);
RWByteAddressBuffer bend_tiles : register(u0);

// Whether the light may reach a surface between two view depths within a
// square of pixels, given the camera ray through its center and half the rays'
// spread across it. Tests the bounding sphere of that part of the view.
bool BendSlabReached(BendReach reach, float2 center_ray, float2 half_ray, float near, float far) {
  const float half_depth = 0.5 * (far - near);
  const float2 spread = abs(center_ray) * half_depth + half_ray * far;
  // The sphere's radius on top of the largest margin the trace gives a receiver inside it.
  return BendLightReaches(reach, float3(center_ray, 1.0) * (near + half_depth),
                          sqrt(dot(spread, spread) + half_depth * half_depth) * 1.0001
                              + far * (length(2.0 * bend_projection_param.xy / bend_viewport.xy) + 0.00001));
}

// The same for a square of pixels from its depth range (bend_depth_tiles).
bool BendSquareReached(BendReach reach, float3 range, float2 first_pixel, float pixels) {
  const float2 inverse_size = rcp(bend_viewport.xy);
  const float2 first_ray = BendViewRay(first_pixel, inverse_size);
  const float2 last_ray = BendViewRay(first_pixel + pixels, inverse_size);
  const float2 center_ray = 0.5 * (first_ray + last_ray);
  const float2 half_ray = 0.5 * abs(last_ray - first_ray);
  // The sky's pixels lie at depth 0, and so at one view depth. The trace
  // takes a receiver without a usable view depth as lit.
  const float3 denominator = float3(range.zy, 0.0) - bend_projection_param.w;
  const float3 view_depth = bend_projection_param.z / denominator;
  return (range.z < BEND_NO_SURFACE && (any(denominator.xy <= 0.0) || !all(isfinite(view_depth.xy)) || BendSlabReached(reach, center_ray, half_ray, view_depth.y, view_depth.x)))
         || (range.x <= 0.0 && (denominator.z <= 0.0 || !isfinite(view_depth.z) || BendSlabReached(reach, center_ray, half_ray, view_depth.z, view_depth.z)));
}

[numthreads(BEND_GROUP_SIZE, 1, 1)]
void main(uint3 group: SV_GroupID, uint lane: SV_GroupIndex) {
  // One thread per trace tile of every admitted light: 64 rays of 64 receivers
  // each, about 64 pixels a side. A local light reaches the surfaces of few of
  // the tiles in its bounds, so the trace runs only for the tiles listed here.
  // A tile is listed unless every block of pixels its receivers lie in holds
  // only depths the light cannot reach, by the trace's own test.
  uint tile = (group.x + (group.y << BEND_TILE_ROW_BITS)) * BEND_GROUP_SIZE + lane;
  const uint light_count = asuint(bend_lights.Load(0u).x);
  // Each light stores the running total of trace tiles. Skipped lights repeat
  // the preceding total, so binary search jumps over them and finds the light
  // that owns this tile.
  uint light_index = 0u;
  uint lights_end = light_count;
  [loop]
  while (light_index < lights_end) {
    const uint middle = light_index + ((lights_end - light_index) >> 1u);
    if (bend_dispatch.Load(middle * BEND_RECORD_STRIDE + BEND_TRACE_END_OFFSET) <= tile) {
      light_index = middle + 1u;
    } else {
      lights_end = middle;
    }
  }
  if (light_index == light_count) return;
  const uint record = light_index * BEND_RECORD_STRIDE;
  tile -= light_index == 0u ? 0u : bend_dispatch.Load(record - BEND_RECORD_STRIDE + BEND_TRACE_END_OFFSET);
  // Recover the sweep from the cumulative tile counts written by setup.
  const uint sweeps = bend_dispatch.Load(record + 44u);
  uint first_tile = 0u;
  uint sweep = 0u;
  [loop]
  for (; sweep < sweeps; ++sweep) {
    const uint last_tile = bend_dispatch.Load(record + BEND_DISPATCH_HEADER + sweep * BEND_DISPATCH_STRIDE + 20u);
    if (tile < last_tile) break;
    first_tile = last_tile;
  }
  if (sweep == sweeps) return;
  tile -= first_tile;
  const uint address = record + BEND_DISPATCH_HEADER + sweep * BEND_DISPATCH_STRIDE;
  const uint columns = bend_dispatch.Load(address + 4u);
  const int2 tile_relative = int2(tile % columns, tile / columns) * BEND_GROUP_SIZE + asint(bend_dispatch.Load2(address + 12u));

  const float light_type = float(ReadBendLightKind(light_index).x);
  bool live = light_type < 0.5 || !BendReceiverCulling();
  if (!live) {
    // The pixels of the tile's receivers lie between its first and last rays.
    // Those rays end side by side, so one coordinate of their ends is the
    // same; with it as the rays' main axis each runs 63 pixels toward the
    // light, and no shorter than the trace's ray, whichever axis that takes.
    const float2 light = asfloat(bend_dispatch.Load2(record));
    const int2 light_grid = int2(floor(light));
    const float2 light_fraction = frac(light) - 0.5;
    const int2 last_relative = BendRayOrigin(tile_relative, BEND_GROUP_SIZE - 1u);
    const float major = tile_relative.y == last_relative.y ? tile_relative.y : tile_relative.x;
    const float start_distance = abs(major) + (major > 0.0 ? -1.0 : 1.0) * (tile_relative.y == last_relative.y ? light_fraction.y : light_fraction.x);
    const float2 first_start = float2(tile_relative + light_grid) + 0.5;
    const float2 last_start = float2(last_relative + light_grid) + 0.5;
    const float2 first_end = first_start - (float2(tile_relative) - light_fraction) / start_distance * float(BEND_GROUP_SIZE - 1);
    const float2 last_end = last_start - (float2(last_relative) - light_fraction) / start_distance * float(BEND_GROUP_SIZE - 1);
    // Two pixels more cover the rounding of this arithmetic against the
    // trace's, and a corner ray whose main axis the trace takes the other way.
    const int4 bounds = asint(bend_dispatch.Load4(record + 16u));
    const int2 first_pixel = max(int2(floor(clamp(min(min(first_start, last_start), min(first_end, last_end)), -1.0e6, 1.0e6))) - 2, bounds.xy);
    const int2 last_pixel = min(int2(floor(clamp(max(max(first_start, last_start), max(first_end, last_end)), -1.0e6, 1.0e6))) + 2, bounds.zw - 1);
    const BendReach reach = ReadBendReach(light_index, light_type);
    // A tile at the light's own pixel has no main axis to speak of and stays listed.
    live = !(start_distance >= 0.25);
    // First the cells of 8 x 8 blocks the receivers lie in, which rule out
    // most tiles, then the blocks of the cells the light may reach.
    const int cell = BEND_DEPTH_BLOCK * 8;
    const int cell_rows = (int(bend_viewport.y + 0.5) + BEND_DEPTH_BLOCK - 1) / BEND_DEPTH_BLOCK;
    const int4 blocks = int4(first_pixel, last_pixel) / BEND_DEPTH_BLOCK;
    [loop]
    for (int cell_row = first_pixel.y / cell; !live && cell_row <= last_pixel.y / cell; ++cell_row) {
      [loop]
      for (int cell_column = first_pixel.x / cell; !live && cell_column <= last_pixel.x / cell; ++cell_column) {
        if (!BendSquareReached(reach, bend_depth_tiles.Load(int3(cell_column, cell_rows + cell_row, 0)).xyz, float2(cell_column, cell_row) * cell, cell)) continue;
        const int4 cell_blocks = int4(max(blocks.xy, int2(cell_column, cell_row) * 8), min(blocks.zw, int2(cell_column, cell_row) * 8 + 7));
        [loop]
        for (int row = cell_blocks.y; !live && row <= cell_blocks.w; ++row) {
          [loop]
          for (int column = cell_blocks.x; !live && column <= cell_blocks.z; ++column) {
            live = BendSquareReached(reach, bend_depth_tiles.Load(int3(column, row, 0)).xyz, float2(column, row) * BEND_DEPTH_BLOCK, BEND_DEPTH_BLOCK);
          }
        }
      }
    }
  }
  if (!live) return;
  // The list's entry, then the trace's indirect arguments: 64 groups by the
  // tiles so far, in rows of BEND_TILE_ROWS. Setup admits no more tiles than
  // the list holds.
  uint entry;
  bend_tiles.InterlockedAdd(12u, 1u, entry);
  bend_tiles.Store3(BEND_TILE_LIST_OFFSET + entry * BEND_TILE_ENTRY, uint3(light_index, asuint(tile_relative)));
  bend_tiles.InterlockedMax(4u, min(entry + 1u, BEND_TILE_ROWS));
  bend_tiles.InterlockedMax(8u, (entry >> BEND_TILE_ROW_BITS) + 1u);
}
