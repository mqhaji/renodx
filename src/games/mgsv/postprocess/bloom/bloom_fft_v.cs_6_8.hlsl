// SPDX-License-Identifier: MIT

#include "bloom_fft_common.hlsli"

// Vertical 512-point FFT pass:
//   mode 0: fused forward vertical FFT, spectral multiply by DC-normalized
//           real even-symmetric kernel spectrum, and inverse vertical FFT
//           (writes only active rows y in [64..279] to dst_r/g/b)
//   mode 1: forward vertical FFT for kernel build -> kernel_spectrum_out
//   mode 2: forward vertical FFT for aperture mask -> fftshifted |FFT2(A)|^2

cbuffer BloomFftVConstants : register(b0) {
  uint mode;
  uint3 fft_v_padding;
}

Texture2D<float2> src_r : register(t0);
Texture2D<float2> src_g : register(t1);
Texture2D<float2> src_b : register(t2);
Texture2D<float4> kernel_spectrum : register(t3);
RWTexture2D<float2> dst_r : register(u0);
RWTexture2D<float2> dst_g : register(u1);
RWTexture2D<float2> dst_b : register(u2);
RWTexture2D<float4> kernel_spectrum_out : register(u3);

[numthreads(256, 1, 1)] void main(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID) {
  const uint x = group_id.x;
  const uint t = thread_id.x;
  const uint y0 = t;
  const uint y1 = t + 256u;
  const uint j0 = BitReverse9(y0);
  const uint j1 = BitReverse9(y1);

  if (mode != 0u) {
    gs_r[j0] = src_r.Load(int3(x, y0, 0));
    gs_r[j1] = src_r.Load(int3(x, y1, 0));
    gs_g[j0] = src_g.Load(int3(x, y0, 0));
    gs_g[j1] = src_g.Load(int3(x, y1, 0));
    gs_b[j0] = src_b.Load(int3(x, y0, 0));
    gs_b[j1] = src_b.Load(int3(x, y1, 0));
    GroupMemoryBarrierWithGroupSync();
    Fft512(t, 1.0f);
    if (mode == 2u) {
      const float m0 = dot(gs_r[y0], gs_r[y0]);
      const float m1 = dot(gs_r[y1], gs_r[y1]);
      kernel_spectrum_out[uint2(x ^ 256u, y0 ^ 256u)] = float4(m0, 0.0f, 0.0f, 0.0f);
      kernel_spectrum_out[uint2(x ^ 256u, y1 ^ 256u)] = float4(m1, 0.0f, 0.0f, 0.0f);
    } else {
      kernel_spectrum_out[uint2(x, y0)] = float4(gs_r[y0].x, gs_g[y0].x, gs_b[y0].x, 0.0f);
      kernel_spectrum_out[uint2(x, y1)] = float4(gs_r[y1].x, gs_g[y1].x, gs_b[y1].x, 0.0f);
    }
    return;
  }

  gs_r[j0] = (y0 < BLOOM_PADDED_HEIGHT) ? src_r.Load(int3(x, y0, 0)) : 0.0f;
  gs_r[j1] = (y1 < BLOOM_PADDED_HEIGHT) ? src_r.Load(int3(x, y1, 0)) : 0.0f;
  gs_g[j0] = (y0 < BLOOM_PADDED_HEIGHT) ? src_g.Load(int3(x, y0, 0)) : 0.0f;
  gs_g[j1] = (y1 < BLOOM_PADDED_HEIGHT) ? src_g.Load(int3(x, y1, 0)) : 0.0f;
  gs_b[j0] = (y0 < BLOOM_PADDED_HEIGHT) ? src_b.Load(int3(x, y0, 0)) : 0.0f;
  gs_b[j1] = (y1 < BLOOM_PADDED_HEIGHT) ? src_b.Load(int3(x, y1, 0)) : 0.0f;
  GroupMemoryBarrierWithGroupSync();
  Fft512(t, 1.0f);

  const float3 inv_dc = rcp(max(kernel_spectrum.Load(int3(0, 0, 0)).rgb, 1.0e-8f));
  const float3 h0 = kernel_spectrum.Load(int3(x, y0, 0)).rgb * inv_dc;
  const float3 h1 = kernel_spectrum.Load(int3(x, y1, 0)).rgb * inv_dc;
  gs_r[y0] *= h0.r;
  gs_r[y1] *= h1.r;
  gs_g[y0] *= h0.g;
  gs_g[y1] *= h1.g;
  gs_b[y0] *= h0.b;
  gs_b[y1] *= h1.b;

  BitReverseShared(t);
  Fft512(t, -1.0f);

  if (y0 >= BLOOM_PAD && y0 < BLOOM_PAD + BLOOM_ACTIVE_HEIGHT) {
    dst_r[uint2(x, y0)] = gs_r[y0];
    dst_g[uint2(x, y0)] = gs_g[y0];
    dst_b[uint2(x, y0)] = gs_b[y0];
  }
  if (y1 >= BLOOM_PAD && y1 < BLOOM_PAD + BLOOM_ACTIVE_HEIGHT) {
    dst_r[uint2(x, y1)] = gs_r[y1];
    dst_g[uint2(x, y1)] = gs_g[y1];
    dst_b[uint2(x, y1)] = gs_b[y1];
  }
}
