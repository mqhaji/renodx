// SPDX-License-Identifier: MIT

// One level of the terrain's sun shadow (terrain_shadows.hlsli). A thread
// group sweeps one line along the light's horizontal direction. With c the
// light's climb per texel, the shadow's top at texel i is the highest
// h(k) - (k - i) c over the ground k beyond i toward the light: the maximum
// of g(k) = h(k) - k c over k > i, plus i c. Each thread takes the running
// maximum over a few texels in a row, then the group takes it across threads
// (Hillis-Steele), carrying which texel set it for the distance to the caster.
// The near level's lines start from the whole-map level's top where they end
// toward the light, so ground beyond them still casts.

#define TERRAIN_SHADOW_SWEEP
#include "../../rendering/terrain.hlsli"
#include "./terrain_shadows.hlsli"

cbuffer TerrainSweep : register(b0) {
  uint sweep_level;     // 1: the whole map. 2: around the camera, after level 1.
  uint sweep_mark;      // The view build's mark (rendering/terrain.hpp).
  uint sweep_texels;    // Texels a side, a multiple of the group's threads.
  float sweep_spacing;  // Level 2: world units between texels.
};

// From the sun draw: the start of cPSScene, whose m_view takes view space to
// world space, and cPSLight's first vector, the direction toward the light in
// view space. Matrices take the vector on the left, as the game's shaders do.
cbuffer SunDrawScene : register(b1) {
  float4x4 sun_projection_view;
  float4x4 sun_projection;
  float4x4 sun_view;
};

cbuffer SunDrawLight : register(b2) {
  float4 sun_toward_light;
};

// From a terrain draw: the material's first vector (rendering/terrain.hlsli),
// and the object constants, whose m_localParam[1] is the map's size in x and
// z with its height range in y, and [2] its first corner in x and z with its
// lowest height in y.
cbuffer TerrainDrawMaterial : register(b3) {
  float4 terrain_tiles;
};

cbuffer TerrainDrawObject : register(b4) {
  float4x4 terrain_view_world;
  float4x4 terrain_world;
  float4 terrain_weight_count;
  float4 terrain_local[4];
};

Texture2D<float4> tile_map : register(t0);
Texture2D<float> height_atlas : register(t1);
Texture2D<float2> whole_map_level : register(t2);
Buffer<uint> build_mark : register(t3);
SamplerState linear_clamp : register(s0);
RWTexture2D<float2> level : register(u0);
RWStructuredBuffer<float4> record : register(u1);

static const uint MAX_TEXELS_PER_THREAD = 4u;
groupshared float2 beyond_threads[TERRAIN_SHADOW_SWEEP_THREADS];

// Level 1 covers the map's diagonal around its center, so it holds the map
// in any light direction.
float4 WholeMapLevel(float2 toward_light, uint texels) {
  const float spacing = length(terrain_local[1].xz) / texels;
  const float2 center = terrain_local[2].xz + 0.5 * terrain_local[1].xz;
  return float4(center - (0.5 * texels - 0.5) * spacing * (toward_light + float2(-toward_light.y, toward_light.x)), spacing, texels);
}

[numthreads(TERRAIN_SHADOW_SWEEP_THREADS, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
  const float3 toward_light = normalize(mul(float4(sun_toward_light.xyz, 0.0), sun_view).xyz);
  const float across = length(toward_light.xz);
  const float2 u = toward_light.xz / max(across, 1.0e-6);
  const float2 v = float2(-u.y, u.x);
  TerrainPages pages;
  // The terrain draws of the same view build wrote its mark before this
  // pass; another mark means the build drew no terrain.
  const bool valid = build_mark[0] == sweep_mark && ReadTerrainPages(terrain_tiles, tile_map, height_atlas, pages)
                     && terrain_local[1].y > 0.0 && across > 1.0e-3 && toward_light.y > 0.0;

  float4 grid = WholeMapLevel(u, sweep_texels);
  if (sweep_level == 2u) {
    // Snapped to whole texels along both axes, so the camera's movement does
    // not shift the ground under the texels.
    const float2 camera = mul(float4(0.0, 0.0, 0.0, 1.0), sun_view).xz;
    const float2 center = (round(dot(camera, u) / sweep_spacing) * u + round(dot(camera, v) / sweep_spacing) * v) * sweep_spacing;
    grid = float4(center - (0.5 * sweep_texels - 0.5) * sweep_spacing * (u + v), sweep_spacing, sweep_texels);
  }
  if (group.x == 0u && thread == 0u) {
    if (sweep_level == 1u) {
      record[0] = float4(u, toward_light.y / max(across, 1.0e-6), valid ? 1.0 : 0.0);
      record[2] = 0.0;
    }
    record[sweep_level] = float4(grid.xyz, valid ? grid.w : 0.0);
  }
  if (!valid) return;

  const float climb = grid.z * toward_light.y / across;
  const uint per_thread = sweep_texels / TERRAIN_SHADOW_SWEEP_THREADS;
  const float2 line_start = grid.xy + float(group.x) * grid.z * v;
  const uint2 points = pages.tiles * pages.page;
  const float2 point_spacing = terrain_local[1].xz / float2(points);

  // This thread's texels from the light's side: the maximum of g from each
  // texel on, with the texel that set it. Ground off the map casts nothing.
  float2 from_texel[MAX_TEXELS_PER_THREAD];
  float2 running = float2(TERRAIN_SHADOW_NONE, 0.0);
  [unroll]
  for (int slot = MAX_TEXELS_PER_THREAD - 1; slot >= 0; --slot) {
    if (uint(slot) < per_thread) {
      const uint texel = thread * per_thread + uint(slot);
      const float2 position = (line_start + texel * grid.z * u - terrain_local[2].xz) / point_spacing;
      if (all(position >= 0.0) && all(position <= float2(points - 1u))) {
        const float height = TerrainHeightSmooth(tile_map, height_atlas, pages, position) * terrain_local[1].y + terrain_local[2].y;
        const float reach = height - texel * climb;
        if (reach > running.x) {
          running = float2(reach, texel);
        }
      }
      from_texel[slot] = running;
    }
  }

  // The ground past the line's end toward the light: the whole-map level's
  // top there, as a caster that far along the line.
  float2 past_end = float2(TERRAIN_SHADOW_NONE, 0.0);
  if (sweep_level == 2u) {
    uint whole_texels, unused;
    whole_map_level.GetDimensions(whole_texels, unused);
    const float last = sweep_texels - 1.0;
    const float4 whole = WholeMapLevel(u, whole_texels);
    const float2 texel = TerrainShadowTexel(whole, u, line_start + last * grid.z * u);
    if (all(texel >= 0.0) && all(texel <= whole_texels - 1.0)) {
      const float2 top = SampleTerrainShadow(whole_map_level, linear_clamp, texel, float(whole_texels));
      if (top.x > 0.5 * TERRAIN_SHADOW_NONE) {
        past_end = float2(top.x - last * climb, last + top.y / grid.z);
      }
    }
  }

  // Each thread's maximum over every texel from its first one on.
  beyond_threads[thread] = running;
  GroupMemoryBarrierWithGroupSync();
  [unroll]
  for (uint offset = 1u; offset < TERRAIN_SHADOW_SWEEP_THREADS; offset <<= 1u) {
    const float2 beyond = (thread + offset < TERRAIN_SHADOW_SWEEP_THREADS ? beyond_threads[thread + offset] : float2(TERRAIN_SHADOW_NONE, 0.0));
    GroupMemoryBarrierWithGroupSync();
    if (beyond.x > running.x) {
      running = beyond;
    }
    beyond_threads[thread] = running;
    GroupMemoryBarrierWithGroupSync();
  }
  float2 carried = (thread + 1u < TERRAIN_SHADOW_SWEEP_THREADS ? beyond_threads[thread + 1u] : float2(TERRAIN_SHADOW_NONE, 0.0));
  if (past_end.x > carried.x) {
    carried = past_end;
  }

  [unroll]
  for (uint slot_index = 0u; slot_index < MAX_TEXELS_PER_THREAD; ++slot_index) {
    if (slot_index < per_thread) {
      const uint texel = thread * per_thread + slot_index;
      float2 caster = carried;
      if (slot_index + 1u < per_thread && from_texel[slot_index + 1u].x > caster.x) {
        caster = from_texel[slot_index + 1u];
      }
      level[uint2(texel, group.x)] = (caster.x > 0.5 * TERRAIN_SHADOW_NONE
                                          ? float2(caster.x + texel * climb, (caster.y - texel) * grid.z)
                                          : float2(TERRAIN_SHADOW_NONE, 0.0));
    }
  }
}
