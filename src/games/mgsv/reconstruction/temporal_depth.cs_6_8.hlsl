// SPDX-License-Identifier: MIT

// Temporal unjittered output-size depth, run inside Block 2's D3D12 submission
// using the shared render-size depth and unjittered motion already on D3D12.
// Flat regions take the nearest unjittered current-frame render sample; at
// depth edges, valid previous output-size depth selects the closest matching
// current-frame sample from the 3x3 render neighborhood so silhouettes stay
// crisp with zero Z-lag or mid-air blending.

cbuffer TemporalDepthConstants : register(b0) {
  uint2 render_size;
  uint2 output_size;
  float2 current_jitter_uv;
  uint history_valid;
  uint temporal_depth_padding;
}

Texture2D<float> current_depth : register(t0);
Texture2D<float2> motion_vectors : register(t1);
Texture2D<float2> previous_depth_history : register(t2);
RWTexture2D<float> output_depth : register(u0);
RWTexture2D<float2> output_depth_history : register(u1);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= output_size)) return;

  const float2 inv_render = rcp(float2(render_size));
  const float2 inv_output = rcp(float2(output_size));
  const float2 out_center = float2(id.xy) + 0.5f;
  const float2 output_uv = out_center * inv_output;
  const float2 render_pos = (output_uv + current_jitter_uv) * float2(render_size);
  const int2 max_render = int2(render_size) - 1;
  const int2 center_px = clamp(int2(floor(render_pos)), 0, max_render);

  float depths[9];
  float d_min = 3.4e38f;
  float d_max = -1.0f;
  int2 fg_px = center_px;
  float cur_depth = 0.0f;
  float cur_dist_sq = 3.4e38f;

  [unroll] for (int dy = -1; dy <= 1; ++dy) {
    [unroll] for (int dx = -1; dx <= 1; ++dx) {
      const int idx = (dy + 1) * 3 + (dx + 1);
      const int2 px = clamp(center_px + int2(dx, dy), 0, max_render);
      const float loaded = current_depth.Load(int3(px, 0));
      const float d = isfinite(loaded) ? loaded : 0.0f;
      depths[idx] = d;
      d_min = min(d_min, d);
      if (d > d_max) {
        d_max = d;
        fg_px = px;
      }
      const float2 sample_out_pos = ((float2(px) + 0.5f) * inv_render - current_jitter_uv) * float2(output_size);
      const float2 delta = sample_out_pos - out_center;
      const float dist_sq = dot(delta, delta);
      if (dist_sq < cur_dist_sq) {
        cur_dist_sq = dist_sq;
        cur_depth = d;
      }
    }
  }
  const float cur_dist = sqrt(cur_dist_sq);

  float chosen_depth = cur_depth;
  float chosen_error = cur_dist;
  const bool is_edge = (history_valid != 0u) && ((d_max - d_min) > d_max * 0.02f + 1.0e-6f);

  // Skip motion-vector and history fetches completely for flat-depth waves.
  if (WaveActiveAnyTrue(is_edge)) {
    if (is_edge) {
      // Reproject along the foreground surface (largest reverse-Z depth) so
      // silhouettes follow the occluder instead of background motion.
      const float2 mv = motion_vectors.Load(int3(fg_px, 0));
      const float2 prev_uv = output_uv + mv;
      if (all(prev_uv >= 0.0f) && all(prev_uv < 1.0f)) {
        const float2 prev_pos = prev_uv * float2(output_size);
        const int2 prev_px = clamp(int2(floor(prev_pos)), 0, int2(output_size) - 1);
        const float2 prev_sample = previous_depth_history.Load(int3(prev_px, 0));
        const float reproj_offset = length((float2(prev_px) + 0.5f) - prev_pos);
        const float motion_px = length(mv * float2(output_size));
        const float prev_error = prev_sample.y + 0.03f + 0.5f * reproj_offset + 0.25f * min(motion_px, 2.0f);

        float best_depth = cur_depth;
        float best_diff = 3.4e38f;
        [unroll] for (int i = 0; i < 9; ++i) {
          const float diff = abs(depths[i] - prev_sample.x);
          if (diff < best_diff) {
            best_diff = diff;
            best_depth = depths[i];
          }
        }
        if (best_diff <= max(prev_sample.x, best_depth) * 0.15f + 1.0e-5f && prev_error < cur_dist) {
          chosen_depth = best_depth;
          chosen_error = prev_error;
        }
      }
    }
  }

  output_depth[id.xy] = chosen_depth;
  output_depth_history[id.xy] = float2(chosen_depth, min(chosen_error, 4.0f));
}
