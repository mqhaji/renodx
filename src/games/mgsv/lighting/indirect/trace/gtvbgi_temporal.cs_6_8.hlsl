// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// GT-VBGI temporal accumulation fused with NRD diffuse input packing, run on
// D3D12 at the diffuse lighting resolution between the trace and NRD/application.
//
// The trace's noise changes with every camera sample. Each lighting pixel
// averages this frame's result with the history found where its receiver was
// in the previous frame, carried through the camera's motion or the object's
// where the engine moved it, as the source pass (gtvbgi_source) carries the
// recorded light. History pixels whose receiver depth does not match are left
// out, so newly revealed surfaces start over. A pixel averages up to
// TEMPORAL_MAX_FRAMES frames with equal weights and then keeps that weight for
// each new frame. The history is held within the range of this frame's
// neighboring results, so light that changes, such as a shadow moving across
// the receiver, is not held back for that many frames.
//
// When NRD is active (denoiser_flags bit 1 clear), this pass also writes NRD's
// motion, world normal/roughness, view depth, signal, and SH1 direction inputs
// (u4..u8) in the same dispatch and skips redundant temporal accumulation of
// previous_direction. When NRD is inactive, it keeps the full temporal
// accumulation path including direction_output.

#include "../../../materials/material_record.hlsli"
#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../../../third_party/nrd/NRD.hlsli"
#include "../indirect_diffuse.hlsli"
#include "../reprojection.hlsli"
#include "../signal_exposure.hlsli"

Texture2D<float4> depth_buffer : register(t0);
Texture2D<float4> trace_result : register(t1);
Texture2D<float4> trace_direction : register(t2);
Texture2D<float4> trace_occlusion_direction : register(t3);
// The previous frame's output: averaged GI and ambient visibility, and the
// receiver's view depth with the number of frames averaged (zero depth where
// the trace had no usable result). Read only when history_usable is set.
Texture2D<float4> previous_history : register(t4);
Texture2D<float4> previous_receiver : register(t5);
Texture2D<float4> previous_direction : register(t6);
Texture2D<float4> previous_occlusion_direction : register(t7);
// Full-resolution engine object motion and G-buffer normal.
Texture2D<float4> receiver_motion : register(t8);
Texture2D<float4> receiver_normal : register(t9);
RWTexture2D<float4> history_output : register(u0);
RWTexture2D<float4> receiver_output : register(u1);
RWTexture2D<float4> direction_output : register(u2);
RWTexture2D<float4> occlusion_direction_output : register(u3);
RWTexture2D<float2> nrd_motion_output : register(u4);
RWTexture2D<float4> nrd_normal_roughness_output : register(u5);
RWTexture2D<float> nrd_view_depth_output : register(u6);
RWTexture2D<float4> nrd_signal_output : register(u7);
RWTexture2D<float4> nrd_direction_output : register(u8);

cbuffer DenoiserConstants : register(b2) {
  // Turns a view-space direction into world space; NRD takes world normals
  // and directions.
  row_major float3x4 view_to_world;
  // Bit 0: NRD's history continues, so it needs motion (b1 is bound).
  // Bit 1: NRD does not run.
  uint denoiser_flags;
}

#define TEMPORAL_MAX_FRAMES 32.0

[numthreads(8, 8, 1)] void main(uint3 thread_id : SV_DispatchThreadID) {
  const int2 lighting_pixel = int2(thread_id.xy);
  uint lighting_width, lighting_height;
  trace_result.GetDimensions(lighting_width, lighting_height);
  const int2 lighting_size = int2(lighting_width, lighting_height);
  if (any(lighting_pixel >= lighting_size)) return;
  const float4 current = trace_result.Load(int3(lighting_pixel, 0));
  const float4 current_direction = trace_direction.Load(int3(lighting_pixel, 0));
  const float4 current_occlusion_direction = trace_occlusion_direction.Load(int3(lighting_pixel, 0));
  const bool denoise = (denoiser_flags & 2u) == 0u;

  // 1. The receiver the trace placed at this lighting pixel (the application
  // pass describes the placement).
  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  const uint2 size = uint2(buffer_width, buffer_height);
  const int2 pixel = min(int2(floor((float2(lighting_pixel) + 0.5) * scale)), int2(size) - 1);
  uint motion_width, motion_height;
  receiver_motion.GetDimensions(motion_width, motion_height);
  const float4 object_motion = (motion_width == buffer_width && motion_height == buffer_height)
                                   ? receiver_motion.Load(int3(pixel, 0))
                                   : 0.0;
  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float z = LinearZ(depth);
  const bool usable = depth > 0.0 && z > 0.0 && z < 1.0e6 && HasDiffuseGI(current) && HasAmbientVisibility(current);

  // Pack NRD diffuse inputs in the same dispatch while depth, trace, normal,
  // and motion are already in registers.
  if (denoise) {
    // Normals facing away from the camera are mirrored across the view vector, matching trace and output.
    float3 normal = DecodeNormal(receiver_normal.Load(int3(pixel, 0)).xyz);
    const float3 surface_view = normalize(-ViewPos(float2(pixel), z));
    normal -= 2.0 * min(dot(normal, surface_view), 0.0) * surface_view;
    float3 world_normal = normalize(mul(view_to_world, float4(normal, 0.0)));
    if (!usable || any(!isfinite(world_normal))) world_normal = float3(0.0, 0.0, 1.0);
    nrd_normal_roughness_output[lighting_pixel] = NRD_FrontEnd_PackNormalAndRoughness(world_normal, 1.0, 0.0);
    nrd_view_depth_output[lighting_pixel] = usable ? z : 1.0e6;
    const float4 signal = usable ? REBLUR_FrontEnd_PackRadianceAndNormHitDist(current.rgb / signal_unit, current.a, true) : 0.0;
    nrd_signal_output[lighting_pixel] = signal;
    // NRD keeps the linear part in step with its luma, which is not BT.709's, so
    // it gets the change relative to the GI's luminance in its luma's units,
    // clamped to REBLUR_FrontEnd_PackSh's unit-length direction bound.
    const float luminance = renodx::color::y::from::BT709(current.rgb);
    const float3 raw_dir = current_direction.xyz / max(luminance, 1.0e-8);
    const float dir_len = length(raw_dir);
    const float3 gradient = (dir_len > 1.0 ? raw_dir / dir_len : raw_dir) * signal.x;
    nrd_direction_output[lighting_pixel] = float4(usable && luminance > 1.0e-8 && all(isfinite(gradient)) ? mul(view_to_world, float4(gradient, 0.0)) : 0.0, 0.0);

    // NRD takes previous-minus-current UV motion; velocity is current minus
    // previous. Pixels in the object mask move with the object image's motion,
    // without its projection jitter.
    float2 velocity = 0.0;
    if ((denoiser_flags & 1u) != 0u) {
      if (object_motion.r > 0.5) {
        velocity = MotionPixels(object_motion) / float2(size) - current_jitter_uv * velocity_projection_jitter_scale;
      } else if (!GetCameraVelocity((float2(pixel) + 0.5) / float2(size), depth, current_jitter_uv, current_to_previous_clip, velocity)) {
        velocity = 0.0;
      }
    }
    nrd_motion_output[lighting_pixel] = -velocity;
  }

  if (!usable) {
    history_output[lighting_pixel] = current;
    receiver_output[lighting_pixel] = 0.0;
    if (!denoise) {
      direction_output[lighting_pixel] = current_direction;
    }
    occlusion_direction_output[lighting_pixel] = current_occlusion_direction;
    return;
  }

  // 2. History at the receiver's previous position, from the lighting pixels
  // around it, whose receivers lie up to one lighting pixel from it.
  float4 history = 0.0;
  float4 direction = 0.0;
  float4 occlusion_direction = 0.0;
  float frames = 0.0;
  float accepted = 0.0;
  PreviousPoint previous;
  if (history_usable != 0u && FindPreviousPoint(pixel, depth, z, GetDepthSlope(depth_buffer, pixel, z, size, scale), size,
                        object_motion, previous)) {
    const float2 position = (previous.position - floor(0.5 * scale)) / scale;
    const int2 base = int2(floor(position));
    const float2 fraction = position - float2(base);
    [unroll] for (uint tap = 0u; tap < 4u; ++tap) {
      const int2 offset = int2(tap & 1u, tap >> 1u);
      const int2 at = base + offset;
      if (any(at < 0) || any(at >= lighting_size)) continue;
      const float2 receiver = previous_receiver.Load(int3(at, 0)).xy;
      if (!(receiver.x > 0.0) || abs(receiver.x - previous.depth) > previous.tolerance) continue;
      const float2 bilinear = lerp(1.0 - fraction, fraction, float2(offset));
      const float weight = bilinear.x * bilinear.y;
      history += weight * previous_history.Load(int3(at, 0));
      if (!denoise) {
        direction += weight * previous_direction.Load(int3(at, 0));
      }
      occlusion_direction += weight * previous_occlusion_direction.Load(int3(at, 0));
      frames += weight * receiver.y;
      accepted += weight;
    }
  }
  const float stored_z = min(z, 60000.0);
  if (!(accepted > 0.25) || any(!isfinite(history)) || (!denoise && any(!isfinite(direction))) || any(!isfinite(occlusion_direction))) {
    history_output[lighting_pixel] = current;
    receiver_output[lighting_pixel] = float4(stored_z, 1.0, 0.0, 0.0);
    if (!denoise) {
      direction_output[lighting_pixel] = current_direction;
    }
    occlusion_direction_output[lighting_pixel] = current_occlusion_direction;
    return;
  }
  history /= accepted;
  occlusion_direction /= accepted;
  occlusion_direction.xyz = mul(previous_to_current_view, float4(occlusion_direction.xyz, 0.0));
  const float exposure_change = signal_unit / previous_signal_unit;
  history.rgb *= exposure_change;
  if (!denoise) {
    direction /= accepted;
    direction.xyz = mul(previous_to_current_view, float4(direction.xyz, 0.0));
    direction *= exposure_change;
  }
  frames = min(frames / accepted + 1.0, TEMPORAL_MAX_FRAMES);

  // 3. Hold the history within this frame's results around the pixel. Their
  // noise spreads the range wide enough that a steady average stays inside.
  float4 low = current;
  float4 high = current;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      if (x == 0 && y == 0) continue;
      const float4 neighbor = trace_result.Load(int3(clamp(lighting_pixel + int2(x, y), 0, lighting_size - 1), 0));
      if (!HasDiffuseGI(neighbor) || !HasAmbientVisibility(neighbor)) continue;
      low = min(low, neighbor);
      high = max(high, neighbor);
    }
  }
  const float held_luminance = renodx::color::y::from::BT709(history.rgb);
  const float held_occlusion = 1.0 - history.a;
  history = clamp(history, low, high);
  if (!denoise) {
    // A black history that the clamp lifts has no fit to scale; it starts flat.
    const float clamped_luminance = renodx::color::y::from::BT709(history.rgb);
    direction = held_luminance > 1e-8 ? clamp(direction * min(clamped_luminance / held_luminance, 16.0), -65504.0, 65504.0) : float4(0.0, 0.0, 0.0, clamped_luminance);
    direction_output[lighting_pixel] = clamp(lerp(direction, current_direction, 1.0 / frames), -65504.0, 65504.0);
  }
  // A history with nothing blocked that the clamp darkens has no direction to
  // scale; it takes this frame's.
  const float clamped_occlusion = 1.0 - history.a;
  occlusion_direction = held_occlusion > 1e-6 ? occlusion_direction * min(clamped_occlusion / held_occlusion, 16.0) : current_occlusion_direction;
  float4 next_occ_dir = lerp(occlusion_direction, current_occlusion_direction, 1.0 / frames);
  const float occ_len = length(next_occ_dir.xyz);
  if (occ_len > (2.0 / 3.0)) next_occ_dir.xyz *= (2.0 / 3.0) / occ_len;

  history_output[lighting_pixel] = lerp(history, current, 1.0 / frames);
  receiver_output[lighting_pixel] = float4(stored_z, frames, 0.0, 0.0);
  occlusion_direction_output[lighting_pixel] = next_occ_dir;
}
