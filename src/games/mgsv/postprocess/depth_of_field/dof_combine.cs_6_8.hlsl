// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 4: full-res composite in-place onto encoded_scene_output.
// Sharp tiles return immediately without touching encoded_scene_output (zero
// full-res copy and zero bandwidth on in-focus regions).
Texture2D<float> scene_depth : register(t0);
Texture2D<float4> tile_dilated : register(t1);
Texture2D<float4> far_blur : register(t2);
Texture2D<float4> near_blur : register(t3);
RWTexture2D<float4> encoded_scene_output : register(u0);
SamplerState linear_clamp : register(s1);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= output_size)) return;

  const float4 tile = tile_dilated.Load(int3(id.xy / 16u, 0));
  if (tile.x <= smallest_blur_px && tile.y <= smallest_blur_px) return;

  const float4 encoded = encoded_scene_output[id.xy];
  const float3 sharp_linear = DecodeSceneLinear(encoded.rgb);
  const float raw_depth = scene_depth.Load(int3(id.xy, 0));
  const float signed_coc = ComputeSignedCocPx(raw_depth);

  const float2 uv = (float2(id.xy) + 0.5) * 0.5 * inv_half_size;
  const float2 tent = 0.5 * inv_half_size;

  float3 color = sharp_linear;
  if (tile.y > smallest_blur_px) {
    // CoC-aware bilateral 2x2 half-res upsample so foreground silhouettes and
    // mid-ground planes do not bleed into deeper background planes.
    const float far_blend = ComputeBlurMask(signed_coc);
    if (far_blend > 0.0) {
      const float2 half_pos = (float2(id.xy) + 0.5) * 0.5 - 0.5;
      const int2 base_h = int2(floor(half_pos));
      const float2 f = frac(half_pos);
      const int2 max_h = int2(half_size) - 1;
      const float pixel_half_coc = signed_coc * 0.5;
      float3 far_rgb_sum = 0.0;
      float far_w_sum = 0.0;
      [unroll] for (int dy = 0; dy <= 1; ++dy) {
        [unroll] for (int dx = 0; dx <= 1; ++dx) {
          const float4 s = far_blur.Load(int3(clamp(base_h + int2(dx, dy), 0, max_h), 0));
          if (s.a > 0.0) {
            const float bilin_w = ((dx == 0) ? (1.0 - f.x) : f.x) * ((dy == 0) ? (1.0 - f.y) : f.y);
            const float coc_ratio = min(s.a, pixel_half_coc) / max(max(s.a, pixel_half_coc), 1.0e-4);
            const float coc_w = smoothstep(0.55, 0.85, coc_ratio);
            const float w = bilin_w * coc_w;
            far_rgb_sum += s.rgb * w;
            far_w_sum += w;
          }
        }
      }
      if (far_w_sum > 1.0e-4) {
        color = lerp(sharp_linear, far_rgb_sum / far_w_sum, far_blend);
      }
    }
  }

  if (tile.x > smallest_blur_px) {
    const float4 near_0 = near_blur.SampleLevel(linear_clamp, uv + float2(-tent.x, -tent.y), 0.0);
    const float4 near_1 = near_blur.SampleLevel(linear_clamp, uv + float2(tent.x, -tent.y), 0.0);
    const float4 near_2 = near_blur.SampleLevel(linear_clamp, uv + float2(-tent.x, tent.y), 0.0);
    const float4 near_3 = near_blur.SampleLevel(linear_clamp, uv + float2(tent.x, tent.y), 0.0);
    const float near_a_sum = near_0.a + near_1.a + near_2.a + near_3.a;
    if (near_a_sum > 1.0e-4) {
      const float3 near_rgb_sum = near_0.rgb + near_1.rgb + near_2.rgb + near_3.rgb;
      float near_alpha = 0.25 * near_a_sum;
      if (signed_coc < -smallest_blur_px) {
        near_alpha = max(near_alpha, ComputeBlurMask(-signed_coc));
      }
      color = lerp(color, near_rgb_sum / near_a_sum, saturate(near_alpha));
    }
  }

  encoded_scene_output[id.xy] = float4(EncodeSceneSrgb(color), encoded.a);
}
