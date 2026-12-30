// SPDX-License-Identifier: MIT

#ifndef SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_FFT_COMMON_HLSLI_
#define SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_FFT_COMMON_HLSLI_

// 512x512 2D radix-2 Cooley-Tukey FFT in groupshared memory (12 KB total,
// well within SM 5.0's 32 KB limit). A 384x216 active image sits at [64..447]
// x [64..279] with 64-texel mirror padding on all four sides (rows 0..343).
// Because the kernel has finite support R_MAX = 62 < 64, circular wrap-around
// is identically zero and a uniform image stays flat to the screen corners.

static const uint BLOOM_FFT_SIZE = 512u;
static const uint BLOOM_ACTIVE_WIDTH = 384u;
static const uint BLOOM_ACTIVE_HEIGHT = 216u;
static const uint BLOOM_PAD = 64u;
static const uint BLOOM_PADDED_HEIGHT = 344u;  // 216 + 2 * 64
static const float BLOOM_PI = 3.14159265358979323846f;

groupshared float2 gs_r[BLOOM_FFT_SIZE];
groupshared float2 gs_g[BLOOM_FFT_SIZE];
groupshared float2 gs_b[BLOOM_FFT_SIZE];

uint BitReverse9(uint x) {
  return reversebits(x) >> 23u;
}

float2 ComplexMul(float2 a, float2 b) {
  return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

// Reorders natural-order groupshared arrays into bit-reversed order in place.
void BitReverseShared(uint t) {
  const uint i0 = t;
  const uint i1 = t + 256u;
  const float2 r0 = gs_r[i0];
  const float2 r1 = gs_r[i1];
  const float2 g0 = gs_g[i0];
  const float2 g1 = gs_g[i1];
  const float2 b0 = gs_b[i0];
  const float2 b1 = gs_b[i1];
  GroupMemoryBarrierWithGroupSync();
  const uint j0 = BitReverse9(i0);
  const uint j1 = BitReverse9(i1);
  gs_r[j0] = r0;
  gs_r[j1] = r1;
  gs_g[j0] = g0;
  gs_g[j1] = g1;
  gs_b[j0] = b0;
  gs_b[j1] = b1;
  GroupMemoryBarrierWithGroupSync();
}

// In-place 512-point iterative radix-2 DIT FFT over bit-reversed gs_r/g/b.
// On Wave32/Wave64 GPUs (SM 6.8), stages 0..5 (a 64-point sub-FFT) run
// register-resident via WaveReadLaneAt so only 4 workgroup barriers execute
// instead of 9. Caller must sync groupshared writes before invoking.
void Fft512(uint t, float sign_dir) {
  [branch] if (WaveGetLaneCount() >= 32u) {
    float2 r0 = gs_r[2u * t];
    float2 r1 = gs_r[2u * t + 1u];
    float2 g0 = gs_g[2u * t];
    float2 g1 = gs_g[2u * t + 1u];
    float2 b0 = gs_b[2u * t];
    float2 b1 = gs_b[2u * t + 1u];

    // Stage 0 (half = 1, twiddle = 1): pure register butterfly.
    float2 nr0 = r0 + r1;
    float2 nr1 = r0 - r1;
    float2 ng0 = g0 + g1;
    float2 ng1 = g0 - g1;
    float2 nb0 = b0 + b1;
    float2 nb1 = b0 - b1;
    r0 = nr0;
    r1 = nr1;
    g0 = ng0;
    g1 = ng1;
    b0 = nb0;
    b1 = nb1;

    // Stages 1..5 (stride_lane = 1, 2, 4, 8, 16): always stay inside a 32-lane block.
    const uint lane = WaveGetLaneIndex();
    [unroll] for (uint s = 1u; s < 6u; ++s) {
      const uint half_size = 1u << s;
      const uint size = half_size << 1u;
      const uint stride_lane = half_size >> 1u;
      const uint partner_lane = lane ^ stride_lane;
      const bool is_bottom = ((lane & stride_lane) != 0u);
      const uint top_lane = lane & ~stride_lane;
      const uint k_e = (2u * top_lane) & (half_size - 1u);
      const uint k_o = k_e + 1u;
      const float angle_scale = sign_dir * (2.0f * BLOOM_PI) / float(size);
      float2 tw_e;
      float2 tw_o;
      sincos(angle_scale * float(k_e), tw_e.y, tw_e.x);
      sincos(angle_scale * float(k_o), tw_o.y, tw_o.x);

      const float2 pr0 = WaveReadLaneAt(r0, partner_lane);
      const float2 pr1 = WaveReadLaneAt(r1, partner_lane);
      const float2 pg0 = WaveReadLaneAt(g0, partner_lane);
      const float2 pg1 = WaveReadLaneAt(g1, partner_lane);
      const float2 pb0 = WaveReadLaneAt(b0, partner_lane);
      const float2 pb1 = WaveReadLaneAt(b1, partner_lane);

      if (!is_bottom) {
        r0 = r0 + ComplexMul(tw_e, pr0);
        r1 = r1 + ComplexMul(tw_o, pr1);
        g0 = g0 + ComplexMul(tw_e, pg0);
        g1 = g1 + ComplexMul(tw_o, pg1);
        b0 = b0 + ComplexMul(tw_e, pb0);
        b1 = b1 + ComplexMul(tw_o, pb1);
      } else {
        r0 = pr0 - ComplexMul(tw_e, r0);
        r1 = pr1 - ComplexMul(tw_o, r1);
        g0 = pg0 - ComplexMul(tw_e, g0);
        g1 = pg1 - ComplexMul(tw_o, g1);
        b0 = pb0 - ComplexMul(tw_e, b0);
        b1 = pb1 - ComplexMul(tw_o, b1);
      }
    }

    gs_r[2u * t] = r0;
    gs_r[2u * t + 1u] = r1;
    gs_g[2u * t] = g0;
    gs_g[2u * t + 1u] = g1;
    gs_b[2u * t] = b0;
    gs_b[2u * t + 1u] = b1;
    GroupMemoryBarrierWithGroupSync();

    // Stages 6..8 in groupshared memory (3 barriers).
    [unroll] for (uint s = 6u; s < 9u; ++s) {
      const uint half_size = 1u << s;
      const uint size = half_size << 1u;
      const uint group_idx = t >> s;
      const uint k = t & (half_size - 1u);
      const uint i0 = (group_idx << (s + 1u)) + k;
      const uint i1 = i0 + half_size;
      const float angle = sign_dir * (2.0f * BLOOM_PI) * (float(k) / float(size));
      float2 twiddle;
      sincos(angle, twiddle.y, twiddle.x);

      const float2 er = gs_r[i0];
      const float2 or_val = ComplexMul(twiddle, gs_r[i1]);
      gs_r[i0] = er + or_val;
      gs_r[i1] = er - or_val;

      const float2 eg = gs_g[i0];
      const float2 og_val = ComplexMul(twiddle, gs_g[i1]);
      gs_g[i0] = eg + og_val;
      gs_g[i1] = eg - og_val;

      const float2 eb = gs_b[i0];
      const float2 ob_val = ComplexMul(twiddle, gs_b[i1]);
      gs_b[i0] = eb + ob_val;
      gs_b[i1] = eb - ob_val;

      GroupMemoryBarrierWithGroupSync();
    }
    return;
  }

  [unroll] for (uint s = 0u; s < 9u; ++s) {
    const uint half_size = 1u << s;
    const uint size = half_size << 1u;
    const uint group_idx = t >> s;
    const uint k = t & (half_size - 1u);
    const uint i0 = (group_idx << (s + 1u)) + k;
    const uint i1 = i0 + half_size;
    const float angle = sign_dir * (2.0f * BLOOM_PI) * (float(k) / float(size));
    float2 twiddle;
    sincos(angle, twiddle.y, twiddle.x);

    const float2 er = gs_r[i0];
    const float2 or_val = ComplexMul(twiddle, gs_r[i1]);
    gs_r[i0] = er + or_val;
    gs_r[i1] = er - or_val;

    const float2 eg = gs_g[i0];
    const float2 og_val = ComplexMul(twiddle, gs_g[i1]);
    gs_g[i0] = eg + og_val;
    gs_g[i1] = eg - og_val;

    const float2 eb = gs_b[i0];
    const float2 ob_val = ComplexMul(twiddle, gs_b[i1]);
    gs_b[i0] = eb + ob_val;
    gs_b[i1] = eb - ob_val;

    GroupMemoryBarrierWithGroupSync();
  }
}

#endif  // SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_FFT_COMMON_HLSLI_
