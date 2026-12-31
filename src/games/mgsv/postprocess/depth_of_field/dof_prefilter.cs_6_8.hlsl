// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 1: half-res CoC-weighted near/far prefilter + 16x16 full-res tile CoC
// bounds. Each thread processes one 2x2 full-res quad; each 8x8 group covers
// one 16x16 full-res tile.
Texture2D<float4> encoded_scene : register(t0);
Texture2D<float> scene_depth : register(t1);
RWTexture2D<float4> far_half : register(u0);
RWTexture2D<float4> near_half : register(u1);
RWTexture2D<float4> tile_coc : register(u2);

groupshared float gs_max_near[64];
groupshared float gs_max_far[64];
groupshared float gs_min_coc[64];

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex) {
  float local_max_near = 0.0;
  float local_max_far = 0.0;
  float local_min_coc = 256.0;

  if (all(id.xy < half_size)) {
    const int2 max_px = int2(output_size) - 1;
    const int2 base_px = int2(id.xy * 2u);

    float3 far_sum = 0.0;
    float far_w_sum = 0.0;
    float far_coc_w_sum = 0.0;
    float far_coc_sum = 0.0;

    float3 near_sum = 0.0;
    float near_w_sum = 0.0;
    float near_coc_max = 0.0;

    [unroll] for (int dy = 0; dy <= 1; ++dy) {
      [unroll] for (int dx = 0; dx <= 1; ++dx) {
        const int2 px = min(base_px + int2(dx, dy), max_px);
        const float raw_depth = scene_depth.Load(int3(px, 0));
        const float coc = ComputeSignedCocPx(raw_depth);
        // Hue-preserving highlight clamp matching MGSV's DAT_142106d40 = 32.0
        // limit to suppress firefly spikes without shifting highlight ratios.
        float3 lin = DecodeSceneLinear(encoded_scene.Load(int3(px, 0)).rgb);
        const float peak = max(lin.r, max(lin.g, lin.b));
        if (peak > 32.0) {
          lin *= (32.0 / peak);
        }

        local_min_coc = min(local_min_coc, coc);
        if (coc > smallest_blur_px) {
          const float w = ComputeBlurMask(coc);
          local_max_far = max(local_max_far, coc);
          far_sum += lin * w;
          far_w_sum += w;
          far_coc_sum += coc * w;
          far_coc_w_sum += w;
        } else if (-coc > smallest_blur_px) {
          const float n = -coc;
          const float w = ComputeBlurMask(n);
          local_max_near = max(local_max_near, n);
          near_sum += lin * w;
          near_w_sum += w;
          near_coc_max = max(near_coc_max, n);
        }
      }
    }

    far_half[id.xy] = (far_w_sum > 0.0)
                          ? float4(far_sum / far_w_sum, (far_coc_sum / far_coc_w_sum) * 0.5)
                          : float4(0.0, 0.0, 0.0, 0.0);

    near_half[id.xy] = (near_w_sum > 0.0)
                           ? float4(near_sum / near_w_sum, near_coc_max * 0.5)
                           : float4(0.0, 0.0, 0.0, 0.0);
  }

  gs_max_near[group_index] = local_max_near;
  gs_max_far[group_index] = local_max_far;
  gs_min_coc[group_index] = local_min_coc;
  GroupMemoryBarrierWithGroupSync();

  [unroll] for (uint stride = 32u; stride > 0u; stride >>= 1u) {
    if (group_index < stride) {
      gs_max_near[group_index] = max(gs_max_near[group_index], gs_max_near[group_index + stride]);
      gs_max_far[group_index] = max(gs_max_far[group_index], gs_max_far[group_index + stride]);
      gs_min_coc[group_index] = min(gs_min_coc[group_index], gs_min_coc[group_index + stride]);
    }
    GroupMemoryBarrierWithGroupSync();
  }

  if (group_index == 0u && all(group_id.xy < tile_size)) {
    tile_coc[group_id.xy] = float4(gs_max_near[0], gs_max_far[0], gs_min_coc[0], 0.0);
  }
}
