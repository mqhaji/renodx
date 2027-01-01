// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 3: trilinear mip-matched, R2-rotated concentric disc gather at half
// resolution for premultiplied far and near bokeh layers. Tiles below the
// smallest-blur dead zone exit immediately with zero taps and zero writes.
Texture2D<float4> far_half : register(t0);
Texture2D<float4> near_half : register(t1);
Texture2D<float2> coc_half : register(t2);
Texture2D<float4> tile_dilated : register(t3);
RWTexture2D<float4> far_blur : register(u0);
RWTexture2D<float4> near_blur : register(u1);
SamplerState linear_clamp : register(s1);

static const float TWO_PI = 6.28318530718;

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= half_size)) return;

  const int2 tile_coord = int2(id.xy / 8u);
  const float4 tile = tile_dilated.Load(int3(tile_coord, 0));
  if (tile.x <= smallest_blur_px && tile.y <= smallest_blur_px) {
    // Clear the 1-tile border around active tiles so Pass 4's half-texel tent
    // never samples stale values from an earlier frame.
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
  // R2 quasi-random per-pixel rotation so large discs never lock to screen axes.
  const float spin = frac(dot(float2(id.xy), float2(0.754877666, 0.569840291))) * TWO_PI;

  // Far layer (behind focus): gather using center far CoC radius.
  if (tile.y > smallest_blur_px) {
    const float4 center_far = far_half.Load(int3(id.xy, 0));
    const float center_coc = coc_half.Load(int3(id.xy, 0)).x;
    const float center_mask = ComputeBlurMask(center_coc * 2.0);
    if (center_mask <= 0.0 || center_far.a <= 1.0e-5) {
      far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    } else {
      const float radius = center_coc * BOKEH_RADIUS_SCALE;
      const float mip_f = clamp(log2(max(radius / 5.0, 1.0)), 0.0, 4.0);
      const float mip_texel = exp2(mip_f);
      const int rings = (radius <= 2.5) ? 3 : ((radius > 90.0) ? 5 : 4);
      const float center_w = rcp(max(radius * radius, 1.0));
      float3 accum = center_far.rgb * center_w;
      float weight_sum = center_far.a * center_w;

      for (int ring = 1; ring <= rings; ++ring) {
        const float ring_frac = float(ring) / float(rings);
        const float ring_dist = radius * ring_frac;
        const int ring_taps = 6 * ring;
        const float phase = float(ring) * 0.5235987756 + spin;
        for (int tap = 0; tap < ring_taps; ++tap) {
          const float angle = (TWO_PI * float(tap) / float(ring_taps)) + phase;
          float s;
          float c;
          sincos(angle, s, c);
          const float2 sample_uv = clamp(uv + float2(c, s) * ring_dist * inv_alloc_half_size, float2(0.0, 0.0), max_uv);
          const float4 sample_far = far_half.SampleLevel(linear_clamp, sample_uv, mip_f);
          if (sample_far.a > 1.0e-4) {
            const float sample_coc = coc_half.SampleLevel(linear_clamp, sample_uv, mip_f).x;
            const float sample_r = sample_coc * BOKEH_RADIUS_SCALE;
            const float disc = smoothstep(ring_dist - 0.5 * mip_texel, ring_dist + 0.25 * mip_texel, sample_r);
            const float coc_ratio = min(sample_r, radius) / max(max(sample_r, radius), 1.0e-4);
            const float depth_match = smoothstep(0.55, 0.85, coc_ratio);
            const float reach = disc * depth_match;
            if (reach > 0.0) {
              const float max_r = max(sample_r, radius);
              const float w = reach * rcp(max(max_r * max_r, 1.0));
              accum += sample_far.rgb * w;
              weight_sum += sample_far.a * w;
            }
          }
        }
      }

      far_blur[id.xy] = float4(accum / max(weight_sum, 1.0e-5), center_coc);
    }
  } else {
    far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
  }

  // Near layer (foreground): gather using dilated tile near radius from the
  // matched mip so large foreground bokeh fills cleanly without ringing.
  if (tile.x > smallest_blur_px) {
    const float gather_radius = (tile.x * 0.5) * BOKEH_RADIUS_SCALE;
    const float mip_f = clamp(log2(max(gather_radius / 5.0, 1.0)), 0.0, 4.0);
    const float mip_texel = exp2(mip_f);
    const int rings = (gather_radius <= 2.5) ? 3 : ((gather_radius > 90.0) ? 5 : 4);
    const float4 center_near = near_half.Load(int3(id.xy, 0));
    const float center_coc = coc_half.Load(int3(id.xy, 0)).y;
    const float center_mask = ComputeBlurMask(center_coc * 2.0);

    float3 accum = 0.0;
    float weight_sum = 0.0;
    float reach_sum = 0.0;
    int tap_count = 1;

    if (center_near.a > 1.0e-4 && center_mask > 0.0) {
      const float cw = rcp(max(gather_radius * gather_radius, 1.0));
      accum = center_near.rgb * cw;
      weight_sum = center_near.a * cw;
      reach_sum = center_near.a;
    }

    for (int ring = 1; ring <= rings; ++ring) {
      const float ring_frac = float(ring) / float(rings);
      const float ring_dist = gather_radius * ring_frac;
      const int ring_taps = 6 * ring;
      const float phase = float(ring) * 0.5235987756 + spin;
      for (int tap = 0; tap < ring_taps; ++tap) {
        const float angle = (TWO_PI * float(tap) / float(ring_taps)) + phase;
        float s;
        float c;
        sincos(angle, s, c);
        const float2 sample_uv = clamp(uv + float2(c, s) * ring_dist * inv_alloc_half_size, float2(0.0, 0.0), max_uv);
        const float4 sample_near = near_half.SampleLevel(linear_clamp, sample_uv, mip_f);
        ++tap_count;
        if (sample_near.a > 1.0e-4) {
          const float sample_coc = coc_half.SampleLevel(linear_clamp, sample_uv, mip_f).y;
          const float sample_r = sample_coc * BOKEH_RADIUS_SCALE;
          const float disc = smoothstep(ring_dist - 0.5 * mip_texel, ring_dist + 0.25 * mip_texel, sample_r);
          if (disc > 0.0) {
            const float w = disc * rcp(max(sample_r * sample_r, 1.0));
            accum += sample_near.rgb * w;
            weight_sum += sample_near.a * w;
            const float area_scale = min((gather_radius * gather_radius) * rcp(max(sample_r * sample_r, 1.0)), 8.0);
            reach_sum += disc * sample_near.a * area_scale;
          }
        }
      }
    }

    const float cover = max(saturate((reach_sum / float(tap_count)) * 1.15), center_mask * center_near.a);
    if (weight_sum > 1.0e-5 && cover > 1.0e-5) {
      near_blur[id.xy] = float4((accum / weight_sum) * cover, cover);
    } else {
      near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
  } else {
    near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
  }
}
