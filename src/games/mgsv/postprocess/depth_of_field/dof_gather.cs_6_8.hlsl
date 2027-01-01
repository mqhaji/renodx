// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 3: scatter-as-gather bokeh at half resolution. Each source pixel spreads
// its color over a circular disc of its own CoC, with Vanilla scatter energy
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

float3 StraightColor(float4 sample_value) {
  return sample_value.rgb / max(sample_value.a, 1.0e-4);
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= half_size)) return;

  const int2 tile_coord = int2(id.xy / 8u);
  const float4 tile = tile_dilated.Load(int3(tile_coord, 0));
  if (tile.x <= smallest_blur_px && tile.y <= smallest_blur_px) {
    const int2 max_tile = int2(tile_size) - 1;
    bool near_active_tile = false;
    [unroll] for (int dy = -1; dy <= 1; ++dy) {
      [unroll] for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0) continue;
        const float4 n = tile_dilated.Load(int3(clamp(tile_coord + int2(dx, dy), 0, max_tile), 0));
        if (n.x > smallest_blur_px || n.y > smallest_blur_px) {
          near_active_tile = true;
        }
      }
    }
    if (near_active_tile) {
      far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
      near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
    return;
  }

  const float2 uv = (float2(id.xy) + 0.5) * inv_alloc_half_size;
  const float2 max_uv = (float2(half_size) - 0.5) * inv_alloc_half_size;
  const float spin = frac(dot(float2(id.xy), float2(0.754877666, 0.569840291))) * TWO_PI;

  if (tile.y > smallest_blur_px) {
    const float search = max(tile.y * 0.5, 1.0);
    const float mip_f = clamp(log2(max(search / 8.0, 1.0)), 0.0, 4.0);
    const int taps = (int)clamp(search * 3.0, 12.0, 64.0);
    const float sample_area = 3.14159265 * search * search / float(taps + 1);
    float3 accum = 0.0;
    float cover = 0.0;

    const float4 center_far = far_half.Load(int3(id.xy, 0));
    const float center_coc = coc_half.Load(int3(id.xy, 0)).x;
    if (center_far.a > 1.0e-4) {
      const float w = ScatterWeight(0.0, center_coc, sample_area);
      accum += StraightColor(center_far) * w;
      cover += w;
    }

    for (int tap = 0; tap < taps; ++tap) {
      const float radius = sqrt((float(tap) + 0.5) / float(taps)) * search;
      const float angle = float(tap) * GOLDEN_ANGLE + spin;
      float s;
      float c;
      sincos(angle, s, c);
      const float2 sample_uv = clamp(uv + float2(c, s) * radius * inv_alloc_half_size, float2(0.0, 0.0), max_uv);
      const float4 sample_far = far_half.SampleLevel(linear_clamp, sample_uv, mip_f);
      if (sample_far.a > 1.0e-4) {
        const float sample_coc = coc_half.SampleLevel(linear_clamp, sample_uv, mip_f).x;
        const float w = ScatterWeight(radius, sample_coc, sample_area);
        if (w > 0.0) {
          accum += StraightColor(sample_far) * w;
          cover += w;
        }
      }
    }

    if (cover > 1.0e-5) {
      far_blur[id.xy] = float4(accum / cover, saturate(cover));
    } else {
      far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
  } else {
    far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
  }

  if (tile.x > smallest_blur_px) {
    const float search = max(tile.x * 0.5, 1.0);
    const float mip_f = clamp(log2(max(search / 8.0, 1.0)), 0.0, 4.0);
    const int taps = (int)clamp(search * 3.0, 12.0, 64.0);
    const float sample_area = 3.14159265 * search * search / float(taps + 1);
    float3 accum = 0.0;
    float cover = 0.0;

    const float4 center_near = near_half.Load(int3(id.xy, 0));
    const float center_coc = coc_half.Load(int3(id.xy, 0)).y;
    if (center_near.a > 1.0e-4) {
      const float w = ScatterWeight(0.0, center_coc, sample_area);
      accum += StraightColor(center_near) * w;
      cover += w;
    }

    for (int tap = 0; tap < taps; ++tap) {
      const float radius = sqrt((float(tap) + 0.5) / float(taps)) * search;
      const float angle = float(tap) * GOLDEN_ANGLE + spin;
      float s;
      float c;
      sincos(angle, s, c);
      const float2 sample_uv = clamp(uv + float2(c, s) * radius * inv_alloc_half_size, float2(0.0, 0.0), max_uv);
      const float4 sample_near = near_half.SampleLevel(linear_clamp, sample_uv, mip_f);
      if (sample_near.a > 1.0e-4) {
        const float sample_coc = coc_half.SampleLevel(linear_clamp, sample_uv, mip_f).y;
        const float w = ScatterWeight(radius, sample_coc, sample_area);
        if (w > 0.0) {
          accum += StraightColor(sample_near) * w;
          cover += w;
        }
      }
    }

    if (cover > 1.0e-5) {
      near_blur[id.xy] = float4(accum / cover, saturate(cover));
    } else {
      near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
  } else {
    near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
  }
}
