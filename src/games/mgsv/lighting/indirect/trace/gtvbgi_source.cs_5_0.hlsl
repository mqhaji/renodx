// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// Prepares the diffuse trace's source radiance and hands the inputs of the
// chain's D3D12 passes and the reflections to them, at full render resolution
// on D3D11, where the game's images are: the scene depth, each lighting
// pixel's receiver normal and object motion, each pixel's reflection material
// and where its surface was in the previous frame, the scatter's geometry
// constants and the scene's exposure. The trace reads the depth and the
// receiver normals too.
//
// With Multiple Bounces the source includes the previous frame's indirect
// light. The game's diffuse light holds direct light and its own unoccluded
// ambient light. The application pass (gtvbgi_add) records, per pixel, how
// much it changed that light (AO on ambient, plus bounce light), with the
// pixel's view depth. Here that change is carried to this frame's pixels
// through the camera's motion, or the object's where the engine moved it, and
// added to the source as material color times light. Taps whose recorded depth
// does not match where the surface was are left out, so newly revealed
// surfaces and the edges of moving objects take one bounce until the next
// frame.
//
// The host binds the record only when it can be used. It is at the previous
// frame's exposure and is brought to this frame's.

#include "../../../materials/material_record.hlsli"
#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../reprojection.hlsli"

Texture2D<float4> depth_buffer : register(t0);
Texture2D<float4> normal_buffer : register(t1);
Texture2D<float4> material_palette : register(t2);
Texture2D<float4> source_diffuse : register(t3);
Texture2D<float4> source_albedo : register(t4);
Texture2D<float4> previous_change : register(t5);
// The environment light the game's light draws added (alpha 1 where captured).
Texture2D<float4> captured_environment : register(t6);
Texture2D<float4> native_material : register(t7);
Texture2D<float4> object_velocity_buffer : register(t9);
Texture2D<float4> clean_material : register(t11);
Texture2D<uint4> material_owner : register(t12);
Texture2D<float4> prepared_source : register(t13);
RWTexture2D<float4> source_output : register(u0);
// Native reverse-Z depth. Its lowest bit is set on foliage (G-buffer material
// 43), which the trace lets light through, so the trace learns it from the
// depth it reads anyway.
RWTexture2D<float> depth_output : register(u1);
// At lighting resolution, written from each lighting pixel's receiver.
RWTexture2D<float4> receiver_normal_output : register(u2);
RWTexture2D<float4> receiver_motion_output : register(u3);
// The geometry constants (b0) in four texels, then SignalExposure
// (signal_exposure.hlsli).
RWTexture2D<uint4> geometry_output : register(u4);
// View-space normal and roughness (roughness -1: not a reflection receiver).
RWTexture2D<float4> reflection_normal_output : register(u5);
// F0 and the game's reflection rate.
RWTexture2D<float4> reflection_material_output : register(u6);
// Previous-minus-current UV motion without jitter (NRD's form), the view depth
// the surface had in the previous frame and how far a record of it may differ.
// Zero where the previous frame did not show the surface or is unknown.
RWTexture2D<float4> motion_output : register(u7);

// m_exposure, whose z is the scene's exposure: of this frame's sky record
// (atmosphere/sky/game_light.hpp), and of the frame the last application ran
// in. Zero until there is one.
cbuffer SkyRecord : register(b4) {
  float4 sky_exposure : packoffset(c15);
}
cbuffer RecordedExposure : register(b5) {
  float4 recorded_exposure;
}

// The unexposed light one unit of a denoiser's signal stands for. It keeps
// both a noon scene's highlights (exposures down to 2^-15) and a dark room's
// shadows (up to 2^-1) inside half floats.
static const float SIGNAL_LIGHT = 256.0;

[numthreads(8, 8, 1)] void main(uint3 thread_id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const float previous_exposure = recorded_exposure.z > 0.0 ? recorded_exposure.z : (sky_exposure.z > 0.0 ? sky_exposure.z : 1.0);
  const float exposure = sky_exposure.z > 0.0 ? sky_exposure.z : previous_exposure;
  if (all(group == 0u) && lane == 0u) {
    geometry_output[uint2(0, 0)] = uint4(buffer_width, buffer_height, tiles_x, tiles_y);
    geometry_output[uint2(1, 0)] = asuint(float4(half_fov_recip, camera_center_offset));
    geometry_output[uint2(2, 0)] = asuint(projection_parameters);
    geometry_output[uint2(3, 0)] = asuint(float4(tweak_parameters, fade, padding));
    geometry_output[uint2(4, 0)] = asuint(float4(SIGNAL_LIGHT * exposure, SIGNAL_LIGHT * previous_exposure, 0.0, 0.0));
  }
  const int2 pixel = int2(thread_id.xy);
  if (pixel.x >= int(buffer_width) || pixel.y >= int(buffer_height)) return;
  const uint2 size = uint2(buffer_width, buffer_height);
  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float4 normal = normal_buffer.Load(int3(pixel, 0));
  const float4 object_motion = object_velocity_buffer.Load(int3(pixel, 0));
  const MaterialRecord material = LoadMaterialRecord(clean_material, material_owner, pixel, size, source_albedo.Load(int3(pixel, 0)).rgb,
                                                     normal, native_material.Load(int3(pixel, 0)), depth);
  // Background stays exactly zero.
  depth_output[pixel] = depth > 0.0 ? asfloat((asuint(depth) & ~1u) | (material.id == MATERIAL_ID_FOLIAGE ? 1u : 0u)) : depth;
  // The trace places lighting pixel p's receiver at floor((p + 0.5) * scale).
  const uint scale = (uint)max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  const uint2 lighting_pixel = uint2(pixel) / scale;
  if (all(uint2(pixel) == min(lighting_pixel * scale + scale / 2u, size - 1u))) {
    receiver_normal_output[lighting_pixel] = normal;
    receiver_motion_output[lighting_pixel] = object_motion;
  }
  // Reflection receivers. Cube materials changed after their draw, pixels
  // without captured environment light and invalid materials or normals take
  // no reflection. A pixel that cannot receive can still be hit by other rays,
  // so it keeps its normal for their backface test; a zero normal marks
  // invalid geometry, which that test rejects.
  const SpecularMaterial specular = LoadSpecularMaterial(material_palette, material);
  const bool normal_valid = all(isfinite(material.normal));
  const bool receiver = depth > 0.0 && specular.valid && normal_valid && captured_environment.Load(int3(pixel, 0)).a >= 0.5
                        && material.albedo_known;
  reflection_normal_output[pixel] = float4(normal_valid ? material.normal : 0.0, receiver ? specular.roughness : -1.0);
  reflection_material_output[pixel] = float4(specular.f0, specular.rate);

  // Where this surface was in the previous frame. Static pixels follow the
  // camera; pixels in the object mask follow the object image's motion.
  const float z = LinearZ(depth);
  PreviousPoint previous = (PreviousPoint)0;
  const bool previous_known = previous_camera_known != 0u
                              && FindPreviousPoint(pixel, depth, z, GetDepthSlope(depth_buffer, pixel, z, size, 1.0), size, object_motion, previous);
  motion_output[pixel] = previous_known
                             ? float4((previous.position + 0.5) / float2(size) - previous_jitter_uv - (float2(pixel) + 0.5) / float2(size) + current_jitter_uv,
                                      min(previous.depth, MAX_STORED_DEPTH), min(previous.tolerance, MAX_STORED_DEPTH))
                             : 0.0;

  uint prepared_width, prepared_height;
  prepared_source.GetDimensions(prepared_width, prepared_height);
  float4 source = (prepared_width == buffer_width && prepared_height == buffer_height
                       ? prepared_source.Load(int3(pixel, 0))
                       : float4(material.albedo * source_diffuse.Load(int3(pixel, 0)).rgb, material.albedo_known ? 1.0 : 0.0));
  uint change_width, change_height;
  previous_change.GetDimensions(change_width, change_height);
  if (!(depth > 0.0 && z > 0.0 && z < 1.0e6) || !previous_known || change_width != buffer_width || change_height != buffer_height) {
    source_output[pixel] = source;
    return;
  }

  // The previous frame's pixels around that point, sampled with that frame's
  // jitter. Taps lie up to a pixel from it.
  const int2 base = int2(floor(previous.position));
  const float2 fraction = previous.position - float2(base);
  float3 change = 0.0;
  float accepted = 0.0;
  [unroll] for (uint tap = 0u; tap < 4u; ++tap) {
    const int2 offset = int2(tap & 1u, tap >> 1u);
    const int2 at = base + offset;
    if (any(at < 0) || any(at >= int2(size))) continue;
    const float4 recorded = previous_change.Load(int3(at, 0));
    if (!(recorded.a > 0.0) || abs(recorded.a - previous.depth) > previous.tolerance) continue;
    const float2 bilinear = lerp(1.0 - fraction, fraction, float2(offset));
    change += bilinear.x * bilinear.y * recorded.rgb;
    accepted += bilinear.x * bilinear.y;
  }
  change *= exposure / previous_exposure;
  // The output is RGBA16F, so the sum is kept within its range.
  if (accepted > 0.25 && all(isfinite(change))) source.rgb = clamp(source.rgb + material.albedo * change / accepted, 0.0, 65504.0);
  source_output[pixel] = source;
}
