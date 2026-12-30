// SPDX-License-Identifier: MIT

#include "bloom_fft_common.hlsli"

// Exact area-weighted box downsample of the shared exposed scene_pyramid mip 1
// (falling back to mip 0 at intermediate resolutions and linear_scene below
// 768x432) into the 384x216 FP32 active bloom buffer (mode 0), and 4-tap
// bilinear mip downsample for both the 7-mip defocused HDR ghost and wide-veil
// chain and the 1/32 near-glare tail mip (mode 1).

cbuffer BloomDownsampleConstants : register(b0) {
  uint2 input_size;
  float post_scene_exposure_scale;
  uint downsample_mode;
}

Texture2D<float4> linear_scene : register(t0);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> downsampled : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (downsample_mode == 1u) {
    if (id.x >= input_size.x || id.y >= input_size.y) return;
    const float2 inv_dst = rcp(float2(input_size));
    const float2 uv = (float2(id.xy) + 0.5f) * inv_dst;
    const float2 d = 0.25f * inv_dst;
    const float3 c0 = linear_scene.SampleLevel(linear_clamp, uv + float2(-d.x, -d.y), 0.0f).rgb;
    const float3 c1 = linear_scene.SampleLevel(linear_clamp, uv + float2(d.x, -d.y), 0.0f).rgb;
    const float3 c2 = linear_scene.SampleLevel(linear_clamp, uv + float2(-d.x, d.y), 0.0f).rgb;
    const float3 c3 = linear_scene.SampleLevel(linear_clamp, uv + float2(d.x, d.y), 0.0f).rgb;
    float3 sum = 0.0f;
    sum += all(isfinite(c0)) ? max(0.0f, c0) : 0.0f;
    sum += all(isfinite(c1)) ? max(0.0f, c1) : 0.0f;
    sum += all(isfinite(c2)) ? max(0.0f, c2) : 0.0f;
    sum += all(isfinite(c3)) ? max(0.0f, c3) : 0.0f;
    downsampled[id.xy] = float4(sum * 0.25f, 1.0f);
    return;
  }

  if (id.x >= BLOOM_ACTIVE_WIDTH || id.y >= BLOOM_ACTIVE_HEIGHT) return;

  const float2 inv_input = rcp(float2(input_size));
  const float2 scale = float2(input_size) / float2(BLOOM_ACTIVE_WIDTH, BLOOM_ACTIVE_HEIGHT);
  const float2 begin = float2(id.xy) * scale;
  const float2 end = float2(id.xy + 1u) * scale;
  const int y0 = int(floor(begin.y));
  const int y1 = int(ceil(end.y));
  const int x0 = int(floor(begin.x));
  const int x1 = int(ceil(end.x));

  float3 sum = 0.0f;
  float weight_sum = 0.0f;
  [loop] for (int y = y0; y < y1; y += 2) {
    const float wy0 = max(0.0f, min(end.y, float(y + 1)) - max(begin.y, float(y)));
    const float wy1 = (y + 1 < y1) ? max(0.0f, min(end.y, float(y + 2)) - max(begin.y, float(y + 1))) : 0.0f;
    const float wy = wy0 + wy1;
    const float sy = (float(y) + 0.5f + (wy > 0.0f ? wy1 / wy : 0.0f)) * inv_input.y;
    [loop] for (int x = x0; x < x1; x += 2) {
      const float wx0 = max(0.0f, min(end.x, float(x + 1)) - max(begin.x, float(x)));
      const float wx1 = (x + 1 < x1) ? max(0.0f, min(end.x, float(x + 2)) - max(begin.x, float(x + 1))) : 0.0f;
      const float wx = wx0 + wx1;
      const float w = wx * wy;
      const float sx = (float(x) + 0.5f + (wx > 0.0f ? wx1 / wx : 0.0f)) * inv_input.x;
      const float3 c = linear_scene.SampleLevel(linear_clamp, float2(sx, sy), 0.0f).rgb;
      if (all(isfinite(c))) {
        sum += max(0.0f, c) * w;
      }
      weight_sum += w;
    }
  }

  downsampled[id.xy] = float4((sum / max(weight_sum, 1.0e-8f)) * post_scene_exposure_scale, 1.0f);
}
