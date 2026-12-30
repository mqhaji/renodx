// SPDX-License-Identifier: MIT

// Blends each fog cell's estimates of this frame, the sun's visibility and the
// local lights' light, with the values last frame's images hold at the same
// place in the world, one twentieth new. Forty-odd frames of four points each
// make the result. A cell with no previous value takes its estimate whole.
//
// The old values are kept within the range of this frame's estimates in the
// 27 cells in and around the cell. Where a shadow or a light has just arrived
// or left, those estimates agree and the old value gives way at once; where
// they are noisy, the old value steadies them.

#include "./fog_volume.hlsli"

// The fog draw's scene constants of the previous execution.
cbuffer PreviousFogDrawScene : register(b9) {
  FogScene previous_scene;
}

Texture2D<float2> history : register(t2);
Texture2D<float4> estimate : register(t3);
Texture2D<float4> local_estimate : register(t5);
Texture2D<float4> local_history : register(t6);
SamplerState linear_clamp : register(s0);
RWTexture2D<float2> visibility : register(u1);
RWTexture2D<float4> local_light : register(u2);

static const float NEW_WEIGHT = 0.05;
// A thread group takes a block of 8 x 8 cells through this many slices, so
// each slice's estimates are read once for the slices before and after it
// (HISTORY_BLOCK_CELLS and HISTORY_SLICES in state.hpp).
static const uint CHUNK_SLICES = 8u;

// One slice's estimates in the block and the ring of cells around it: the
// local lights' light in RGB, the sun's visibility in alpha, and the sky's
// visibility separately.
groupshared float4 estimates[100];
groupshared float sky_estimates[100];

struct EstimateRange {
  float4 least;
  float4 greatest;
  float sky_least;
  float sky_greatest;
};

// Reads a slice's estimates around the block, then returns their range over
// the cell and its eight neighbors in that slice. Every thread of the group
// calls it at the same time.
EstimateRange RangeAround(uint slice, uint2 cells, uint2 block, uint2 thread, uint thread_index) {
  GroupMemoryBarrierWithGroupSync();
  for (uint entry = thread_index; entry < 100u; entry += 64u) {
    const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells
                        + uint2(clamp(int2(block) + int2(entry % 10u, entry / 10u) - 1, 0, int2(cells) - 1));
    const float4 cell_estimate = estimate[texel];
    float4 value = float4(0.0, 0.0, 0.0, cell_estimate.x);
    if ((fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u) {
      value.rgb = local_estimate[texel].rgb;
    }
    estimates[entry] = value;
    sky_estimates[entry] = cell_estimate.z;
  }
  GroupMemoryBarrierWithGroupSync();
  EstimateRange range = {
      estimates[thread.y * 10u + thread.x],
      estimates[thread.y * 10u + thread.x],
      sky_estimates[thread.y * 10u + thread.x],
      sky_estimates[thread.y * 10u + thread.x],
  };
  [unroll]
  for (uint around = 1u; around < 9u; ++around) {
    const uint entry_index = (thread.y + around / 3u) * 10u + thread.x + around % 3u;
    const float4 value = estimates[entry_index];
    const float sky_value = sky_estimates[entry_index];
    range.least = min(range.least, value);
    range.greatest = max(range.greatest, value);
    range.sky_least = min(range.sky_least, sky_value);
    range.sky_greatest = max(range.sky_greatest, sky_value);
  }
  return range;
}

[numthreads(8, 8, 1)]
void main(uint3 group: SV_GroupID, uint3 thread: SV_GroupThreadID, uint thread_index: SV_GroupIndex) {
  const uint2 cells = uint2(fog_cells_x, fog_cells_y);
  const uint2 blocks = (cells + 7u) / 8u;
  const uint first = (group.x / blocks.x) * CHUNK_SLICES;
  const uint2 block = uint2(group.x % blocks.x, group.y) * 8u;
  const uint2 cell = block + thread.xy;
  const bool inside = all(cell < cells);
  const bool local_lights = (fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u;
  const float2 clip = FogClip((float2(cell) + 0.5) / float2(cells));

  // The ranges in the slice before, this slice and the one after.
  EstimateRange range_before = RangeAround(first == 0u ? 0u : first - 1u, cells, block, thread.xy, thread_index);
  EstimateRange range_here = RangeAround(first, cells, block, thread.xy, thread_index);
  for (uint slice = first; slice < first + CHUNK_SLICES; ++slice) {
    // The cell's own estimates, before the next slice replaces them.
    const float4 own = estimates[(thread.y + 1u) * 10u + thread.x + 1u];
    const float own_sky = sky_estimates[(thread.y + 1u) * 10u + thread.x + 1u];
    const EstimateRange range_after = RangeAround(min(slice + 1u, uint(FOG_SLICES) - 1u), cells, block, thread.xy, thread_index);
    float lit = own.a;
    float sky_lit = own_sky;
    float3 local_source = own.rgb;
    if (inside && (fog_flags & FOG_FLAG_HISTORY) != 0u) {
      // Last frame's values at the cell's middle. The cell at slice s covers
      // slice coordinates s - 1 to s, so a depth's coordinate is its slice
      // plus a half. Depths before the first slice belong to the first cell.
      const float far_depth = FogSliceDepth(float(slice));
      const float near_depth = slice == 0u ? 0.0 : FogSliceDepth(float(slice) - 1.0);
      const float3 world = mul(float4(FogViewPosition(clip, slice == 0u ? 0.5 : sqrt(near_depth * far_depth)), 1.0), fog_scene.m_view).xyz;
      // m_view is a rotation and a translation, so its inverse is the
      // transpose applied to the offset from its translation row.
      const float3 view = mul((float3x3)previous_scene.m_view, world - previous_scene.m_view[3].xyz);
      const float2 fraction = view.xy / (max(view.z, 1.0e-4) * previous_scene.m_projectionParam.xy * FOG_CLIP_SCALE) * 0.5 + 0.5;
      const float coordinate = max(FOG_SLICES * previous_scene.m_fogParam[1].x * log2(max(view.z, 1.0e-4)) + 0.5, 0.0);
      if (view.z > 0.0 && all(fraction >= 0.0) && all(fraction <= 1.0) && coordinate <= FOG_SLICES - 1.0) {
        const float lower = floor(coordinate);
        const float upper = min(lower + 1.0, FOG_SLICES - 1.0);
        // Keep the lookup's footprint inside its tile.
        const float2 in_tile = clamp(fraction, 0.5 / float2(cells), 1.0 - 0.5 / float2(cells));
        const float2 lower_uv = (float2(lower % FOG_TILES.x, floor(lower / FOG_TILES.x)) + in_tile) / FOG_TILES;
        const float2 upper_uv = (float2(upper % FOG_TILES.x, floor(upper / FOG_TILES.x)) + in_tile) / FOG_TILES;
        const float4 least = min(range_before.least, min(range_here.least, range_after.least));
        const float4 greatest = max(range_before.greatest, max(range_here.greatest, range_after.greatest));
        const float sky_least = min(range_before.sky_least, min(range_here.sky_least, range_after.sky_least));
        const float sky_greatest = max(range_before.sky_greatest, max(range_here.sky_greatest, range_after.sky_greatest));
        const float2 previous = lerp(history.SampleLevel(linear_clamp, lower_uv, 0.0), history.SampleLevel(linear_clamp, upper_uv, 0.0), coordinate - lower);
        lit = lerp(clamp(previous.x, least.a, greatest.a), lit, NEW_WEIGHT);
        sky_lit = lerp(clamp(previous.y, sky_least, sky_greatest), sky_lit, NEW_WEIGHT);
        if (local_lights && (fog_flags & FOG_FLAG_LOCAL_HISTORY) != 0u) {
          // Stored exposed as last frame's scene was.
          const float3 previous_source = lerp(local_history.SampleLevel(linear_clamp, lower_uv, 0.0).rgb, local_history.SampleLevel(linear_clamp, upper_uv, 0.0).rgb, coordinate - lower)
                                         * (fog_scene.m_exposure.z / max(previous_scene.m_exposure.z, 1.0e-30));
          local_source = lerp(clamp(previous_source, least.rgb, greatest.rgb), local_source, NEW_WEIGHT);
        }
      }
    }
    if (inside) {
      const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells + cell;
      visibility[texel] = float2(lit, sky_lit);
      if (local_lights) {
        local_light[texel] = float4(local_source, 0.0);
      }
    }
    range_before = range_here;
    range_here = range_after;
  }
}
