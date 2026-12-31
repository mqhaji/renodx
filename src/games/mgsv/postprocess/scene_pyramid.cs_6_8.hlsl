// SPDX-License-Identifier: MIT

#include "../shared.h"

// Single-pass SM 6.8 linear HDR scene mip pyramid (1/2, 1/4, 1/8, 1/16) built
// from Block 2's full-resolution reconstruction output. Reused by near-field
// optical glare/FFT bloom and upcoming Block 2 post-processing (Depth of Field).
// Applies post-scene exposure once, sanitizes non-finite/negative values, and
// applies a hue-preserving proportional FP16 overflow guard.

cbuffer ScenePyramidConstants : register(b0) {
  uint2 mip0_size;
  uint2 mip1_size;
  uint2 mip2_size;
  uint2 mip3_size;
  float exposure_scale;
  float2 jitter_uv;
  float padding;
}

Texture2D<float4> linear_scene : register(t0);
Texture2D<float4> scene_alpha_input : register(t1);
Texture2D<float4> rain_layer_input : register(t2);
SamplerState point_clamp : register(s0);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> out_mip0 : register(u0);
RWTexture2D<float4> out_mip1 : register(u1);
RWTexture2D<float4> out_mip2 : register(u2);
RWTexture2D<float4> out_mip3 : register(u3);

groupshared float3 gs_v1[64];

float3 SanitizeAndGuardFp16(float3 raw) {
  const float3 clean = all(isfinite(raw)) ? max(0.0f, raw) : 0.0f;
  const float max_channel = max(max(clean.r, max(clean.g, clean.b)), 1.0e-20f);
  return clean * min(1.0f, 65504.0f / max_channel);
}

// Restores true unclipped physical solar radiance strictly on unoccluded
// FP16-clipped sun pixels using sky.hlsli's -beam_headroom stored in alpha.
// Foreground geometry, clouds, the moon, and night scenes remain untouched.
float3 SampleExposedWithHeadroom(float2 uv) {
  const float3 raw_unexposed = linear_scene.SampleLevel(linear_clamp, uv, 0.0f).rgb;
  const float unexposed_max = max(raw_unexposed.r, max(raw_unexposed.g, raw_unexposed.b));
  float headroom = 1.0f;
  [branch] if (unexposed_max > 8000.0f) {
    uint alpha_w = 0u, alpha_h = 0u;
    scene_alpha_input.GetDimensions(alpha_w, alpha_h);
    if (alpha_w > 0u && alpha_h > 0u) {
      const int2 max_coord = int2(alpha_w, alpha_h) - 1;
      const int2 center = int2(floor(saturate(uv + jitter_uv) * float2(alpha_w, alpha_h)));
      float min_alpha = 0.0f;
      [unroll] for (int dy = -1; dy <= 1; ++dy) {
        [unroll] for (int dx = -1; dx <= 1; ++dx) {
          const float a = scene_alpha_input.Load(int3(clamp(center + int2(dx, dy), int2(0, 0), max_coord), 0)).a;
          if (isfinite(a)) {
            min_alpha = min(min_alpha, a);
          }
        }
      }
      if (min_alpha < -1.0f) {
        headroom = lerp(1.0f, -min_alpha, smoothstep(8000.0f, 36000.0f, unexposed_max));
      }
    }
  }
  float3 exposed = SanitizeAndGuardFp16(raw_unexposed * (exposure_scale * headroom));
  uint rain_w = 0u, rain_h = 0u;
  rain_layer_input.GetDimensions(rain_w, rain_h);
  if (rain_w > 0u && rain_h > 0u) {
    const float3 rain_encoded = rain_layer_input.SampleLevel(linear_clamp, uv + jitter_uv, 0.0f).rgb;
    if (all(isfinite(rain_encoded)) && any(rain_encoded > 1.0e-6f)) {
      exposed = SanitizeAndGuardFp16(renodx::color::srgb::Decode(renodx::color::srgb::Encode(exposed) + max(0.0f, rain_encoded)));
    }
  }
  return exposed;
}

[numthreads(64, 1, 1)] void main(
    uint3 group_id : SV_GroupID,
    uint3 thread_id : SV_GroupThreadID) {
  const uint group_index = thread_id.x;
  const uint2 tid = uint2(group_index & 7u, group_index >> 3u);
  const uint2 p1 = group_id.xy * 8u + tid;
  const uint2 p0_base = p1 * 2u;
  const float2 inv_mip0 = rcp(float2(mip0_size));

  const float3 v00 = SampleExposedWithHeadroom((float2(p0_base + uint2(0u, 0u)) + 0.5f) * inv_mip0);
  const float3 v10 = SampleExposedWithHeadroom((float2(p0_base + uint2(1u, 0u)) + 0.5f) * inv_mip0);
  const float3 v01 = SampleExposedWithHeadroom((float2(p0_base + uint2(0u, 1u)) + 0.5f) * inv_mip0);
  const float3 v11 = SampleExposedWithHeadroom((float2(p0_base + uint2(1u, 1u)) + 0.5f) * inv_mip0);

  if (all(p0_base + uint2(0u, 0u) < mip0_size)) out_mip0[p0_base + uint2(0u, 0u)] = float4(v00, 1.0f);
  if (all(p0_base + uint2(1u, 0u) < mip0_size)) out_mip0[p0_base + uint2(1u, 0u)] = float4(v10, 1.0f);
  if (all(p0_base + uint2(0u, 1u) < mip0_size)) out_mip0[p0_base + uint2(0u, 1u)] = float4(v01, 1.0f);
  if (all(p0_base + uint2(1u, 1u) < mip0_size)) out_mip0[p0_base + uint2(1u, 1u)] = float4(v11, 1.0f);

  const float3 v1 = 0.25f * (v00 + v10 + v01 + v11);
  if (all(p1 < mip1_size)) out_mip1[p1] = float4(v1, 1.0f);

  [branch] if (WaveGetLaneCount() >= 32u) {
    const uint lane = WaveGetLaneIndex();
    const float3 h2 = 0.5f * (v1 + WaveReadLaneAt(v1, lane ^ 1u));
    const float3 v2 = 0.5f * (h2 + WaveReadLaneAt(h2, lane ^ 8u));
    if (((tid.x | tid.y) & 1u) == 0u && all((p1 >> 1u) < mip2_size)) {
      out_mip2[p1 >> 1u] = float4(v2, 1.0f);
    }

    const float3 h3 = 0.5f * (v2 + WaveReadLaneAt(v2, lane ^ 2u));
    const float3 v3 = 0.5f * (h3 + WaveReadLaneAt(h3, lane ^ 16u));
    if (((tid.x | tid.y) & 3u) == 0u && all((p1 >> 2u) < mip3_size)) {
      out_mip3[p1 >> 2u] = float4(v3, 1.0f);
    }
    return;
  }

  gs_v1[group_index] = v1;
  GroupMemoryBarrierWithGroupSync();
  if (((tid.x | tid.y) & 1u) == 0u) {
    const float3 v2 = 0.25f * (gs_v1[group_index]
                               + gs_v1[group_index + 1u]
                               + gs_v1[group_index + 8u]
                               + gs_v1[group_index + 9u]);
    gs_v1[group_index] = v2;
    if (all((p1 >> 1u) < mip2_size)) out_mip2[p1 >> 1u] = float4(v2, 1.0f);
  }
  GroupMemoryBarrierWithGroupSync();
  if (((tid.x | tid.y) & 3u) == 0u && all((p1 >> 2u) < mip3_size)) {
    const float3 v3 = 0.25f * (gs_v1[group_index]
                               + gs_v1[group_index + 2u]
                               + gs_v1[group_index + 16u]
                               + gs_v1[group_index + 18u]);
    out_mip3[p1 >> 2u] = float4(v3, 1.0f);
  }
}
