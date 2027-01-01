#include "../shared.h"
#include "prepare_constants.hlsli"

// Encodes the linear scene and restores the game's alpha. prepare_padding.x is
// 1 when the input is already the exposed working image, so exposure and rain
// are not applied again. Enhanced DoF skips this pass and encodes itself.
Texture2D<float4> linear_reconstruction : register(t0);
Texture2D<float4> scene_alpha_input : register(t1);
Texture2D<float4> rain_layer_input : register(t2);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> encoded_scene_output : register(u0);

[numthreads(8, 8, 1)] void main(uint3 dispatch_thread_id : SV_DispatchThreadID) {
  uint width;
  uint height;
  encoded_scene_output.GetDimensions(width, height);
  if (dispatch_thread_id.x >= width || dispatch_thread_id.y >= height) return;

  const uint2 pixel = dispatch_thread_id.xy;
  const float3 raw_linear = linear_reconstruction.Load(int3(pixel, 0)).rgb;
  const bool already_exposed = prepare_padding.x > 0.5f;
  const float3 scaled_linear = already_exposed ? raw_linear : (raw_linear * post_scene_exposure_scale);
  const float3 linear_color = all(isfinite(scaled_linear)) ? min(max(0.f.xxx, scaled_linear), 65504.f) : 0.f.xxx;
  float3 encoded_color = renodx::color::srgb::Encode(linear_color);
  if (!already_exposed) {
    uint rain_w = 0u;
    uint rain_h = 0u;
    rain_layer_input.GetDimensions(rain_w, rain_h);
    if (rain_w > 0u && rain_h > 0u) {
      const float2 rain_uv = (float2(pixel) + 0.5f) * rcp(float2(width, height)) + current_jitter_uv;
      const float3 rain_encoded = rain_layer_input.SampleLevel(linear_clamp, rain_uv, 0.0f).rgb;
      if (all(isfinite(rain_encoded))) {
        encoded_color = min(encoded_color + max(0.f.xxx, rain_encoded), 65504.f);
      }
    }
  }

  uint input_width;
  uint input_height;
  scene_alpha_input.GetDimensions(input_width, input_height);
  float raw_alpha;
  if (input_width == width && input_height == height) {
    raw_alpha = scene_alpha_input.Load(int3(pixel, 0)).a;
  } else {
    const float2 input_uv = (float2(pixel) + 0.5f) * rcp(float2(width, height)) + current_jitter_uv;
    raw_alpha = scene_alpha_input.SampleLevel(linear_clamp, input_uv, 0.0f).a;
  }
  const float scene_alpha = isfinite(raw_alpha) ? raw_alpha : 0.f;
  encoded_scene_output[pixel] = float4(encoded_color, scene_alpha);
}
