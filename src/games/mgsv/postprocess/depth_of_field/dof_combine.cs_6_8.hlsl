// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 4: composite the linear working image, then encode once into the game
// scene. Sharp tiles still write, because this pass also owns the encode.
Texture2D<float> scene_depth : register(t0);
Texture2D<float4> tile_dilated : register(t1);
Texture2D<float4> far_blur : register(t2);
Texture2D<float4> near_blur : register(t3);
Texture2D<float4> linear_scene : register(t4);
Texture2D<float4> scene_alpha_input : register(t5);
RWTexture2D<float4> encoded_scene_output : register(u0);
SamplerState linear_clamp : register(s1);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= output_size)) return;

  float3 color = max(linear_scene.Load(int3(id.xy, 0)).rgb, 0.0);
  const float4 tile = tile_dilated.Load(int3(id.xy / 16u, 0));
  if (tile.x > smallest_blur_px || tile.y > smallest_blur_px) {
    const float signed_coc = ComputeSignedCocPx(scene_depth.Load(int3(id.xy, 0)));
    const float2 uv = (float2(id.xy) + 0.5) * 0.5 * inv_half_size;
    const float2 tent = 0.5 * inv_half_size;

    if (tile.y > smallest_blur_px) {
      const float far_blend = ComputeBlurMask(signed_coc);
      if (far_blend > 0.0) {
        // Coverage-weighted 2x2 upsample so empty neighbors do not pull the
        // far blur toward black.
        const float2 half_pos = (float2(id.xy) + 0.5) * 0.5 - 0.5;
        const int2 base = int2(floor(half_pos));
        const float2 frac_pos = frac(half_pos);
        const int2 max_half = int2(half_size) - 1;
        float3 far_rgb = 0.0;
        float far_weight = 0.0;
        [unroll] for (int dy = 0; dy <= 1; ++dy) {
          [unroll] for (int dx = 0; dx <= 1; ++dx) {
            const float4 sample = far_blur.Load(int3(clamp(base + int2(dx, dy), 0, max_half), 0));
            if (sample.a > 0.0) {
              const float bilinear = ((dx == 0) ? (1.0 - frac_pos.x) : frac_pos.x) * ((dy == 0) ? (1.0 - frac_pos.y) : frac_pos.y);
              const float weight = bilinear * sample.a;
              far_rgb += sample.rgb * weight;
              far_weight += weight;
            }
          }
        }
        if (far_weight > 1.0e-4) {
          color = lerp(color, far_rgb / far_weight, far_blend);
        }
      }
    }

    if (tile.x > smallest_blur_px) {
      const float4 near_0 = near_blur.SampleLevel(linear_clamp, uv + float2(-tent.x, -tent.y), 0.0);
      const float4 near_1 = near_blur.SampleLevel(linear_clamp, uv + float2(tent.x, -tent.y), 0.0);
      const float4 near_2 = near_blur.SampleLevel(linear_clamp, uv + float2(-tent.x, tent.y), 0.0);
      const float4 near_3 = near_blur.SampleLevel(linear_clamp, uv + float2(tent.x, tent.y), 0.0);
      const float near_coverage = near_0.a + near_1.a + near_2.a + near_3.a;
      if (near_coverage > 1.0e-4) {
        const float3 near_rgb = near_0.rgb + near_1.rgb + near_2.rgb + near_3.rgb;
        float near_alpha = 0.25 * near_coverage;
        if (signed_coc < -smallest_blur_px) {
          near_alpha = max(near_alpha, ComputeBlurMask(-signed_coc));
        }
        color = lerp(color, near_rgb / near_coverage, saturate(near_alpha));
      }
    }
  }

  uint input_width;
  uint input_height;
  scene_alpha_input.GetDimensions(input_width, input_height);
  float raw_alpha;
  if (input_width == output_size.x && input_height == output_size.y) {
    raw_alpha = scene_alpha_input.Load(int3(id.xy, 0)).a;
  } else {
    const float2 input_uv = (float2(id.xy) + 0.5) * inv_output_size + jitter_uv;
    raw_alpha = scene_alpha_input.SampleLevel(linear_clamp, input_uv, 0.0).a;
  }
  const float3 safe = all(isfinite(color)) ? min(color, 65504.0) : 0.0;
  encoded_scene_output[id.xy] = float4(renodx::color::srgb::Encode(safe), isfinite(raw_alpha) ? raw_alpha : 0.0);
}
