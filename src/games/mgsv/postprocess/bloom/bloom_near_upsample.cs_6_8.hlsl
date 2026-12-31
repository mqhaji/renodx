// SPDX-License-Identifier: MIT

// Energy-conserving 4-tap tent upsample pyramid over the shared Block 2 linear
// HDR scene mips (1/2, 1/4, 1/8, 1/16) plus a 1/32 tail mip, fused in the
// final stage with the 384x216 FFT convolution + optical ghosts + wide veil.
//   stage 0: blend mip3 + Tent4Tap(near_scratch mip3) -> near_scratch mip2 (1/16)
//   stage 1: blend mip2 + Tent4Tap(near_scratch mip2) -> near_scratch mip1 (1/8)
//   stage 2: blend mip1 + Tent4Tap(near_scratch mip1) -> near_scratch mip0 (1/4)
//   stage 3: blend mip0 + Tent4Tap(near_scratch mip0) and fuse with cubic
//            B-spline sampled FFT result + motion-reprojected temporal EMA ->
//            half-res shared bloom output and ping-pong history

cbuffer BloomNearConstants : register(b0) {
  uint2 dst_size;
  uint2 fine_size;
  uint2 coarse_size;
  uint stage;
  float blend_weight;
  float scatter_weight;
  uint2 fft_size;
  uint history_valid;
  float2 current_jitter_uv;
  float exposure_ratio;
  float padding;
}

Texture2D<float4> src_fine : register(t0);
Texture2D<float4> src_coarse : register(t1);
Texture2D<float4> src_fft : register(t2);
Texture2D<float2> motion_vectors : register(t3);
Texture2D<float4> history_prev : register(t4);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> dst_out : register(u0);
RWTexture2D<float4> history_next : register(u1);

float3 Sanitize(float3 c) {
  return all(isfinite(c)) ? max(0.0f, c) : 0.0f;
}

// Exact 9-tap [1,2,1;2,4,2;1,2,1]/16 tent filter evaluated with 4 hardware
// bilinear taps offset by half a source texel.
float3 Tent4Tap(Texture2D<float4> tex, float2 uv, float2 inv_size) {
  const float2 d = 0.5f * inv_size;
  float3 sum = 0.0f;
  sum += Sanitize(tex.SampleLevel(linear_clamp, uv + float2(-d.x, -d.y), 0.0f).rgb);
  sum += Sanitize(tex.SampleLevel(linear_clamp, uv + float2(d.x, -d.y), 0.0f).rgb);
  sum += Sanitize(tex.SampleLevel(linear_clamp, uv + float2(-d.x, d.y), 0.0f).rgb);
  sum += Sanitize(tex.SampleLevel(linear_clamp, uv + float2(d.x, d.y), 0.0f).rgb);
  return sum * 0.25f;
}

float4 SampleCubicBSpline(Texture2D<float4> source, float2 uv, uint2 work_size_u) {
  const float2 work_size = float2(work_size_u);
  const float2 position = uv * work_size - 0.5f;
  const float2 base = floor(position);
  const float2 fraction = position - base;
  const float2 inverse_fraction = 1.0f - fraction;
  const float2 squared = fraction * fraction;
  const float2 cubed = squared * fraction;
  const float2 w0 = inverse_fraction * inverse_fraction * inverse_fraction / 6.0f;
  const float2 w1 = (3.0f * cubed - 6.0f * squared + 4.0f) / 6.0f;
  const float2 w2 = (-3.0f * cubed + 3.0f * squared + 3.0f * fraction + 1.0f) / 6.0f;
  const float2 w3 = cubed / 6.0f;
  const float2 lower_weight = w0 + w1;
  const float2 upper_weight = w2 + w3;
  const float2 lower_uv = (base - 0.5f + w1 / lower_weight) / work_size;
  const float2 upper_uv = (base + 1.5f + w3 / upper_weight) / work_size;
  const float4 a = source.SampleLevel(linear_clamp, lower_uv, 0.0f);
  const float4 b = source.SampleLevel(linear_clamp, float2(upper_uv.x, lower_uv.y), 0.0f);
  const float4 c = source.SampleLevel(linear_clamp, float2(lower_uv.x, upper_uv.y), 0.0f);
  const float4 d = source.SampleLevel(linear_clamp, upper_uv, 0.0f);
  return lerp(lerp(a, b, upper_weight.x), lerp(c, d, upper_weight.x), upper_weight.y);
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= dst_size.x || id.y >= dst_size.y) return;

  const float2 uv = (float2(id.xy) + 0.5f) * rcp(float2(dst_size));
  const float3 fine = Tent4Tap(src_fine, uv, rcp(float2(fine_size)));
  const float3 coarse = Tent4Tap(src_coarse, uv, rcp(float2(coarse_size)));
  const float3 near_glare = lerp(fine, coarse, blend_weight);

  if (stage < 3u) {
    const float max_c = max(max(near_glare.r, max(near_glare.g, near_glare.b)), 1.0e-20f);
    dst_out[id.xy] = float4(near_glare * min(1.0f, 65504.0f / max_c), 1.0f);
    return;
  }

  const float4 fft_val = SampleCubicBSpline(src_fft, uv, fft_size);
  const float3 fft_rgb = Sanitize(fft_val.rgb);
  const float near_share = isfinite(fft_val.a) ? saturate(fft_val.a) : 0.0f;
  float3 fused = fft_rgb + near_glare * near_share;
  if (history_valid != 0u) {
    const float2 mv = motion_vectors.SampleLevel(linear_clamp, saturate(uv + current_jitter_uv), 0.0f);
    const float2 prev_uv = uv + mv;
    if (all(isfinite(prev_uv)) && all(prev_uv >= 0.0f) && all(prev_uv <= 1.0f)) {
      const float3 hist = Sanitize(history_prev.SampleLevel(linear_clamp, prev_uv, 0.0f).rgb) * exposure_ratio;
      const float motion_px = length(mv * float2(dst_size));
      const float lum_curr = dot(fused, float3(0.2126f, 0.7152f, 0.0722f));
      const float lum_hist = dot(hist, float3(0.2126f, 0.7152f, 0.0722f));
      const float flash_boost = smoothstep(6.0f, 20.0f, lum_curr / max(lum_hist, 0.05f));
      const float alpha = max(lerp(0.18f, 0.55f, saturate(motion_px / 18.0f)), lerp(0.18f, 0.65f, flash_boost));
      fused = lerp(hist, fused, alpha);
    }
  }
  const float max_c = max(max(fused.r, max(fused.g, fused.b)), 1.0e-20f);
  const float4 out_val = float4(fused * min(1.0f, 65504.0f / max_c), saturate(scatter_weight));
  dst_out[id.xy] = out_val;
  history_next[id.xy] = out_val;
}
