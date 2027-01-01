// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 1: one dispatch builds the premultiplied near/far pyramids, metadata and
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

groupshared float3 gs_moment[64];
groupshared float4 gs_far[64];
groupshared float4 gs_near[64];
groupshared float2 gs_coc[64];
groupshared float gs_max_near[64];
groupshared float gs_max_far[64];
groupshared float gs_min_coc[64];

// Apply inverse disc area once per source. Use diameter squared so the
// multiplier never exceeds one, even for very bright FP16 highlights.
float4 BakeDisc(float4 source, float radius) {
  return source / max(4.0 * radius * radius, 1.0);
}

// A mixed texel needs both radii and both coverages. With full coverage in
// one layer, the magnitude of its baked alpha already gives 1 / diameter^2.
// Mark it negative and use the two radius channels for the light centroid.
// Sub-texel discs below the area floor still need their actual radius.
void StoreMip(RWTexture2D<float4> far_out, RWTexture2D<float4> near_out,
              RWTexture2D<float2> metadata, uint2 dst, float4 far_source, float4 near_source,
              float2 coc, float3 moment, float2 origin, float scale) {
  const float2 radii = coc / scale;
  const bool full_far = far_source.a == 1.0 && radii.x >= 0.5;
  const bool full_near = near_source.a == 1.0 && radii.y >= 0.5;
  if (full_far) far_source.a = -1.0;
  if (full_near) near_source.a = -1.0;
  far_out[dst] = BakeDisc(far_source, radii.x);
  near_out[dst] = BakeDisc(near_source, radii.y);
  const float2 center = origin + 0.5 * scale;
  const float2 offset = moment.z > 0.0 ? (moment.xy / moment.z - center) / scale : 0.0;
  metadata[dst] = (full_far || full_near) ? offset : radii;
}

void ReducePyramidQuad(uint i0, uint i1, uint i2, uint i3,
                       out float4 f_out, out float4 n_out, out float2 c_out) {
  gs_moment[i0] += gs_moment[i1] + gs_moment[i2] + gs_moment[i3];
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
  const uint idx = (gtid.y >> 1u) * 8u + (gtid.x >> 1u);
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
  float local_min_far = 256.0;
  float local_min_coc = 256.0;
  // Output-pixel moments keep a one-pixel highlight move from snapping to the
  // half-resolution grid before the coarser mips store a centroid.
  float3 moment = 0.0;

  [unroll] for (int dy = 0; dy <= 1; ++dy) {
    [unroll] for (int dx = 0; dx <= 1; ++dx) {
      const int2 px = min(base_px + int2(dx, dy), max_px);
      const float raw_depth = scene_depth.Load(int3(px, 0));
      const float coc = ComputeSignedCocPx(raw_depth);
      const float3 lin = max(linear_scene.Load(int3(px, 0)).rgb, 0.0);
      const float luma = dot(lin, float3(0.2126, 0.7152, 0.0722));

      if (in_half) {
        local_min_coc = min(local_min_coc, coc);
      }
      if (coc > smallest_blur_px) {
        const float w = ComputeBlurMask(coc);
        if (in_half) {
          local_max_far = max(local_max_far, coc);
        }
        local_min_far = min(local_min_far, coc);
        far_premul += lin * w;
        far_cov += w;
        far_coc_sum += coc * w;
        moment += float3((float2(px) + 0.5) * 0.5, 1.0) * w * luma;
      } else if (-coc > smallest_blur_px) {
        const float n = -coc;
        const float w = ComputeBlurMask(n);
        if (in_half) {
          local_max_near = max(local_max_near, n);
        }
        near_premul += lin * w;
        near_cov += w;
        near_coc_max = max(near_coc_max, n);
        moment += float3((float2(px) + 0.5) * 0.5, 1.0) * w * luma;
      }
    }
  }

  const float4 f0 = float4(far_premul * 0.25, far_cov * 0.25);
  const float4 n0 = float4(near_premul * 0.25, near_cov * 0.25);
  // A closer far sample keeps more of its own radius, so a thin wire is not
  // blurred with the larger background CoC. Half the blend keeps edge motion stable.
  const float far_avg = (far_cov > 1.0e-5) ? (far_coc_sum / far_cov) : 0.0;
  const float far_coc = (far_cov > 1.0e-5) ? lerp(far_avg, local_min_far, 0.5) : 0.0;
  const float2 c0 = float2(far_coc * 0.5, near_coc_max * 0.5);

  if (all(id.xy < alloc_half_size)) {
    far_mip0[id.xy] = BakeDisc(f0, c0.x);
    near_mip0[id.xy] = BakeDisc(n0, c0.y);
    coc_mip0[id.xy] = c0;
  }

  // Reduce the first 2x2 quad in registers. Share the moment across layers
  // since only a fully covered layer stores a centroid.
  const float4 f_pair = f0 + QuadReadAcrossX(f0);
  const float4 n_pair = n0 + QuadReadAcrossX(n0);
  const float4 f1 = 0.25 * (f_pair + QuadReadAcrossY(f_pair));
  const float4 n1 = 0.25 * (n_pair + QuadReadAcrossY(n_pair));
  const float3 moment_pair = moment + QuadReadAcrossX(moment);
  const float3 moment1 = moment_pair + QuadReadAcrossY(moment_pair);
  const float weighted_coc = c0.x * f0.a;
  const float weighted_pair = weighted_coc + QuadReadAcrossX(weighted_coc);
  const float weighted_sum = weighted_pair + QuadReadAcrossY(weighted_pair);
  const float3 bounds = float3(local_max_near, local_max_far, c0.y);
  const float3 pair = max(bounds, QuadReadAcrossX(bounds));
  const float3 maximum = max(pair, QuadReadAcrossY(pair));
  const float min_pair = min(local_min_coc, QuadReadAcrossX(local_min_coc));
  const float min_coc = min(min_pair, QuadReadAcrossY(min_pair));

  if (((gtid.x | gtid.y) & 1u) == 0u) {
    const float2 c1 = float2(f1.a > 2.5e-6 ? 0.25 * weighted_sum / f1.a : 0.0, maximum.z);
    gs_moment[idx] = moment1;
    const uint2 dst = id.xy >> 1u;
    if (all(dst < (alloc_half_size >> 1u))) {
      StoreMip(far_mip1, near_mip1, coc_mip1, dst, f1, n1, c1, moment1, float2(id.xy), 2.0);
    }
    gs_far[idx] = f1;
    gs_near[idx] = n1;
    gs_coc[idx] = c1;
    gs_max_near[idx] = maximum.x;
    gs_max_far[idx] = maximum.y;
    gs_min_coc[idx] = min_coc;
  }
  GroupMemoryBarrierWithGroupSync();

  // Keep reducing for tile bounds even when this mip is not written.
  if (((gtid.x | gtid.y) & 3u) == 0u) {
    float4 f2;
    float4 n2;
    float2 c2;
    ReducePyramidQuad(idx, idx + 1u, idx + 8u, idx + 9u, f2, n2, c2);
    const float max_near = max(max(gs_max_near[idx], gs_max_near[idx + 1u]), max(gs_max_near[idx + 8u], gs_max_near[idx + 9u]));
    const float max_far = max(max(gs_max_far[idx], gs_max_far[idx + 1u]), max(gs_max_far[idx + 8u], gs_max_far[idx + 9u]));
    const float min_coc = min(min(gs_min_coc[idx], gs_min_coc[idx + 1u]), min(gs_min_coc[idx + 8u], gs_min_coc[idx + 9u]));
    const uint2 dst = id.xy >> 2u;
    if (pyramid_mips > 2u && all(dst < (alloc_half_size >> 2u))) {
      StoreMip(far_mip2, near_mip2, coc_mip2, dst, f2, n2, c2, gs_moment[idx], float2(id.xy), 4.0);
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
    ReducePyramidQuad(idx, idx + 2u, idx + 16u, idx + 18u, f3, n3, c3);
    const float max_near = max(max(gs_max_near[idx], gs_max_near[idx + 2u]), max(gs_max_near[idx + 16u], gs_max_near[idx + 18u]));
    const float max_far = max(max(gs_max_far[idx], gs_max_far[idx + 2u]), max(gs_max_far[idx + 16u], gs_max_far[idx + 18u]));
    const float min_coc = min(min(gs_min_coc[idx], gs_min_coc[idx + 2u]), min(gs_min_coc[idx + 16u], gs_min_coc[idx + 18u]));
    const uint2 dst = id.xy >> 3u;
    if (pyramid_mips > 3u && all(dst < (alloc_half_size >> 3u))) {
      StoreMip(far_mip3, near_mip3, coc_mip3, dst, f3, n3, c3, gs_moment[idx], float2(id.xy), 8.0);
    }
    if (all(dst < tile_size)) {
      tile_coc[dst] = float4(max_near, max_far, min_coc, 0.0);
    }
    gs_far[idx] = f3;
    gs_near[idx] = n3;
    gs_coc[idx] = c3;
  }
  GroupMemoryBarrierWithGroupSync();

  if (pyramid_mips > 4u && all(gtid.xy == 0u)) {
    float4 f4;
    float4 n4;
    float2 c4;
    ReducePyramidQuad(0u, 4u, 32u, 36u, f4, n4, c4);
    if (all(group_id.xy < (alloc_half_size >> 4u))) {
      StoreMip(far_mip4, near_mip4, coc_mip4, group_id.xy, f4, n4, c4, gs_moment[idx], float2(group_id.xy * 16u), 16.0);
    }
  }
}
