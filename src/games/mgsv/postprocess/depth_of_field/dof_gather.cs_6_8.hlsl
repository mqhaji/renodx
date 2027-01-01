// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 3: scatter-as-gather bokeh at half resolution. Each source spreads over
// a circular disc of its own CoC, with Vanilla scatter energy
// 1 / (pi * r^2 * 0.93). Tiles below the smallest-blur dead zone exit early.
Texture2D<float4> far_half : register(t0);
Texture2D<float4> near_half : register(t1);
Texture2D<float2> coc_half : register(t2);
Texture2D<float4> tile_dilated : register(t3);
RWTexture2D<float4> far_blur : register(u0);
RWTexture2D<float4> near_blur : register(u1);
SamplerState linear_clamp : register(s1);

static const float TWO_PI = 6.28318530718;
static const float GOLDEN_ANGLE = 2.39996322973;
static const float SCATTER_AREA_SCALE = 0.93;

float DiscMask(float dist, float radius) {
  return saturate(radius - dist + 0.5);
}

float ScatterWeight(float dist, float radius, float sample_area) {
  const float mask = DiscMask(dist, radius);
  if (mask <= 0.0 || radius <= 0.5) return 0.0;
  return mask * sample_area / max(3.14159265 * radius * radius * SCATTER_AREA_SCALE, 1.0e-4);
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= half_size)) return;

  const int2 tile_coord = int2(id.xy / 8u);
  const float4 tile = tile_dilated.Load(int3(tile_coord, 0));
  if (tile.x <= smallest_blur_px && tile.y <= smallest_blur_px) {
    const int2 max_tile = int2(tile_size) - 1;
    bool neighbor_active = false;
    [unroll] for (int dy = -1; dy <= 1; ++dy) {
      [unroll] for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0) continue;
        const float4 neighbor = tile_dilated.Load(int3(clamp(tile_coord + int2(dx, dy), 0, max_tile), 0));
        if (neighbor.x > smallest_blur_px || neighbor.y > smallest_blur_px) {
          neighbor_active = true;
        }
      }
    }
    // A sharp tile next to blur still writes zeros so the upsample does not
    // read a stale neighbor from the previous scene.
    if (neighbor_active) {
      far_blur[id.xy] = 0.0;
      near_blur[id.xy] = 0.0;
    }
    return;
  }

  const float2 uv = (float2(id.xy) + 0.5) * inv_alloc_half_size;
  const float2 max_uv = (float2(half_size) - 0.5) * inv_alloc_half_size;
  const float spin = frac(dot(float2(id.xy), float2(0.754877666, 0.569840291))) * TWO_PI;

  if (tile.y > smallest_blur_px) {
    // The tile only decides whether this pixel gathers. The local CoC sets the
    // search radius, so a distant background cannot enlarge a foreground disc.
    const float center_coc = coc_half.Load(int3(id.xy, 0)).x;
    const float search = max(center_coc, 1.0);
    const int mip = min(int(pyramid_mips) - 1, max(int(step(3.25, search)), int(floor(log2(search / 3.25)))));
    const float scale = float(1u << mip);
    // Distance is measured from each source mip texel center. A destination-
    // aligned grid gives isolated highlights square shoulders.
    const float2 center = (float2(id.xy) + 0.5) / scale - 0.5;
    const int2 limit = int2((half_size - 1u) >> mip);
    const float radius = sqrt(max(0.25, search * search / (scale * scale) - (mip == 0 ? 1.35 : 0.35)));
    float3 accum = 0.0;
    float cover = 0.0;
    for (int y = int(ceil(center.y - radius - 0.5)); y <= int(floor(center.y + radius + 0.5)); ++y) {
      const float dy = float(y) - center.y;
      const float span = sqrt(max(0.0, (radius + 0.5) * (radius + 0.5) - dy * dy));
      for (int x = int(ceil(center.x - span)); x <= int(floor(center.x + span)); ++x) {
        const int3 coord = int3(clamp(int2(x, y), 0, limit), mip);
        const float4 source = far_half.Load(coord);
        if (source.a <= 0.0) continue;
        const float coc = coc_half.Load(coord).x / scale;
        const float dist = length(float2(x, y) - center);
        const float weight = saturate(min(radius, coc) - dist + 0.5) / (3.14159265 * SCATTER_AREA_SCALE * max(coc * coc, 0.25));
        accum += source.rgb * weight;
        cover += source.a * weight;
      }
    }

    // Larger background discs can still reach a closer surface. Eight taps on
    // an outer ring estimate that light. The ring stops at six times the local
    // search so Full Scatter cannot walk the whole frame.
    if (center_coc > 0.0 && center_coc < 0.5 * max_far_px) {
      const float reach = min(max_far_px * 0.5, search * 6.0);
      if (reach > search) {
        const float ring = lerp(search, reach, 0.6);
        const float area = (reach * reach - search * search) / (8.0 * SCATTER_AREA_SCALE);
        const float ring_mip = min(float(pyramid_mips - 1u), floor(log2(ring)));
        [unroll] for (int i = 0; i < 8; ++i) {
          const float2 dir = float2(cos(i * TWO_PI / 8.0), sin(i * TWO_PI / 8.0));
          const float2 pos = clamp(uv + dir * ring * inv_alloc_half_size, 0.0, max_uv);
          const float sample_coc = coc_half.SampleLevel(linear_clamp, pos, ring_mip).x;
          const float4 value = far_half.SampleLevel(linear_clamp, pos, ring_mip);
          const float weight = area * saturate((sample_coc - search) / max(reach - search, 0.001)) / max(reach * reach, 1.0);
          accum += value.rgb * weight;
          cover += value.a * weight;
        }
      }
    }
    if (cover > 1.0e-5) {
      far_blur[id.xy] = float4(accum / cover, saturate(cover));
    } else {
      far_blur[id.xy] = 0.0;
    }
  } else {
    far_blur[id.xy] = 0.0;
  }

  if (tile.x > smallest_blur_px) {
    // Near search uses the dilated tile maximum so a foreground disc can cover
    // neighboring background pixels. Each tap still uses that sample's own CoC.
    const float search = max(tile.x * 0.5, 1.0);
    const float mip = clamp(log2(max(search / 8.0, 1.0)), 0.0, float(pyramid_mips - 1u));
    const int taps = (int)clamp(search * 3.0, 12.0, 64.0);
    const float sample_area = 3.14159265 * search * search / float(taps + 1);
    float3 accum = 0.0;
    float cover = 0.0;

    const float4 center_near = near_half.Load(int3(id.xy, 0));
    const float center_coc = coc_half.Load(int3(id.xy, 0)).y;
    if (center_near.a > 1.0e-4) {
      const float weight = ScatterWeight(0.0, center_coc, sample_area);
      accum += center_near.rgb * weight;
      cover += center_near.a * weight;
    }

    for (int tap = 0; tap < taps; ++tap) {
      const float radius = sqrt((float(tap) + 0.5) / float(taps)) * search;
      const float angle = float(tap) * GOLDEN_ANGLE + spin;
      float sine;
      float cosine;
      sincos(angle, sine, cosine);
      const float2 sample_uv = clamp(uv + float2(cosine, sine) * radius * inv_alloc_half_size, 0.0, max_uv);
      const float4 sample_near = near_half.SampleLevel(linear_clamp, sample_uv, mip);
      if (sample_near.a > 1.0e-4) {
        const float sample_coc = coc_half.SampleLevel(linear_clamp, sample_uv, mip).y;
        const float weight = ScatterWeight(radius, sample_coc, sample_area);
        if (weight > 0.0) {
          accum += sample_near.rgb * weight;
          cover += sample_near.a * weight;
        }
      }
    }

    if (cover > 1.0e-5) {
      // Combine bilinearly filters premultiplied near color and coverage.
      near_blur[id.xy] = float4(accum / max(cover, 1.0), saturate(cover));
    } else {
      near_blur[id.xy] = 0.0;
    }
  } else {
    near_blur[id.xy] = 0.0;
  }
}
