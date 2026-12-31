// SPDX-License-Identifier: MIT

// D3D12 SM 6.8 spatio-temporal filter for half-resolution near-field
// volumetric scattering (fog_near_march.cs_5_0.hlsl). Runs inside Block 1's
// existing D3D12 submission so there are zero extra API round trips.
// Reprojects history using Block 1's camera reprojection + object motion,
// rejects depth disocclusions, clamps to the 3x3 depth-weighted neighborhood
// variance, and outputs a clean bilaterally filtered RGBA16F result.

#include "../../rendering/motion.hlsli"

cbuffer ReprojectionConstants : register(b0) {
  row_major float4x4 current_to_previous_clip;
  float2 current_jitter_uv;
  float2 previous_jitter_uv;
  float velocity_projection_jitter_scale;
  uint history_usable;
  uint previous_camera_known;
  uint padding;
  float4 previous_to_current_view[3];
}

cbuffer NearFieldConstants : register(b1) {
  uint width;
  uint height;
  uint history_valid;
  float exposure_ratio;
}

Texture2D<float4> raw_inscatter : register(t0);
Texture2D<float4> raw_depth : register(t1);
Texture2D<float4> history_prev : register(t2);
Texture2D<float2> prev_depth : register(t3);
Texture2D<float4> engine_motion : register(t4);

SamplerState point_clamp : register(s0);
SamplerState linear_clamp : register(s1);

RWTexture2D<float4> history_next : register(u0);
RWTexture2D<float2> prev_depth_next : register(u1);
RWTexture2D<float4> resolved_out : register(u2);

groupshared float4 g_color[100];
groupshared float g_depth[100];
groupshared float g_raw_ndc[100];
groupshared float g_reproj_z[100];

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint thread_index : SV_GroupIndex) {
  const int2 size = int2(width, height);
  const int2 block = int2(group.xy * 8u);
  const int2 pixel = block + int2(thread.xy);
  const bool inside = all(pixel < size);
  const int2 clamped = clamp(pixel, int2(0, 0), size - 1);

  for (uint i = thread_index; i < 100u; i += 64u) {
    const int2 sp = clamp(block + int2(i % 10u, i / 10u) - 1, int2(0, 0), size - 1);
    const float4 c = raw_inscatter.Load(int3(sp, 0));
    const float3 d = raw_depth.Load(int3(sp, 0)).xyz;
    g_color[i] = all(isfinite(c)) ? c : float4(0.0, 0.0, 0.0, 1.0);
    g_depth[i] = max(d.x, 0.01);
    g_raw_ndc[i] = clamp(d.y, 0.0, 1.0);
    g_reproj_z[i] = max(d.z, 0.01);
  }
  GroupMemoryBarrierWithGroupSync();
  if (!inside) return;

  const uint center_idx = (thread.y + 1u) * 10u + thread.x + 1u;
  const float4 curr = g_color[center_idx];
  const float curr_z = g_depth[center_idx];
  const float curr_ndc = g_raw_ndc[center_idx];
  const float curr_reproj_z = g_reproj_z[center_idx];

  // Depth-weighted 3x3 neighborhood mean and std-dev (variance clamp) + bilateral spatial filter.
  float4 mean = 0.0;
  float4 m2 = 0.0;
  float4 bilateral = 0.0;
  float w_sum = 0.0;
  float b_sum = 0.0;
  [unroll]
  for (int dy = -1; dy <= 1; ++dy) {
    [unroll]
    for (int dx = -1; dx <= 1; ++dx) {
      const uint idx = uint((int(thread.y) + 1 + dy) * 10 + (int(thread.x) + 1 + dx));
      const float4 nc = g_color[idx];
      const float nz = g_depth[idx];
      const float dw = exp(-abs(nz - curr_z) / max(0.06 * curr_z, 0.25));
      const float sw = (dx == 0 && dy == 0) ? 1.0 : ((dx == 0 || dy == 0) ? 0.65 : 0.40);
      const float w = dw;
      const float bw = dw * sw;
      mean += nc * w;
      m2 += (nc * nc) * w;
      bilateral += nc * bw;
      w_sum += w;
      b_sum += bw;
    }
  }
  mean /= max(w_sum, 1.0e-5);
  m2 /= max(w_sum, 1.0e-5);
  const float4 sigma = sqrt(max(m2 - mean * mean, 0.0));
  const float4 lo = max(mean - 1.5 * sigma, float4(0.0, 0.0, 0.0, 0.0));
  const float4 hi = min(mean + 1.5 * sigma, float4(65504.0, 65504.0, 65504.0, 1.0));
  const float4 spatial = bilateral / max(b_sum, 1.0e-5);

  float4 filtered = spatial;
  if (history_valid != 0u && history_usable != 0u) {
    const float2 uv = (float2(clamped) + 0.5) / float2(size);
    float2 prev_uv = 0.0;
    float expected_prev_reproj_z = curr_reproj_z;
    float expected_prev_end_z = curr_z;
    bool reproj_valid = false;
    uint mw = 0u, mh = 0u;
    engine_motion.GetDimensions(mw, mh);
    const float4 obj_mv = (mw > 0u && mh > 0u) ? engine_motion.SampleLevel(point_clamp, uv, 0.0) : float4(0.0, 0.0, 0.0, 0.0);
    if (mw > 0u && mh > 0u && obj_mv.r > 0.5) {
      const float2 velocity = MotionPixels(obj_mv) / float2(mw, mh) - current_jitter_uv * velocity_projection_jitter_scale;
      prev_uv = (uv - current_jitter_uv) - velocity + previous_jitter_uv;
      reproj_valid = all(isfinite(prev_uv));
    } else {
      const float2 clip_curr = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - current_jitter_uv * float2(2.0, -2.0);
      const float4 prev_clip_h = mul(current_to_previous_clip, float4(clip_curr, curr_ndc, 1.0));
      if (prev_clip_h.w > 1.0e-5) {
        const float2 pclip = prev_clip_h.xy / prev_clip_h.w;
        prev_uv = float2(pclip.x * 0.5 + 0.5, 0.5 - pclip.y * 0.5) + previous_jitter_uv;
        const float delta_z = curr_reproj_z * (prev_clip_h.w - 1.0);
        expected_prev_reproj_z = max(curr_reproj_z + delta_z, 0.01);
        expected_prev_end_z = max(curr_z + delta_z, 0.01);
        reproj_valid = all(isfinite(prev_uv));
      }
    }
    if (reproj_valid && all(prev_uv >= 0.0) && all(prev_uv <= 1.0)) {
      const float2 pz = prev_depth.SampleLevel(linear_clamp, prev_uv, 0.0);
      const float end_diff = min(abs(pz.x - curr_z), abs(pz.x - expected_prev_end_z));
      const float w_end = exp(-end_diff / max(0.08 * curr_z, 0.35));
      const float w_reproj = exp(-abs(pz.y - expected_prev_reproj_z) / max(0.12 * expected_prev_reproj_z, 0.50));
      const float w_depth = min(w_end, w_reproj);
      if (w_depth > 0.05) {
        float4 hist = history_prev.SampleLevel(linear_clamp, prev_uv, 0.0);
        if (all(isfinite(hist))) {
          hist.rgb *= exposure_ratio;
          const float4 clamped_hist = clamp(hist, lo, hi);
          const float alpha = lerp(0.14, 0.48, 1.0 - w_depth);
          filtered = lerp(clamped_hist, spatial, alpha);
        }
      }
    }
  }

  filtered = float4(clamp(filtered.rgb, 0.0, 65504.0), saturate(filtered.a));
  history_next[clamped] = filtered;
  prev_depth_next[clamped] = float2(curr_z, curr_reproj_z);
  resolved_out[clamped] = filtered;
}
