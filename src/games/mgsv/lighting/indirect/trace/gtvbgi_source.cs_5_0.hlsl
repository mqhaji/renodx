// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// GT-VBGI source radiance with the previous frame's indirect light, run at
// full render resolution before the trace, so each frame's gather adds one
// more bounce.
//
// The game's diffuse light holds direct light and its own unoccluded ambient
// light. The application pass (gtvbgi_add) records, per pixel, how much it
// changed that light (AO on ambient, plus bounce light), with the pixel's view
// depth. Here that change is carried to this frame's pixels through the
// camera's motion, or the object's where the engine moved it, and added to
// the source as material color times light. Taps whose recorded depth does
// not match where the surface was are left out, so newly revealed surfaces
// and the edges of moving objects take one bounce until the next frame.
//
// The recorded change is in the previous frame's pre-exposure, so while the
// exposure adapts, the light beyond the first bounce lags it by a frame. The
// host runs this pass only when that record can be used.

#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../reprojection.hlsli"
#include "../source_radiance.hlsli"

Texture2D<float4> depth_buffer : register(t0);
Texture2D<float4> normal_buffer : register(t1);
Texture2D<float4> source_diffuse : register(t3);
Texture2D<float4> source_albedo : register(t4);
Texture2D<float4> previous_change : register(t5);
Texture2D<float4> native_material : register(t7);
Texture2D<float4> object_velocity_buffer : register(t9);
Texture2D<float4> clean_material : register(t11);
Texture2D<uint4> material_owner : register(t12);
Texture2D<float4> prepared_source : register(t13);
RWTexture2D<float4> source_output : register(u0);

[numthreads(8, 8, 1)] void main(uint3 thread_id : SV_DispatchThreadID) {
  const int2 pixel = int2(thread_id.xy);
  if (pixel.x >= int(buffer_width) || pixel.y >= int(buffer_height)) return;
  const uint2 size = uint2(buffer_width, buffer_height);
  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float4 normal = normal_buffer.Load(int3(pixel, 0));
  uint prepared_width, prepared_height;
  prepared_source.GetDimensions(prepared_width, prepared_height);
  float4 source = (prepared_width == buffer_width && prepared_height == buffer_height
                       ? prepared_source.Load(int3(pixel, 0))
                       : LoadSourceRadiance(source_diffuse, source_albedo, native_material, clean_material,
                                            material_owner, pixel, size, normal, depth, true));
  const float z = LinearZ(depth);
  if (!(depth > 0.0 && z > 0.0 && z < 1.0e6)) {
    source_output[pixel] = source;
    return;
  }
  // 1. Where this surface was in the previous frame. Taps lie up to a pixel
  // from that point.
  PreviousPoint previous;
  if (!FindPreviousPoint(pixel, depth, z, GetDepthSlope(depth_buffer, pixel, z, size, 1.0), size,
                         object_velocity_buffer.Load(int3(pixel, 0)), previous)) {
    source_output[pixel] = source;
    return;
  }

  // 2. The previous frame's pixels sampled with that frame's jitter.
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
  // The output is RGBA16F, so the sum is kept within its range.
  if (accepted > 0.25 && all(isfinite(change))) {
    const float4 color = LoadSourceColor(source_albedo, native_material, clean_material, material_owner, pixel, size,
                                         normal, depth, true);
    source.rgb = clamp(source.rgb + color.rgb * change / accepted, 0.0, 65504.0);
  }
  source_output[pixel] = source;
}
