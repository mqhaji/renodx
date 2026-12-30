// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// NRD's inputs for the diffuse trace result, run on D3D12 at the diffuse
// lighting resolution after the temporal pass. Each lighting pixel describes the
// receiver the trace placed there (the application pass describes the
// placement). Pixels the temporal pass leaves out get a view depth beyond
// NRD's denoising range, so NRD skips them and the output pass keeps the
// trace result there.
//
// The signal is the bounce light without the exposure (signal_exposure.hlsli)
// with ambient visibility as REBLUR's normalized hit distance, which NRD treats
// as occlusion, and the GI's change with facing (indirect_diffuse.hlsli) as
// REBLUR's spherical harmonics: one diffuse denoiser filters all three.

#include "../../../materials/material_record.hlsli"
#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../indirect_diffuse.hlsli"
#include "../reprojection.hlsli"
#include "../signal_exposure.hlsli"
#include "../../../third_party/nrd/NRD.hlsli"

Texture2D<float4> depth_buffer : register(t0);
// At lighting resolution: each lighting pixel's receiver.
Texture2D<float4> receiver_normal : register(t1);
Texture2D<float4> trace_result : register(t2);
Texture2D<float4> receiver_motion : register(t3);
Texture2D<float4> trace_direction : register(t4);
RWTexture2D<float2> motion_output : register(u0);
RWTexture2D<float4> normal_roughness_output : register(u1);
RWTexture2D<float> view_depth_output : register(u2);
RWTexture2D<float4> signal_output : register(u3);
RWTexture2D<float4> direction_output : register(u4);

cbuffer DenoiserConstants : register(b2) {
  // Turns a view-space direction into world space; NRD takes world normals
  // and directions.
  row_major float3x4 view_to_world;
  // Bit 0: NRD's history continues, so it needs motion (b1 is bound).
  uint denoiser_flags;
}

[numthreads(8, 8, 1)]
void main(uint3 thread_id: SV_DispatchThreadID) {
  const int2 lighting_pixel = int2(thread_id.xy);
  uint lighting_width, lighting_height;
  trace_result.GetDimensions(lighting_width, lighting_height);
  if (any(lighting_pixel >= int2(lighting_width, lighting_height))) return;
  const float4 current = trace_result.Load(int3(lighting_pixel, 0));
  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  const uint2 size = uint2(buffer_width, buffer_height);
  const int2 pixel = min(int2(floor((float2(lighting_pixel) + 0.5) * scale)), int2(size) - 1);
  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float z = LinearZ(depth);
  // The temporal pass's test, so its receiver record marks the same pixels.
  const bool usable = depth > 0.0 && z > 0.0 && z < 1.0e6 && HasDiffuseGI(current) && HasAmbientVisibility(current);

  // Normals facing away from the camera are mirrored across the view vector, matching trace and output.
  float3 normal = DecodeNormal(receiver_normal.Load(int3(lighting_pixel, 0)).xyz);
  const float3 surface_view = normalize(-ViewPos(float2(pixel), z));
  normal -= 2.0 * min(dot(normal, surface_view), 0.0) * surface_view;
  float3 world_normal = normalize(mul(view_to_world, float4(normal, 0.0)));
  if (!usable || any(!isfinite(world_normal))) world_normal = float3(0.0, 0.0, 1.0);
  normal_roughness_output[lighting_pixel] = NRD_FrontEnd_PackNormalAndRoughness(world_normal, 1.0, 0.0);
  view_depth_output[lighting_pixel] = usable ? z : 1.0e6;
  const float4 signal = usable ? REBLUR_FrontEnd_PackRadianceAndNormHitDist(current.rgb / signal_unit, current.a, true) : 0.0;
  signal_output[lighting_pixel] = signal;
  // NRD keeps the linear part in step with its luma, which is not BT.709's, so
  // it gets the change relative to the GI's luminance in its luma's units,
  // clamped to REBLUR_FrontEnd_PackSh's unit-length direction bound.
  const float luminance = renodx::color::y::from::BT709(current.rgb);
  const float3 raw_dir = trace_direction.Load(int3(lighting_pixel, 0)).xyz / max(luminance, 1.0e-8);
  const float dir_len = length(raw_dir);
  const float3 gradient = (dir_len > 1.0 ? raw_dir / dir_len : raw_dir) * signal.x;
  direction_output[lighting_pixel] = float4(usable && luminance > 1.0e-8 && all(isfinite(gradient)) ? mul(view_to_world, float4(gradient, 0.0)) : 0.0, 0.0);

  // NRD takes previous-minus-current UV motion; velocity is current minus
  // previous. Pixels in the object mask move with the object image's motion,
  // without its projection jitter.
  float2 velocity = 0.0;
  if ((denoiser_flags & 1u) != 0u) {
    const float4 object_motion = receiver_motion.Load(int3(lighting_pixel, 0));
    if (object_motion.r > 0.5) {
      velocity = MotionPixels(object_motion) / float2(size) - current_jitter_uv * velocity_projection_jitter_scale;
    } else if (!GetCameraVelocity((float2(pixel) + 0.5) / float2(size), depth, current_jitter_uv, current_to_previous_clip, velocity)) {
      velocity = 0.0;
    }
  }
  motion_output[lighting_pixel] = -velocity;
}
