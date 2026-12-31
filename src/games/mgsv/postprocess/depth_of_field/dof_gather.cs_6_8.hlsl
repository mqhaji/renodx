// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 3: deterministic concentric disc gather at half resolution for far and
// near bokeh layers. Tiles below the smallest-blur dead zone exit immediately
// with zero taps and zero writes.
Texture2D<float4> far_half : register(t0);
Texture2D<float4> near_half : register(t1);
Texture2D<float4> tile_dilated : register(t2);
RWTexture2D<float4> far_blur : register(u0);
RWTexture2D<float4> near_blur : register(u1);
SamplerState point_clamp : register(s0);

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

  const float2 uv = (float2(id.xy) + 0.5) * inv_half_size;

  // Far layer (behind focus): gather using center far CoC radius.
  if (tile.y > smallest_blur_px) {
    const float4 center = far_half.Load(int3(id.xy, 0));
    const float center_mask = ComputeBlurMask(center.a * 2.0);
    if (center_mask <= 0.0) {
      far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    } else {
      const float radius = center.a * BOKEH_RADIUS_SCALE;
      const int rings = (radius <= 3.5) ? 3 : ((radius <= 10.0) ? 4 : 5);
      const float center_w = center_mask * rcp(max(radius * radius, 1.0));
      float3 accum = center.rgb * center_w;
      float weight_sum = center_w;

      for (int ring = 1; ring <= rings; ++ring) {
        const float ring_frac = float(ring) / float(rings);
        const float ring_dist = radius * ring_frac;
        const int ring_taps = 6 * ring;
        const float phase = float(ring) * 0.5235987756;
        for (int tap = 0; tap < ring_taps; ++tap) {
          const float angle = (TWO_PI * float(tap) / float(ring_taps)) + phase;
          float s;
          float c;
          sincos(angle, s, c);
          const float2 offset = float2(c, s) * ring_dist * inv_half_size;
          const float4 sample_val = far_half.SampleLevel(point_clamp, uv + offset, 0.0);
          const float sample_mask = ComputeBlurMask(sample_val.a * 2.0);
          if (sample_mask > 0.0) {
            const float sample_r = sample_val.a * BOKEH_RADIUS_SCALE;
            const float disc = smoothstep(ring_dist - 0.5, ring_dist + 0.25, sample_r);
            const float coc_ratio = min(sample_r, radius) / max(max(sample_r, radius), 1.0e-4);
            const float depth_match = smoothstep(0.55, 0.85, coc_ratio);
            const float reach = disc * sample_mask * depth_match;
            if (reach > 0.0) {
              const float max_r = max(sample_r, radius);
              const float w = reach * rcp(max(max_r * max_r, 1.0));
              accum += sample_val.rgb * w;
              weight_sum += w;
            }
          }
        }
      }

      far_blur[id.xy] = float4(accum / max(weight_sum, 1.0e-5), center.a);
    }
  } else {
    far_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
  }

  // Near layer (foreground): gather using dilated tile near radius so bokeh
  // bleeds smoothly over sharp backgrounds without leaking sub-dead-zone CoC.
  if (tile.x > smallest_blur_px) {
    const float gather_radius = (tile.x * 0.5) * BOKEH_RADIUS_SCALE;
    const int rings = (gather_radius <= 3.5) ? 3 : ((gather_radius <= 10.0) ? 4 : 5);
    const float4 center = near_half.Load(int3(id.xy, 0));
    const float center_mask = ComputeBlurMask(center.a * 2.0);

    float3 accum = 0.0;
    float weight_sum = 0.0;
    float reach_sum = 0.0;
    int tap_count = 0;

    if (center_mask > 0.0) {
      const float center_r = center.a * BOKEH_RADIUS_SCALE;
      const float cw = center_mask * rcp(max(center_r * center_r, 1.0));
      accum = center.rgb * cw;
      weight_sum = cw;
    }

    for (int ring = 1; ring <= rings; ++ring) {
      const float ring_frac = float(ring) / float(rings);
      const float ring_dist = gather_radius * ring_frac;
      const int ring_taps = 6 * ring;
      const float phase = float(ring) * 0.5235987756;
      for (int tap = 0; tap < ring_taps; ++tap) {
        const float angle = (TWO_PI * float(tap) / float(ring_taps)) + phase;
        float s;
        float c;
        sincos(angle, s, c);
        const float2 offset = float2(c, s) * ring_dist * inv_half_size;
        const float4 sample_val = near_half.SampleLevel(point_clamp, uv + offset, 0.0);
        ++tap_count;
        const float sample_mask = ComputeBlurMask(sample_val.a * 2.0);
        if (sample_mask > 0.0) {
          const float sample_r = sample_val.a * BOKEH_RADIUS_SCALE;
          const float disc = smoothstep(ring_dist - 0.5, ring_dist + 0.25, sample_r);
          const float reach = disc * sample_mask;
          if (reach > 0.0) {
            const float w = reach * rcp(max(sample_r * sample_r, 1.0));
            accum += sample_val.rgb * w;
            weight_sum += w;
            reach_sum += reach;
          }
        }
      }
    }

    const float cover = max(saturate((reach_sum / max(float(tap_count), 1.0)) * 1.15), center_mask);
    if (weight_sum > 1.0e-5 && cover > 1.0e-5) {
      const float3 near_rgb = accum / weight_sum;
      near_blur[id.xy] = float4(near_rgb * cover, cover);
    } else {
      near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
  } else {
    near_blur[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
  }
}
