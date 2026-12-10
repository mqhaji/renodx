// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// Turns NRD's denoised diffuse signal back into the trace result's packing
// for the application, on D3D12 at the diffuse lighting resolution. Its three
// outputs are the images D3D11 reads. NRD filters only
// the bounce light and visibility, so the GI's change with facing and the
// blocked share's direction come from the temporal pass's averages, scaled to
// NRD's results as that pass scales them when it clamps its history. Pixels
// NRD skipped keep the temporal pass's output, which is the trace result there.

#include "../../../shared.h"
#include "../indirect_diffuse.hlsli"
#include "../../../third_party/nrd/NRD.hlsli"

Texture2D<float4> denoised_signal : register(t0);
Texture2D<float4> history : register(t1);
Texture2D<float4> history_receiver : register(t2);
Texture2D<float4> history_direction : register(t3);
Texture2D<float4> history_occlusion_direction : register(t4);
RWTexture2D<float4> result_output : register(u0);
RWTexture2D<float4> direction_output : register(u1);
RWTexture2D<float4> occlusion_direction_output : register(u2);

cbuffer DenoiserConstants : register(b2) {
  row_major float3x4 view_to_world;
  // Bit 1: NRD did not run, so every pixel keeps the temporal pass's output.
  uint denoiser_flags;
}

[numthreads(8, 8, 1)]
void main(uint3 thread_id: SV_DispatchThreadID) {
  const int2 lighting_pixel = int2(thread_id.xy);
  uint lighting_width, lighting_height;
  history.GetDimensions(lighting_width, lighting_height);
  if (any(lighting_pixel >= int2(lighting_width, lighting_height))) return;
  const float4 held = history.Load(int3(lighting_pixel, 0));
  const float4 held_direction = history_direction.Load(int3(lighting_pixel, 0));
  const float4 held_occlusion_direction = history_occlusion_direction.Load(int3(lighting_pixel, 0));
  const float4 denoised = REBLUR_BackEnd_UnpackRadianceAndNormHitDist(denoised_signal.Load(int3(lighting_pixel, 0)));
  // The temporal pass records a zero receiver depth where it had no usable
  // result, which are the pixels NRD skipped.
  if ((denoiser_flags & 2u) != 0u || !(history_receiver.Load(int3(lighting_pixel, 0)).x > 0.0) || any(!isfinite(denoised))) {
    result_output[lighting_pixel] = held;
    direction_output[lighting_pixel] = held_direction;
    occlusion_direction_output[lighting_pixel] = held_occlusion_direction;
    return;
  }
  const float visibility = saturate(denoised.a);
  result_output[lighting_pixel] = PackIndirectDiffuse(denoised.rgb, true, visibility, true);
  const float held_luminance = renodx::color::y::from::BT709(held.rgb);
  const float luminance = renodx::color::y::from::BT709(denoised.rgb);
  direction_output[lighting_pixel] = held_luminance > 1e-8 ? held_direction * (luminance / held_luminance) : float4(0.0, 0.0, 0.0, luminance);
  const float held_occlusion = 1.0 - held.a;
  occlusion_direction_output[lighting_pixel] = held_occlusion > 1e-6 ? held_occlusion_direction * ((1.0 - visibility) / held_occlusion) : held_occlusion_direction;
}
