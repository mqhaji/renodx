// SPDX-License-Identifier: MIT
#include "../shared.h"

// Builds the Block 2 linear working image from the unexposed reconstruction
// output. Exposure is applied first. Rain is added in sRGB, then the result is
// decoded so bloom and Enhanced DoF share one exposed linear scene.
cbuffer WorkingImageConstants : register(b0) {
  float exposure_scale;
  float2 jitter_uv;
  uint has_rain_layer;
}

Texture2D<float4> linear_scene : register(t0);
Texture2D<float4> rain_layer_input : register(t1);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> working_image : register(u0);

[numthreads(8, 8, 1)] void main(uint3 dispatch_thread_id : SV_DispatchThreadID) {
  uint width;
  uint height;
  working_image.GetDimensions(width, height);
  if (dispatch_thread_id.x >= width || dispatch_thread_id.y >= height) return;

  const uint2 pixel = dispatch_thread_id.xy;
  const float4 source = linear_scene.Load(int3(pixel, 0));
  float3 linear_color = source.rgb * exposure_scale;
  linear_color = all(isfinite(linear_color)) ? clamp(linear_color, 0.0, 65504.0) : 0.0;
  if (has_rain_layer != 0u) {
    const float2 rain_uv = (float2(pixel) + 0.5) * rcp(float2(width, height)) + jitter_uv;
    const float3 rain_encoded = rain_layer_input.SampleLevel(linear_clamp, rain_uv, 0.0).rgb;
    if (all(isfinite(rain_encoded))) {
      const float3 encoded_color = min(renodx::color::srgb::Encode(linear_color) + max(rain_encoded, 0.0), 65504.0);
      linear_color = renodx::color::srgb::Decode(encoded_color);
    }
  }
  working_image[pixel] = float4(min(linear_color, 65504.0), source.a);
}
