/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

// Enhanced bloom helpers: the native working-region size and the cubic B-spline
// filters used by the bloom reduction and by the final reconstruction in Tonemap.
#ifndef SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_HLSLI_
#define SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_HLSLI_

#include "../../shared.h"

static const uint2 BLOOM_WORK_SIZE = uint2(246u, 138u);

// Integral of a cubic B-spline. Its spread stays consistent between grid cells.
float BloomCubicIntegral(float position) {
  const float distance = abs(position);
  const float inner = saturate(distance);
  const float inner_cubed = inner * inner * inner;
  const float inner_area = 0.5f + inner * (2.f / 3.f) + inner_cubed * (inner * 0.125f - 1.f / 3.f);
  const float tail = saturate(2.f - distance);
  const float tail_squared = tail * tail;
  const float outer_area = 1.f - tail_squared * tail_squared / 24.f;
  const float positive_area = (distance < 1.f ? inner_area : outer_area);
  return (position < 0.f ? 1.f - positive_area : positive_area);
}

float3 SampleEnhancedBloom(Texture2D<float4> source, SamplerState linear_sampler, float2 uv) {
  const float2 work_size = float2(BLOOM_WORK_SIZE);
  // The native final copy maps working texel i to output UV (i + 1) / work_size.
  const float2 position = uv * work_size - 1.f;
  const float2 base = floor(position);
  const float2 fraction = position - base;
  const float2 inverse_fraction = 1.f - fraction;
  const float2 squared = fraction * fraction;
  const float2 cubed = squared * fraction;
  const float2 w0 = inverse_fraction * inverse_fraction * inverse_fraction / 6.f;
  const float2 w1 = (3.f * cubed - 6.f * squared + 4.f) / 6.f;
  const float2 w2 = (-3.f * cubed + 3.f * squared + 3.f * fraction + 1.f) / 6.f;
  const float2 w3 = cubed / 6.f;
  const float2 lower_weight = w0 + w1;
  const float2 upper_weight = w2 + w3;
  const float2 lower_uv = (base + w1 / lower_weight) / work_size;
  const float2 upper_uv = (base + 2.f + w3 / upper_weight) / work_size;
  // Positive cubic B-spline weights smooth the coarse grid without ringing.
  const float3 a = source.SampleLevel(linear_sampler, lower_uv, 0.f).rgb;
  const float3 b = source.SampleLevel(linear_sampler, float2(upper_uv.x, lower_uv.y), 0.f).rgb;
  const float3 c = source.SampleLevel(linear_sampler, float2(lower_uv.x, upper_uv.y), 0.f).rgb;
  const float3 d = source.SampleLevel(linear_sampler, upper_uv, 0.f).rgb;
  return lerp(lerp(a, b, upper_weight.x), lerp(c, d, upper_weight.x), upper_weight.y);
}

float4 SampleFftBloom(Texture2D<float4> source, SamplerState linear_sampler, float2 uv, uint2 work_size_u) {
  const float2 work_size = float2(work_size_u);
  const float2 position = uv * work_size - 0.5f;
  const float2 base = floor(position);
  const float2 fraction = position - base;
  const float2 inverse_fraction = 1.f - fraction;
  const float2 squared = fraction * fraction;
  const float2 cubed = squared * fraction;
  const float2 w0 = inverse_fraction * inverse_fraction * inverse_fraction / 6.f;
  const float2 w1 = (3.f * cubed - 6.f * squared + 4.f) / 6.f;
  const float2 w2 = (-3.f * cubed + 3.f * squared + 3.f * fraction + 1.f) / 6.f;
  const float2 w3 = cubed / 6.f;
  const float2 lower_weight = w0 + w1;
  const float2 upper_weight = w2 + w3;
  const float2 lower_uv = (base - 0.5f + w1 / lower_weight) / work_size;
  const float2 upper_uv = (base + 1.5f + w3 / upper_weight) / work_size;
  const float4 a = source.SampleLevel(linear_sampler, lower_uv, 0.f);
  const float4 b = source.SampleLevel(linear_sampler, float2(upper_uv.x, lower_uv.y), 0.f);
  const float4 c = source.SampleLevel(linear_sampler, float2(lower_uv.x, upper_uv.y), 0.f);
  const float4 d = source.SampleLevel(linear_sampler, upper_uv, 0.f);
  return lerp(lerp(a, b, upper_weight.x), lerp(c, d, upper_weight.x), upper_weight.y);
}

// Blends the Enhanced bloom into the encoded scene, in linear light. Uses the
// D3D12 FFT convolution result when bound at t8 (alpha carries scatter weight),
// otherwise the game-chain copy.
float3 BlendEnhancedBloom(float3 scene, Texture2D<float4> bloom, Texture2D<float4> fft_bloom, SamplerState linear_sampler, float2 uv) {
  [branch]  // Zero strength also skips the four reconstruction samples.
  if (CUSTOM_BLOOM_STRENGTH != 0.f) {
    uint fft_width = 0u;
    uint fft_height = 0u;
    fft_bloom.GetDimensions(fft_width, fft_height);
    const bool use_fft = (fft_width > 1u && fft_height > 1u);
    if (use_fft) {
      const float4 filtered = SampleFftBloom(fft_bloom, linear_sampler, uv, uint2(fft_width, fft_height));
      scene = renodx::color::srgb::EncodeSafe(lerp(renodx::color::srgb::DecodeSafe(scene), filtered.rgb, CUSTOM_BLOOM_STRENGTH * saturate(filtered.a)));
    } else {
      const float3 filtered_light = SampleEnhancedBloom(bloom, linear_sampler, uv);
      scene = renodx::color::srgb::EncodeSafe(lerp(renodx::color::srgb::DecodeSafe(scene), filtered_light, CUSTOM_BLOOM_STRENGTH * 0.1f));
    }
  }
  return scene;
}

#endif
