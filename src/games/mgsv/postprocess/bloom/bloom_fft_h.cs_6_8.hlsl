// SPDX-License-Identifier: MIT

#include "bloom_fft_common.hlsli"

// Horizontal 512-point FFT pass:
//   mode 0: forward padded image rows (y in [0..343]) -> dst_r/g/b
//   mode 1: inverse active image rows (y = group.y + 64) fused with
//           energy-conserved HDR multi-element optical ghosts and wide veil ->
//           fft_result (alpha carries near_share for bloom_near_upsample)
//   mode 2: forward spatial kernel/aperture rows (y in [0..511]) -> dst_r/g/b

cbuffer BloomFftHConstants : register(b0) {
  uint mode;
  float scatter_weight;
  float ghost_strength;
  float ghost_chroma;
  float ghost_bokeh_scale;
  float aspect_scale;
  int iris_blades;
  float iris_rotation_rad;
}

Texture2D<float4> src_image : register(t0);
Texture2D<float2> src_r : register(t1);
Texture2D<float2> src_g : register(t2);
Texture2D<float2> src_b : register(t3);
SamplerState linear_clamp : register(s1);
RWTexture2D<float2> dst_r : register(u0);
RWTexture2D<float2> dst_g : register(u1);
RWTexture2D<float2> dst_b : register(u2);
RWTexture2D<float4> out_bloom : register(u3);

groupshared float2 gs_ghost_taps[37];

static const uint GHOST_COUNT = 5u;
static const float GHOST_SCALES[GHOST_COUNT] = {0.54f, -0.26f, -0.64f, -1.08f, -1.52f};
static const float GHOST_RADII[GHOST_COUNT] = {4.2f, 11.2f, 4.8f, 8.6f, 12.8f};
static const float GHOST_INNER_W[GHOST_COUNT] = {0.92f, 0.80f, 0.92f, 0.50f, 0.55f};
static const float GHOST_MID_W[GHOST_COUNT] = {0.98f, 0.92f, 0.98f, 0.72f, 0.75f};
static const float GHOST_OUTER_W[GHOST_COUNT] = {1.15f, 1.25f, 1.15f, 1.45f, 1.40f};
static const float3 GHOST_TINTS[GHOST_COUNT] = {
    float3(0.78f, 0.96f, 1.24f),
    float3(1.06f, 0.96f, 0.86f),
    float3(0.52f, 1.15f, 0.92f),
    float3(1.18f, 0.82f, 0.56f),
    float3(0.84f, 0.66f, 1.24f),
};
static const float GHOST_STRENGTHS[GHOST_COUNT] = {0.00024f, 0.00040f, 0.00030f, 0.00038f, 0.00026f};
static const float GHOST_CHROMAS[GHOST_COUNT] = {0.14f, 0.15f, 0.16f, 0.18f, 0.20f};
static const float WIDE_VEIL_REFLECTANCE = 0.0020f;
static const float NEAR_GLARE_REFLECTANCE = 0.0550f;

int MirrorCoord(int coord, int limit) {
  if (coord < 0) return -1 - coord;
  if (coord >= limit) return 2 * limit - 1 - coord;
  return coord;
}

// 5 multi-element AR-coated optical ghosts through the screen center using a
// 37-tap 3-ring concentric aperture kernel (precomputed in groupshared memory)
// over the tent mip chain, with 3-tier spherical-aberration caustic weights,
// cat's-eye barrel clipping, and subtle rim-proportional CA.
float3 EvaluateHdrGhosts(uint2 out_xy, out float3 out_ghost_weight) {
  out_ghost_weight = 0.0f;
  if (ghost_strength <= 0.0f) return 0.0f;

  const float2 active_size = float2(BLOOM_ACTIVE_WIDTH, BLOOM_ACTIVE_HEIGHT);
  const float2 inv_size = rcp(active_size);
  const float inv_aspect = rcp(max(aspect_scale, 0.25f));
  const float2 uv = (float2(out_xy) + 0.5f) * inv_size;
  const float2 d = uv - 0.5f;
  const float r_len = length(d);
  const float2 d_iso = float2(d.x * active_size.x * aspect_scale, d.y * active_size.y);
  const float2 r_dir = d_iso / max(length(d_iso), 1.0e-4f);
  const float bokeh_scale = max(0.1f, ghost_bokeh_scale);
  const float chroma_mul = max(0.0f, ghost_chroma);

  float3 ghosts = 0.0f;
  [loop] for (uint i = 0u; i < GHOST_COUNT; ++i) {
    const float sc = GHOST_SCALES[i];
    const float2 base_uv = 0.5f + d / sc;
    if (all(base_uv >= -0.25f) && all(base_uv <= 1.25f)) {
      const float dist_src = length((base_uv - 0.5f) * 2.0f);
      const float vig = 1.0f - smoothstep(0.82f, 1.32f, dist_src);
      if (vig > 0.0f) {
        const float inner_w = GHOST_INNER_W[i];
        const float mid_w = GHOST_MID_W[i];
        const float outer_w = GHOST_OUTER_W[i];
        const float inv_weight_sum = rcp(inner_w * 7.0f + mid_w * 12.0f + outer_w * 18.0f);
        const float rad = max(0.5f, GHOST_RADII[i] * bokeh_scale);
        const float src_rad = rad / abs(sc);
        const float mip_lod = clamp(log2(max(src_rad / 2.0f, 1.0f)), 0.0f, 4.0f);
        const float2 mip_size = max(float2(1.0f, 1.0f), active_size * exp2(-mip_lod));
        const float ecc = saturate((dist_src - 0.35f) * 0.50f) * 0.65f;
        const float2 cat_center = r_dir * ecc;
        const float ca_px = rad * GHOST_CHROMAS[i] * chroma_mul * saturate(r_len * 3.0f);
        const bool use_ca = (ca_px > 1.0e-4f);
        const float2 ca_uv = (float2(r_dir.x * ca_px * inv_aspect, r_dir.y * ca_px) * inv_size) / sc;
        const float2 ca_px_mip = ca_uv * mip_size;
        const float2 tap_scale_uv = (float2(rad * inv_aspect, rad) * inv_size) / sc;
        const float bounce_scale = inv_weight_sum * GHOST_STRENGTHS[i] * ghost_strength * vig;

        float3 acc = 0.0f;
        float3 bounce_w = 0.0f;
        [loop] for (uint k = 0u; k < 37u; ++k) {
          const float2 tap = gs_ghost_taps[k];
          const float cat_m = 1.0f - smoothstep(0.84f, 1.04f, length(tap - cat_center));
          const float w_base = (k < 7u) ? inner_w : ((k < 19u) ? mid_w : outer_w);
          const float w = w_base * cat_m;
          if (w > 0.0f) {
            const float2 center_uv = base_uv + tap * tap_scale_uv;
            if (use_ca) {
              const float2 uv_r = center_uv - ca_uv;
              const float2 uv_g = center_uv;
              const float2 uv_b = center_uv + ca_uv;
              const float2 px_g = center_uv * mip_size;
              const float2 px_r = px_g - ca_px_mip;
              const float2 px_b = px_g + ca_px_mip;
              const float cov_r = saturate(px_r.x + 0.5f) * saturate(mip_size.x - px_r.x + 0.5f)
                                  * saturate(px_r.y + 0.5f) * saturate(mip_size.y - px_r.y + 0.5f);
              const float cov_g = saturate(px_g.x + 0.5f) * saturate(mip_size.x - px_g.x + 0.5f)
                                  * saturate(px_g.y + 0.5f) * saturate(mip_size.y - px_g.y + 0.5f);
              const float cov_b = saturate(px_b.x + 0.5f) * saturate(mip_size.x - px_b.x + 0.5f)
                                  * saturate(px_b.y + 0.5f) * saturate(mip_size.y - px_b.y + 0.5f);
              acc.r += src_image.SampleLevel(linear_clamp, saturate(uv_r), mip_lod).r * (cov_r * w);
              acc.g += src_image.SampleLevel(linear_clamp, saturate(uv_g), mip_lod).g * (cov_g * w);
              acc.b += src_image.SampleLevel(linear_clamp, saturate(uv_b), mip_lod).b * (cov_b * w);
              bounce_w += float3(cov_r, cov_g, cov_b) * w;
            } else {
              const float2 px = center_uv * mip_size;
              const float cov = saturate(px.x + 0.5f) * saturate(mip_size.x - px.x + 0.5f)
                                * saturate(px.y + 0.5f) * saturate(mip_size.y - px.y + 0.5f);
              acc += src_image.SampleLevel(linear_clamp, saturate(center_uv), mip_lod).rgb * (cov * w);
              bounce_w += (cov * w).xxx;
            }
          }
        }
        const float3 tint_scale = GHOST_TINTS[i] * bounce_scale;
        ghosts += acc * tint_scale;
        out_ghost_weight += bounce_w * tint_scale;
      }
    }
  }
  return ghosts;
}

// Smooth energy-conserving wide veiling glare sampled from the unclipped tent
// pyramid mips 4 (24x13), 5 (12x6), and 6 (6x3) to extend CIE scatter smoothly
// past the FFT kernel's R_MAX=62 support with zero cutoff edge.
float3 EvaluateWideVeil(uint2 out_xy) {
  const float2 active_size = float2(BLOOM_ACTIVE_WIDTH, BLOOM_ACTIVE_HEIGHT);
  const float2 uv = (float2(out_xy) + 0.5f) * rcp(active_size);
  const float3 weights = float3(0.45f, 0.35f, 0.20f);
  float3 veil = 0.0f;
  [unroll] for (uint i = 0u; i < 3u; ++i) {
    const float mip_lod = float(4u + i);
    const float2 mip_size = max(float2(1.0f, 1.0f), active_size * exp2(-mip_lod));
    const float2 d = 0.5f * rcp(mip_size);
    float3 acc = 0.0f;
    acc += src_image.SampleLevel(linear_clamp, saturate(uv + float2(-d.x, -d.y)), mip_lod).rgb;
    acc += src_image.SampleLevel(linear_clamp, saturate(uv + float2(d.x, -d.y)), mip_lod).rgb;
    acc += src_image.SampleLevel(linear_clamp, saturate(uv + float2(-d.x, d.y)), mip_lod).rgb;
    acc += src_image.SampleLevel(linear_clamp, saturate(uv + float2(d.x, d.y)), mip_lod).rgb;
    veil += (acc * 0.25f) * weights[i];
  }
  return all(isfinite(veil)) ? max(0.0f, veil) : 0.0f;
}

[numthreads(256, 1, 1)] void main(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID) {
  const uint t = thread_id.x;
  const uint x0 = t;
  const uint x1 = t + 256u;
  const uint j0 = BitReverse9(x0);
  const uint j1 = BitReverse9(x1);

  if (mode == 1u) {
    const uint out_y = group_id.y;
    const uint y = out_y + BLOOM_PAD;
    gs_r[j0] = src_r.Load(int3(x0, y, 0));
    gs_r[j1] = src_r.Load(int3(x1, y, 0));
    gs_g[j0] = src_g.Load(int3(x0, y, 0));
    gs_g[j1] = src_g.Load(int3(x1, y, 0));
    gs_b[j0] = src_b.Load(int3(x0, y, 0));
    gs_b[j1] = src_b.Load(int3(x1, y, 0));
    if (t < 37u && ghost_strength > 0.0f) {
      if (t == 0u) {
        gs_ghost_taps[0] = 0.0f;
      } else {
        const float ring_r = (t < 7u) ? (1.0f / 3.0f) : ((t < 19u) ? (2.0f / 3.0f) : 1.0f);
        const float ang = (t < 7u)
                              ? (float(t - 1u) * (2.0f * BLOOM_PI / 6.0f))
                              : ((t < 19u) ? (float(t - 7u) * (2.0f * BLOOM_PI / 12.0f))
                                           : (float(t - 19u) * (2.0f * BLOOM_PI / 18.0f)));
        float poly_r = 1.0f;
        if (iris_blades >= 3) {
          const float sector = 2.0f * BLOOM_PI / float(iris_blades);
          const float half_sector = 0.5f * sector;
          const float local = ang - floor(ang / sector) * sector - half_sector;
          poly_r = cos(half_sector) / max(cos(local), 1.0e-4f);
        }
        float s;
        float c;
        sincos(ang + iris_rotation_rad, s, c);
        gs_ghost_taps[t] = float2(c, s) * (ring_r * poly_r);
      }
    }
    GroupMemoryBarrierWithGroupSync();
    Fft512(t, -1.0f);
    const float inv_n2 = 1.0f / float(BLOOM_FFT_SIZE * BLOOM_FFT_SIZE);
    const float safe_scatter = max(scatter_weight, 1.0e-5f);
    const float capped_veil = min(WIDE_VEIL_REFLECTANCE, scatter_weight);
    const float capped_near = min(NEAR_GLARE_REFLECTANCE, max(0.0f, scatter_weight - capped_veil));
    const float avail_for_ghosts = max(0.0f, scatter_weight - capped_veil - capped_near);
    const float near_share = (scatter_weight > 1.0e-5f) ? (capped_near / safe_scatter) : 0.0f;
    if (x0 >= BLOOM_PAD && x0 < BLOOM_PAD + BLOOM_ACTIVE_WIDTH) {
      const uint2 out_xy = uint2(x0 - BLOOM_PAD, out_y);
      const float3 raw_conv = float3(gs_r[x0].x, gs_g[x0].x, gs_b[x0].x) * inv_n2;
      const float3 conv = all(isfinite(raw_conv)) ? max(0.0f, raw_conv) : 0.0f;
      const float3 wide_veil = (capped_veil > 1.0e-6f) ? EvaluateWideVeil(out_xy) : 0.0f;
      float3 ghost_w = 0.0f;
      const float3 ghosts = EvaluateHdrGhosts(out_xy, ghost_w);
      const float max_gw = max(ghost_w.r, max(ghost_w.g, ghost_w.b));
      const float ghost_cap = (max_gw > 1.0e-8f) ? min(1.0f, avail_for_ghosts / max_gw) : 0.0f;
      const float3 used_ghost_w = ghost_w * ghost_cap;
      const float3 conv_weight = max(0.0f, 1.0f - (used_ghost_w + capped_veil + capped_near) / safe_scatter);
      const float3 combined = (scatter_weight > 1.0e-5f) ? (conv_weight * conv + (ghosts * ghost_cap + wide_veil * capped_veil) / safe_scatter) : 0.0f;
      out_bloom[out_xy] = float4(all(isfinite(combined)) ? max(0.0f, combined) : 0.0f, near_share);
    }
    if (x1 >= BLOOM_PAD && x1 < BLOOM_PAD + BLOOM_ACTIVE_WIDTH) {
      const uint2 out_xy = uint2(x1 - BLOOM_PAD, out_y);
      const float3 raw_conv = float3(gs_r[x1].x, gs_g[x1].x, gs_b[x1].x) * inv_n2;
      const float3 conv = all(isfinite(raw_conv)) ? max(0.0f, raw_conv) : 0.0f;
      const float3 wide_veil = (capped_veil > 1.0e-6f) ? EvaluateWideVeil(out_xy) : 0.0f;
      float3 ghost_w = 0.0f;
      const float3 ghosts = EvaluateHdrGhosts(out_xy, ghost_w);
      const float max_gw = max(ghost_w.r, max(ghost_w.g, ghost_w.b));
      const float ghost_cap = (max_gw > 1.0e-8f) ? min(1.0f, avail_for_ghosts / max_gw) : 0.0f;
      const float3 used_ghost_w = ghost_w * ghost_cap;
      const float3 conv_weight = max(0.0f, 1.0f - (used_ghost_w + capped_veil + capped_near) / safe_scatter);
      const float3 combined = (scatter_weight > 1.0e-5f) ? (conv_weight * conv + (ghosts * ghost_cap + wide_veil * capped_veil) / safe_scatter) : 0.0f;
      out_bloom[out_xy] = float4(all(isfinite(combined)) ? max(0.0f, combined) : 0.0f, near_share);
    }
    return;
  }

  const uint y = group_id.y;
  float3 c0;
  float3 c1;
  if (mode == 0u) {
    const int ay = MirrorCoord(int(y) - int(BLOOM_PAD), int(BLOOM_ACTIVE_HEIGHT));
    const int ax0 = MirrorCoord(int(x0) - int(BLOOM_PAD), int(BLOOM_ACTIVE_WIDTH));
    const int ax1 = MirrorCoord(int(x1) - int(BLOOM_PAD), int(BLOOM_ACTIVE_WIDTH));
    c0 = src_image.Load(int3(ax0, ay, 0)).rgb;
    c1 = src_image.Load(int3(ax1, ay, 0)).rgb;
  } else {
    c0 = src_image.Load(int3(x0, y, 0)).rgb;
    c1 = src_image.Load(int3(x1, y, 0)).rgb;
  }
  gs_r[j0] = float2(c0.r, 0.0f);
  gs_r[j1] = float2(c1.r, 0.0f);
  gs_g[j0] = float2(c0.g, 0.0f);
  gs_g[j1] = float2(c1.g, 0.0f);
  gs_b[j0] = float2(c0.b, 0.0f);
  gs_b[j1] = float2(c1.b, 0.0f);
  GroupMemoryBarrierWithGroupSync();
  Fft512(t, 1.0f);
  dst_r[uint2(x0, y)] = gs_r[x0];
  dst_r[uint2(x1, y)] = gs_r[x1];
  dst_g[uint2(x0, y)] = gs_g[x0];
  dst_g[uint2(x1, y)] = gs_g[x1];
  dst_b[uint2(x0, y)] = gs_b[x0];
  dst_b[uint2(x1, y)] = gs_b[x1];
}
