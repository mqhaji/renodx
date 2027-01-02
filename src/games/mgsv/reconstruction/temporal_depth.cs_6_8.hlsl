// SPDX-License-Identifier: MIT

// Temporal unjittered output-size depth, run inside Block 2's D3D12 submission
// using the shared render-size depth and unjittered motion already on D3D12.
// History packs each output pixel's quantized 2D sub-pixel sample offset
// (signed 11-bit Q2.8 x/y), an 8-bit motion staleness penalty, and a 2-bit
// outer-ring confirmation counter (capped at 3 confirmations with gradual
// per-frame recovery on local 3x3 matches) in history.y, keeping positional
// reprojection separate from confidence. Clean static pixels with zero penalty
// use a 1-tap lookup with deterministic secondary ordering for equal-radius
// ties (refreshing identical repeating offsets) without accumulating motion
// penalty while confirmed in the local 3x3 render neighborhood. Moving pixels
// advect the 2x2 foreground-motion neighborhood within the pixel's 0.5 px
// inscribed disc under an unclamped 1.25x motion penalty. A motion-gated
// outer 5x5 confirmation ring is capped at 3 confirmations so unconfirmed
// disocclusions expire quickly rather than persisting.

cbuffer TemporalDepthConstants : register(b0) {
  uint2 render_size;
  uint2 output_size;
  float2 current_jitter_uv;
  uint history_valid;
  uint temporal_depth_padding;
}

Texture2D<float> current_depth : register(t0);
Texture2D<float2> motion_vectors : register(t1);
Texture2D<uint2> previous_depth_history : register(t2);
RWTexture2D<float> output_depth : register(u0);
RWTexture2D<uint2> output_depth_history : register(u1);

static const float OFFSET_PACK_SCALE = 256.0f;
static const float OFFSET_UNPACK_SCALE = 1.0f / 256.0f;
static const float PENALTY_PACK_SCALE = 64.0f;
static const float PENALTY_UNPACK_SCALE = 1.0f / 64.0f;
static const uint MAX_RING_COUNT = 3u;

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
  float2 cur_offset = 4.0f;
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
        cur_offset = delta;
      }
    }
  }

  // Quantize the current sample offset identically to history storage so
  // repeating Halton phases on a static edge compare equal and refresh cleanly.
  const int2 cur_q = clamp(int2(round(cur_offset * OFFSET_PACK_SCALE)), -1023, 1023);
  const float2 cur_offset_q = float2(cur_q) * OFFSET_UNPACK_SCALE;
  const float cur_dist = length(cur_offset_q);

  float chosen_depth = cur_depth;
  float2 chosen_offset = cur_offset_q;
  float chosen_penalty = 0.0f;
  uint chosen_ring_count = 0u;

  if (history_valid != 0u) {
    // Reproject along the foreground surface (largest reverse-Z depth) so
    // silhouettes follow the occluder instead of background motion.
    const float2 mv = motion_vectors.Load(int3(fg_px, 0));
    const float2 motion_out = mv * float2(output_size);
    const float2 prev_pos = out_center + motion_out;
    if (all(prev_pos >= 0.0f) && all(prev_pos < float2(output_size))) {
      bool has_adv = false;
      float best_adv_cost = 3.4e38f;
      float best_adv_depth = cur_depth;
      float2 best_adv_offset = 4.0f;
      int2 best_adv_q = int2(0, 0);
      float best_adv_penalty = 0.0f;
      uint best_adv_ring_count = 0u;

      const float motion_len_sq = dot(motion_out, motion_out);
      const bool is_moving = motion_len_sq >= 1.0e-6f;
      const float max_mov_dist = cur_dist * 0.8f;
      float motion_len = 0.0f;
      if (!is_moving) {
        // Static pixel: exact 1-tap lookup avoids 3 redundant history fetches
        // and the motion-length sqrt.
        const uint2 prev_raw = previous_depth_history.Load(int3(id.xy, 0));
        const float prev_depth = asfloat(prev_raw.x);
        if (isfinite(prev_depth)) {
          const int2 prev_q = int2(int(prev_raw.y << 21u) >> 21, int(prev_raw.y << 10u) >> 21);
          const float2 prev_offset = float2(prev_q) * OFFSET_UNPACK_SCALE;
          const float prev_penalty = float((prev_raw.y >> 22u) & 0xFFu) * PENALTY_UNPACK_SCALE;
          has_adv = true;
          best_adv_q = prev_q;
          best_adv_offset = prev_offset;
          best_adv_penalty = prev_penalty;
          best_adv_ring_count = prev_raw.y >> 30u;
          best_adv_cost = length(prev_offset) + prev_penalty;
          best_adv_depth = prev_depth;
        }
      } else if (motion_len_sq < max_mov_dist * max_mov_dist) {
        motion_len = sqrt(motion_len_sq);
        const int2 max_output = int2(output_size) - 1;
        const int2 base_px = int2(floor(prev_pos - 0.5f));
        [unroll] for (int oy = 0; oy <= 1; ++oy) {
          [unroll] for (int ox = 0; ox <= 1; ++ox) {
            const int2 prev_px = clamp(base_px + int2(ox, oy), 0, max_output);
            const uint2 prev_raw = previous_depth_history.Load(int3(prev_px, 0));
            const float prev_depth = asfloat(prev_raw.x);
            if (!isfinite(prev_depth)) continue;
            const int2 prev_q = int2(int(prev_raw.y << 21u) >> 21, int(prev_raw.y << 10u) >> 21);
            const float2 prev_offset = float2(prev_q) * OFFSET_UNPACK_SCALE;
            const float2 adv_offset = prev_offset + ((float2(prev_px) + 0.5f) - prev_pos);
            // Only accept moving history samples that advect within the
            // current output pixel's inscribed 0.5 px disc.
            if (dot(adv_offset, adv_offset) > 0.25f) continue;
            const float prev_penalty = float((prev_raw.y >> 22u) & 0xFFu) * PENALTY_UNPACK_SCALE;
            const float adv_cost = length(adv_offset) + prev_penalty;
            if (adv_cost < best_adv_cost) {
              has_adv = true;
              best_adv_cost = adv_cost;
              best_adv_depth = prev_depth;
              best_adv_offset = adv_offset;
              best_adv_penalty = prev_penalty;
              best_adv_ring_count = prev_raw.y >> 30u;
            }
          }
        }
      }

      bool history_wins = has_adv && (best_adv_cost + 1.25f * motion_len) < cur_dist;
      if (!history_wins && has_adv && !is_moving && best_adv_penalty == 0.0f) {
        // Deterministic secondary order for distinct equal-radius static
        // offsets (e.g. Balanced 2258x1270), while still refreshing identical
        // offsets on repeating Halton phases.
        const int prev_dist_sq = best_adv_q.x * best_adv_q.x + best_adv_q.y * best_adv_q.y;
        const int cur_dist_sq = cur_q.x * cur_q.x + cur_q.y * cur_q.y;
        if (prev_dist_sq == cur_dist_sq
            && (best_adv_q.y < cur_q.y || (best_adv_q.y == cur_q.y && best_adv_q.x < cur_q.x))) {
          history_wins = true;
        }
      }

      if (history_wins) {
        float best_depth = cur_depth;
        float best_diff = abs(cur_depth - best_adv_depth);
        if ((d_max - d_min) > d_max * 0.02f + 1.0e-6f) {
          [unroll] for (int i = 0; i < 9; ++i) {
            const float diff = abs(depths[i] - best_adv_depth);
            if (diff < best_diff) {
              best_diff = diff;
              best_depth = depths[i];
            }
          }
        }
        bool matched = best_diff <= max(best_adv_depth, best_depth) * 0.15f + 1.0e-5f;
        bool used_ring = false;

        // When a static thin strand or shifted diagonal edge temporarily steps
        // outside the jittered 3x3, confirm against the outer 5x5 ring only if
        // both local and matched-texel motion are near zero.
        if (!matched && motion_len < 0.25f && best_adv_ring_count < MAX_RING_COUNT) {
          float ring_depth = cur_depth;
          float ring_diff = 3.4e38f;
          int2 ring_px = center_px;
          [unroll] for (int dy = -2; dy <= 2; ++dy) {
            [unroll] for (int dx = -2; dx <= 2; ++dx) {
              if (abs(dx) <= 1 && abs(dy) <= 1) continue;
              const int2 px = clamp(center_px + int2(dx, dy), 0, max_render);
              const float loaded = current_depth.Load(int3(px, 0));
              if (!isfinite(loaded)) continue;
              const float diff = abs(loaded - best_adv_depth);
              if (diff < ring_diff) {
                ring_diff = diff;
                ring_depth = loaded;
                ring_px = px;
              }
            }
          }
          if (ring_diff <= max(best_adv_depth, ring_depth) * 0.15f + 1.0e-5f) {
            const float2 ring_motion = motion_vectors.Load(int3(ring_px, 0)) * float2(output_size);
            if (dot(ring_motion, ring_motion) < 0.0625f) {
              best_depth = ring_depth;
              matched = true;
              used_ring = true;
            }
          }
        }

        if (matched) {
          chosen_depth = best_depth;
          chosen_offset = best_adv_offset;
          // Keep the geometric offset unmodified. Only motion-advected samples
          // accumulate staleness (at least 1 LSB per moving frame, and continuing
          // to increase by 1 LSB per frame after motion stops until a fresh static
          // sample replaces them); outer-ring confirmations stay bounded via the
          // separate 2-bit counter (gradual per-frame recovery on local 3x3 hits)
          // so clean static 3x3 pixels do not accumulate motion penalty.
          const float motion_step = is_moving
                                        ? max(0.05f * motion_len, PENALTY_UNPACK_SCALE)
                                        : (best_adv_penalty > 0.0f ? PENALTY_UNPACK_SCALE : 0.0f);
          chosen_penalty = best_adv_penalty + motion_step;
          chosen_ring_count = used_ring ? (best_adv_ring_count + 1u)
                                        : (best_adv_ring_count > 0u ? best_adv_ring_count - 1u : 0u);
        }
      }
    }
  }

  const int2 out_q = clamp(int2(round(chosen_offset * OFFSET_PACK_SCALE)), -1023, 1023);
  const uint out_pen = uint(clamp(round(chosen_penalty * PENALTY_PACK_SCALE), 0.0f, 255.0f));
  const uint packed_history = (uint(out_q.x) & 0x7FFu)
                              | ((uint(out_q.y) & 0x7FFu) << 11u)
                              | (out_pen << 22u)
                              | (min(chosen_ring_count, MAX_RING_COUNT) << 30u);
  output_depth[id.xy] = chosen_depth;
  output_depth_history[id.xy] = uint2(asuint(chosen_depth), packed_history);
}
