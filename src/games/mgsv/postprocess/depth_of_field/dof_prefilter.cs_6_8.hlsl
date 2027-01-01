// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 1: one dispatch builds the premultiplied near/far and CoC pyramids and
// the 16x16 tile CoC bounds. Each 16x16 group covers one half-res block, which
// is 32x32 output pixels and 2x2 tiles. Limited Scatter writes only the mips
// the gather can sample; the remaining reductions still fill tile_coc.
Texture2D<float4> linear_scene : register(t0);
Texture2D<float> scene_depth : register(t1);
RWTexture2D<float4> far_mip0 : register(u0);
RWTexture2D<float4> far_mip1 : register(u1);
RWTexture2D<float4> far_mip2 : register(u2);
RWTexture2D<float4> far_mip3 : register(u3);
RWTexture2D<float4> far_mip4 : register(u4);
RWTexture2D<float4> near_mip0 : register(u5);
RWTexture2D<float4> near_mip1 : register(u6);
RWTexture2D<float4> near_mip2 : register(u7);
RWTexture2D<float4> near_mip3 : register(u8);
RWTexture2D<float4> near_mip4 : register(u9);
RWTexture2D<float2> coc_mip0 : register(u10);
RWTexture2D<float2> coc_mip1 : register(u11);
RWTexture2D<float2> coc_mip2 : register(u12);
RWTexture2D<float2> coc_mip3 : register(u13);
RWTexture2D<float2> coc_mip4 : register(u14);
RWTexture2D<float4> tile_coc : register(u15);

groupshared float4 gs_far[256];
groupshared float4 gs_near[256];
groupshared float2 gs_coc[256];
groupshared float gs_max_near[256];
groupshared float gs_max_far[256];
groupshared float gs_min_coc[256];

void ReducePyramidQuad(uint i0, uint i1, uint i2, uint i3,
                       out float4 f_out, out float4 n_out, out float2 c_out) {
  const float4 f0 = gs_far[i0];
  const float4 f1 = gs_far[i1];
  const float4 f2 = gs_far[i2];
  const float4 f3 = gs_far[i3];
  f_out = 0.25 * (f0 + f1 + f2 + f3);
  n_out = 0.25 * (gs_near[i0] + gs_near[i1] + gs_near[i2] + gs_near[i3]);

  const float far_w = f0.a + f1.a + f2.a + f3.a;
  const float far_c = (far_w > 1.0e-5)
                          ? ((gs_coc[i0].x * f0.a + gs_coc[i1].x * f1.a + gs_coc[i2].x * f2.a + gs_coc[i3].x * f3.a) / far_w)
                          : 0.0;
  const float near_c = max(max(gs_coc[i0].y, gs_coc[i1].y), max(gs_coc[i2].y, gs_coc[i3].y));
  c_out = float2(far_c, near_c);
}

[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
  const uint idx = gtid.y * 16u + gtid.x;
  const bool in_half = all(id.xy < half_size);
  const uint2 sample_half = min(id.xy, half_size - 1u);

  const int2 max_px = int2(output_size) - 1;
  const int2 base_px = int2(sample_half * 2u);

  float3 far_premul = 0.0;
  float far_cov = 0.0;
  float far_coc_sum = 0.0;

  float3 near_premul = 0.0;
  float near_cov = 0.0;
  float near_coc_max = 0.0;

  float local_max_near = 0.0;
  float local_max_far = 0.0;
  float local_min_coc = 256.0;

  [unroll] for (int dy = 0; dy <= 1; ++dy) {
    [unroll] for (int dx = 0; dx <= 1; ++dx) {
      const int2 px = min(base_px + int2(dx, dy), max_px);
      const float raw_depth = scene_depth.Load(int3(px, 0));
      const float coc = ComputeSignedCocPx(raw_depth);
      const float3 lin = max(linear_scene.Load(int3(px, 0)).rgb, 0.0);

      if (in_half) {
        local_min_coc = min(local_min_coc, coc);
      }
      if (coc > smallest_blur_px) {
        const float w = ComputeBlurMask(coc);
        if (in_half) {
          local_max_far = max(local_max_far, coc);
        }
        far_premul += lin * w;
        far_cov += w;
        far_coc_sum += coc * w;
      } else if (-coc > smallest_blur_px) {
        const float n = -coc;
        const float w = ComputeBlurMask(n);
        if (in_half) {
          local_max_near = max(local_max_near, n);
        }
        near_premul += lin * w;
        near_cov += w;
        near_coc_max = max(near_coc_max, n);
      }
    }
  }

  const float4 f0 = float4(far_premul * 0.25, far_cov * 0.25);
  const float4 n0 = float4(near_premul * 0.25, near_cov * 0.25);
  const float2 c0 = float2((far_cov > 1.0e-5) ? ((far_coc_sum / far_cov) * 0.5) : 0.0, near_coc_max * 0.5);

  if (all(id.xy < alloc_half_size)) {
    far_mip0[id.xy] = f0;
    near_mip0[id.xy] = n0;
    coc_mip0[id.xy] = c0;
  }

  gs_far[idx] = f0;
  gs_near[idx] = n0;
  gs_coc[idx] = c0;
  gs_max_near[idx] = local_max_near;
  gs_max_far[idx] = local_max_far;
  gs_min_coc[idx] = local_min_coc;
  GroupMemoryBarrierWithGroupSync();

  // Mip 1 (8x8 per group).
  if (((gtid.x | gtid.y) & 1u) == 0u) {
    float4 f1;
    float4 n1;
    float2 c1;
    ReducePyramidQuad(idx, idx + 1u, idx + 16u, idx + 17u, f1, n1, c1);
    const float max_near = max(max(gs_max_near[idx], gs_max_near[idx + 1u]), max(gs_max_near[idx + 16u], gs_max_near[idx + 17u]));
    const float max_far = max(max(gs_max_far[idx], gs_max_far[idx + 1u]), max(gs_max_far[idx + 16u], gs_max_far[idx + 17u]));
    const float min_coc = min(min(gs_min_coc[idx], gs_min_coc[idx + 1u]), min(gs_min_coc[idx + 16u], gs_min_coc[idx + 17u]));
    const uint2 dst = id.xy >> 1u;
    if (all(dst < (alloc_half_size >> 1u))) {
      far_mip1[dst] = f1;
      near_mip1[dst] = n1;
      coc_mip1[dst] = c1;
    }
    gs_far[idx] = f1;
    gs_near[idx] = n1;
    gs_coc[idx] = c1;
    gs_max_near[idx] = max_near;
    gs_max_far[idx] = max_far;
    gs_min_coc[idx] = min_coc;
  }
  GroupMemoryBarrierWithGroupSync();

  // Keep reducing for tile bounds even when this mip is not written.
  if (((gtid.x | gtid.y) & 3u) == 0u) {
    float4 f2;
    float4 n2;
    float2 c2;
    ReducePyramidQuad(idx, idx + 2u, idx + 32u, idx + 34u, f2, n2, c2);
    const float max_near = max(max(gs_max_near[idx], gs_max_near[idx + 2u]), max(gs_max_near[idx + 32u], gs_max_near[idx + 34u]));
    const float max_far = max(max(gs_max_far[idx], gs_max_far[idx + 2u]), max(gs_max_far[idx + 32u], gs_max_far[idx + 34u]));
    const float min_coc = min(min(gs_min_coc[idx], gs_min_coc[idx + 2u]), min(gs_min_coc[idx + 32u], gs_min_coc[idx + 34u]));
    const uint2 dst = id.xy >> 2u;
    if (pyramid_mips > 2u && all(dst < (alloc_half_size >> 2u))) {
      far_mip2[dst] = f2;
      near_mip2[dst] = n2;
      coc_mip2[dst] = c2;
    }
    gs_far[idx] = f2;
    gs_near[idx] = n2;
    gs_coc[idx] = c2;
    gs_max_near[idx] = max_near;
    gs_max_far[idx] = max_far;
    gs_min_coc[idx] = min_coc;
  }
  GroupMemoryBarrierWithGroupSync();

  if (((gtid.x | gtid.y) & 7u) == 0u) {
    float4 f3;
    float4 n3;
    float2 c3;
    ReducePyramidQuad(idx, idx + 4u, idx + 64u, idx + 68u, f3, n3, c3);
    const float max_near = max(max(gs_max_near[idx], gs_max_near[idx + 4u]), max(gs_max_near[idx + 64u], gs_max_near[idx + 68u]));
    const float max_far = max(max(gs_max_far[idx], gs_max_far[idx + 4u]), max(gs_max_far[idx + 64u], gs_max_far[idx + 68u]));
    const float min_coc = min(min(gs_min_coc[idx], gs_min_coc[idx + 4u]), min(gs_min_coc[idx + 64u], gs_min_coc[idx + 68u]));
    const uint2 dst = id.xy >> 3u;
    if (pyramid_mips > 3u && all(dst < (alloc_half_size >> 3u))) {
      far_mip3[dst] = f3;
      near_mip3[dst] = n3;
      coc_mip3[dst] = c3;
    }
    if (all(dst < tile_size)) {
      tile_coc[dst] = float4(max_near, max_far, min_coc, 0.0);
    }
    gs_far[idx] = f3;
    gs_near[idx] = n3;
    gs_coc[idx] = c3;
  }
  GroupMemoryBarrierWithGroupSync();

  if (pyramid_mips > 4u && idx == 0u) {
    float4 f4;
    float4 n4;
    float2 c4;
    ReducePyramidQuad(0u, 8u, 128u, 136u, f4, n4, c4);
    if (all(group_id.xy < (alloc_half_size >> 4u))) {
      far_mip4[group_id.xy] = f4;
      near_mip4[group_id.xy] = n4;
      coc_mip4[group_id.xy] = c4;
    }
  }
}
