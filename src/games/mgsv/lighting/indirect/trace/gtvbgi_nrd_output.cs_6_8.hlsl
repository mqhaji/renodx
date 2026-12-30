// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// Turns NRD's denoised diffuse signal back into the trace result's packing
// for the application, on D3D12 at the diffuse lighting resolution. Its three
// outputs are the images D3D11 reads. NRD filters the bounce light, which
// takes this frame's exposure again here, its visibility and the GI's change
// with facing; the blocked share's direction comes from the temporal pass's
// average, scaled to NRD's visibility as that pass scales it when it clamps
// its history. Pixels NRD skipped keep the temporal pass's output, which is
// the trace result there.

#include "../../../materials/material_record.hlsli"
#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../indirect_diffuse.hlsli"
#include "../signal_exposure.hlsli"
#include "../../../third_party/nrd/NRD.hlsli"

Texture2D<float4> denoised_signal : register(t0);
Texture2D<float4> history : register(t1);
Texture2D<float4> history_receiver : register(t2);
Texture2D<float4> history_direction : register(t3);
Texture2D<float4> history_occlusion_direction : register(t4);
// Full-resolution G-buffer normal, read directly at each lighting pixel's receiver.
Texture2D<float4> receiver_normal : register(t5);
Texture2D<float4> denoised_direction : register(t6);
RWTexture2D<float4> result_output : register(u0);
RWTexture2D<float4> direction_output : register(u1);
RWTexture2D<float4> occlusion_direction_output : register(u2);

cbuffer DenoiserConstants : register(b2) {
  // A rotation, so its transpose turns world directions back to view space.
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
  const float4 held_occlusion_direction = history_occlusion_direction.Load(int3(lighting_pixel, 0));
  const float4 signal = denoised_signal.Load(int3(lighting_pixel, 0));
  const float4 denoised = REBLUR_BackEnd_UnpackRadianceAndNormHitDist(signal);
  // The temporal pass records a zero receiver depth where it had no usable
  // result, which are the pixels NRD skipped.
  const float z = history_receiver.Load(int3(lighting_pixel, 0)).x;
  const bool nrd_disabled = (denoiser_flags & 2u) != 0u;
  const bool nrd_skipped = nrd_disabled || !(z > 0.0);
  if (nrd_skipped || any(!isfinite(denoised))) {
    result_output[lighting_pixel] = held;
    direction_output[lighting_pixel] = nrd_disabled
                                           ? history_direction.Load(int3(lighting_pixel, 0))
                                           : float4(0.0, 0.0, 0.0, renodx::color::y::from::BT709(held.rgb));
    occlusion_direction_output[lighting_pixel] = held_occlusion_direction;
    return;
  }
  const float3 light = denoised.rgb * signal_unit;
  const float visibility = saturate(denoised.a);
  result_output[lighting_pixel] = PackIndirectDiffuse(light, true, visibility, true);
  // The change comes back in view space and BT.709 luminance, exact at the
  // normal the trace gathered for, which it mirrors toward the camera.
  const float luminance = renodx::color::y::from::BT709(light);
  const float3 gradient = mul(denoised_direction.Load(int3(lighting_pixel, 0)).xyz, (float3x3)view_to_world) * (luminance / signal.x);
  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  const int2 pixel = min(int2(floor((float2(lighting_pixel) + 0.5) * scale)), int2(buffer_width, buffer_height) - 1);
  float3 normal = DecodeNormal(receiver_normal.Load(int3(pixel, 0)).xyz);
  // The direction to the camera does not depend on the depth, which can
  // overflow the receiver image's half floats far away.
  const float3 surface_view = normalize(-ViewPos(float2(pixel), 1.0));
  normal -= 2.0 * min(dot(normal, surface_view), 0.0) * surface_view;
  direction_output[lighting_pixel] = signal.x > 1.0e-8 && all(isfinite(gradient)) ? clamp(float4(gradient, luminance - dot(gradient, normal)), -65504.0, 65504.0) : float4(0.0, 0.0, 0.0, luminance);
  const float held_occlusion = 1.0 - held.a;
  float4 out_occ_dir = held_occlusion > 1e-6 ? held_occlusion_direction * min((1.0 - visibility) / held_occlusion, 16.0) : held_occlusion_direction;
  const float out_occ_len = length(out_occ_dir.xyz);
  if (out_occ_len > (2.0 / 3.0)) out_occ_dir.xyz *= (2.0 / 3.0) / out_occ_len;
  occlusion_direction_output[lighting_pixel] = out_occ_dir;
}
