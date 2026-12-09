// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// GT-VBGI application, run at full render resolution just before the game's
// first skin-scattering pass.
//
// Reads the lighting-resolution result averaged over frames (packed as in
// indirect_diffuse.hlsli; the trace result when the temporal pass is
// missing), depth, normals, and the game's half-resolution ambient diffuse with its
// upsample weights and light probe sum. Each pixel resolves the filtered GI for its own normal. Updates the native diffuse light buffer
// and the skin-scattering copy in place, in linear pre-exposed light. AO
// darkens only the native ambient part, and its sky share by the sky's light
// from the blocked directions; direct light is kept, and GI is added once.
// Fog, tone curves, and display encoding happen in later game passes.
// It also records, for the next frame's source pass (gtvbgi_source), how much
// it changed each pixel's light, with the pixel's view depth; 0 depth where
// it records nothing.

#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../indirect_diffuse.hlsli"

Texture2D<float4> lighting_buffer : register(t0);
Texture2D<float4> depth_buffer : register(t1);
Texture2D<float4> diagnostic_buffer : register(t2);
Texture2D<float4> direction_buffer : register(t3);
Texture2D<float4> normal_buffer : register(t4);
Texture2D<float4> occlusion_direction_buffer : register(t5);
// The game's light probe sum; alpha is the sky's weight against the probes.
Texture2D<float4> ambient_probe_sum : register(t6);
Texture2D<float4> ambient_diffuse : register(t10);
Texture2D<float4> ambient_weights : register(t11);
SamplerState ambient_point_wrap : register(s0);
cbuffer AmbientSampling : register(b3) {
  float4 ambient_object_unused[9];
  float4 ambient_local_params[4];
}
// The sky record (ambient_diffuse.hpp); zero until one is captured.
cbuffer SkyLight : register(b4) {
  // One 4x4 matrix per channel, red, green, blue: the sky's irradiance over pi
  // for world normal w is v^T M v, with v = (-w.x, -w.z, w.y, 1).
  float4 sky_light[12];
  // View space to world space, one row per world axis.
  float4 sky_view_to_world[3];
}
RWTexture2D<float4> light_output : register(u0);
RWTexture2D<float4> light_change : register(u1);
RWTexture2D<float4> scattering_copy : register(u2);

// GI is filtered over a tent of up to this many lighting pixels in each
// direction; a radius of 1 is plain bilinear upsampling.
#define GI_FILTER_MAX_RADIUS 3
// The most the GI's change with facing may brighten it; measured against one
// trace per pixel, 4 matched 2 in error and flickered less.
#define GI_DIRECTION_MAX_GAIN 4.0
// The lighting pixels one 8x8 group can read: 8 bases at divisor 1, plus the
// filter's reach on both sides.
#define GI_TILE_SIZE (8 + 2 * GI_FILTER_MAX_RADIUS - 1)
// GI RGB, with the view depth of the pixel it was traced at in alpha; zero
// alpha where the result or its depth is not usable.
groupshared float4 gi_tile[GI_TILE_SIZE * GI_TILE_SIZE];
// The GI's change with facing at the same lighting pixels.
groupshared float4 direction_tile[GI_TILE_SIZE * GI_TILE_SIZE];

[numthreads(8, 8, 1)] void main(uint3 thread_id : SV_DispatchThreadID, uint3 group_id : SV_GroupID,
                                uint group_index : SV_GroupIndex) {
  // 1. Load the lighting pixels the group's filters read, once per group. Every
  // thread takes part before any returns.
  // The trace placed lighting pixel q at full-resolution pixel
  // floor((q + 0.5) * scale), which is q * scale + floor(scale / 2) for the
  // divisors 1, 2, 4 and 8. The filters measure distances from that pixel.
  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  uint gi_width, gi_height;
  lighting_buffer.GetDimensions(gi_width, gi_height);
  const int2 tile_origin = (int2)floor((float2(group_id.xy * 8u) - floor(0.5 * scale)) / scale) - (GI_FILTER_MAX_RADIUS - 1);
  for (uint index = group_index; index < GI_TILE_SIZE * GI_TILE_SIZE; index += 64u) {
    const int2 q = clamp(tile_origin + int2(index % GI_TILE_SIZE, index / GI_TILE_SIZE), int2(0, 0), int2(gi_width, gi_height) - 1);
    const int2 traced = clamp((int2)floor((float2(q) + 0.5) * scale), int2(0, 0), int2(buffer_width, buffer_height) - 1);
    const float traced_depth = depth_buffer.Load(int3(traced, 0)).x;
    const float traced_z = LinearZ(traced_depth);
    const float4 tap = lighting_buffer.Load(int3(q, 0));
    // Valid black stays usable; missing or invalid results and taps without
    // valid geometry do not.
    const bool usable = traced_depth > 0.0 && traced_z > 0.0 && traced_z < 1.0e6 && HasDiffuseGI(tap);
    gi_tile[index] = usable ? float4(tap.rgb, traced_z) : 0.0;
    direction_tile[index] = usable ? direction_buffer.Load(int3(q, 0)) : 0.0;
  }
  GroupMemoryBarrierWithGroupSync();

  // 2. Reconstruct full-resolution AO from four low-resolution taps, and GI
  // from the tent filter. Depth weights keep foreground light from spreading
  // into the background. AO and GI are each normalized over their own valid
  // taps.
  const uint2 pixel = thread_id.xy;
  if (pixel.x >= buffer_width || pixel.y >= buffer_height) return;
  const float2 position = (float2(pixel) - floor(0.5 * scale)) / scale;
  const int2 base = (int2)floor(position);
  const float2 fraction = frac(position);

  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float z = LinearZ(depth);
  light_change[pixel] = 0.0;
  if (!(z > 0.0) || z > 1.0e6) {
    return;
  }
  const bool gi_receiver_valid = depth > 0.0 && z < 1.0e6;
  const float inv_z = 1.0 / z;

  float visibility = 0.0;
  float3 blocked_moment = 0.0;
  float visibility_weight = 0.0;
  const int diagnostic = (int)clamp(CUSTOM_MGSV_INDIRECT_LIGHTING_DEBUG_VIEW, 0.0, 18.0);
  float3 diagnostic_sum = 0.0;
  float diagnostic_weight = 0.0;
  [unroll] for (int y = 0; y < 2; ++y) {
    [unroll] for (int x = 0; x < 2; ++x) {
      const int2 q = clamp(base + int2(x, y), int2(0, 0), int2(gi_width, gi_height) - 1);
      const float bilinear = (x != 0 ? fraction.x : 1.0 - fraction.x)
                             * (y != 0 ? fraction.y : 1.0 - fraction.y);

      const int2 full = clamp((int2)floor((float2(q) + 0.5) * scale), int2(0, 0),
                              int2((int)buffer_width - 1, (int)buffer_height - 1));
      const float qdepth = depth_buffer.Load(int3(full, 0)).x;
      const float qz = LinearZ(qdepth);
      const float depth_match = qz > 0.0 ? 1.0 / (1.0 + 32.0 * abs(qz - z) * inv_z) : 1.0;

      // AO keeps background taps, which carry neutral visibility.
      const float weight = bilinear * depth_match;
      const float4 tap = lighting_buffer.Load(int3(q, 0));
      visibility += (HasAmbientVisibility(tap) ? saturate(tap.a) : 1.0) * weight;
      if (HasAmbientVisibility(tap)) blocked_moment += occlusion_direction_buffer.Load(int3(q, 0)).xyz * weight;
      visibility_weight += weight;
      // Debug views keep their own weights so invalid GI still shows in the
      // validity view. They never feed the radiance result.
      if (diagnostic >= 2 && diagnostic <= 6 && gi_receiver_valid && qdepth > 0.0 && qz > 0.0 && qz < 1.0e6) {
        diagnostic_sum += diagnostic_buffer.Load(int3(q, 0)).rgb * weight;
        diagnostic_weight += weight;
      }
    }
  }

  // The tent weighs each lighting pixel by its distance from this pixel's
  // position; at radius 1 these are the bilinear weights above.
  float3 radiance = 0.0;
  float4 direction = 0.0;
  float weight_sum = 0.0;
  if (gi_receiver_valid) {
    const int radius = (int)clamp(CUSTOM_MGSV_DIFFUSE_FILTER_RADIUS, 1.0, GI_FILTER_MAX_RADIUS);
    const int2 tile_base = base - tile_origin;
    [loop] for (int y = 1 - radius; y <= radius; ++y) {
      const float tent_y = radius - abs(y - fraction.y);
      [loop] for (int x = 1 - radius; x <= radius; ++x) {
        const uint tile_index = (tile_base.y + y) * GI_TILE_SIZE + tile_base.x + x;
        const float4 tap = gi_tile[tile_index];
        if (!(tap.a > 0.0)) continue;
        const float weight = (radius - abs(x - fraction.x)) * tent_y / (1.0 + 32.0 * abs(tap.a - z) * inv_z);
        radiance += tap.rgb * weight;
        direction += direction_tile[tile_index] * weight;
        weight_sum += weight;
      }
    }
  }

  // 3. Rebuild the native ambient diffuse exactly as the game upsampled it, so
  // subtracting it from the light buffer leaves direct light unchanged. The
  // trace upsample above differs and cannot be reused for this.
  // The normal is mirrored toward the camera as in the trace.
  float3 normal = DecodeNormal(normal_buffer.Load(int3(pixel, 0)).xyz);
  const float3 surface_view = normalize(-ViewPos(float2(pixel), z));
  normal -= 2.0 * min(dot(normal, surface_view), 0.0) * surface_view;
  const float inverse_weight = 1.0 / max(weight_sum, 1.0e-4);
  // The fit's luminance for this normal over the GI's gives its brightness,
  // between none and GI_DIRECTION_MAX_GAIN times the GI.
  float3 bounce = radiance * inverse_weight;
  const float luminance = renodx::color::y::from::BT709(bounce);
  if (all(isfinite(normal)) && luminance > 1e-8) {
    bounce *= clamp((dot(direction.xyz, normal) + direction.w) * inverse_weight / luminance, 0.0, GI_DIRECTION_MAX_GAIN);
  }
  bounce *= CUSTOM_MGSV_DIFFUSE_BOUNCE_STRENGTH;
  const float4 center_light = light_output.Load(pixel);
  const float ao = visibility_weight > 1.0e-4 ? visibility / visibility_weight : 1.0;
  // The open share's first moment for this normal: all of the hemisphere's,
  // 2/3 of the normal, less the blocked share's. The sky's irradiance has a
  // constant, a linear and a quadratic part. The light from the open directions
  // is exact for the first two; for the third, the irradiance's quadratic part
  // is taken at the open directions' mean, so nothing blocked gives 1. Each
  // channel's ambient keeps that light's share of the whole hemisphere's.
  // Uniform light gives ao.
  float3 ambient_visibility = saturate(ao);
  if (visibility_weight > 1.0e-4 && all(isfinite(normal))) {
    const float3x3 view_to_sky = float3x3(-sky_view_to_world[0].xyz, -sky_view_to_world[2].xyz, sky_view_to_world[1].xyz);
    const float3 sky_normal = mul(view_to_sky, normal);
    const float3 open_moment = mul(view_to_sky, (2.0 / 3.0) * normal - blocked_moment / visibility_weight);
    const float open_length = length(open_moment);
    const float3 open_mean = open_length > 1.0e-4 ? open_moment / open_length : sky_normal;
    [unroll] for (uint channel = 0u; channel < 3u; ++channel) {
      const float4x4 light = float4x4(sky_light[channel * 4u], sky_light[channel * 4u + 1u], sky_light[channel * 4u + 2u], sky_light[channel * 4u + 3u]);
      const float whole = dot(float4(sky_normal, 1.0), mul(light, float4(sky_normal, 1.0)));
      // Irradiance's linear part is 2/3 of the radiance's.
      const float open = saturate(ao) * (dot(open_mean, mul((float3x3)light, open_mean)) + light._44) + 1.5 * dot(light._14_24_34 + light._41_42_43, open_moment);
      if (whole > 1.0e-8) ambient_visibility[channel] = saturate(open / whole);
    }
  }
  float3 ambient = 0.0;
  float sky_weight = 0.0;
  bool ambient_valid = false;
  uint ambient_width, ambient_height;
  ambient_diffuse.GetDimensions(ambient_width, ambient_height);
  if (ambient_width == buffer_width / 2u && ambient_height == buffer_height / 2u
      && ambient_width > 0u && ambient_height > 0u) {
    // Match the game's BilateralUpscale2x2: point-wrap sampling, four pixel
    // phases, and weights from raw depth differences.
    const float2 full_size = float2(buffer_width, buffer_height);
    const float2 size = ambient_local_params[0].xy;
    const float2 inverse_size = ambient_local_params[0].zw;
    const float2 vertex_position = (float2(pixel) + 0.5) / full_size * size;
    const float center_depth = depth_buffer.SampleLevel(ambient_point_wrap, vertex_position * inverse_size, 0).r;
    float4 weights = ambient_weights.SampleLevel(ambient_point_wrap, vertex_position * 0.25, 0);
    const float2 block = floor(float2(pixel) * 0.5) * 2.0;
    const float2 lower = (block + 0.5) * inverse_size;
    const float2 upper = (block + 2.5) * inverse_size;
    const float4 depths = float4(
        depth_buffer.SampleLevel(ambient_point_wrap, lower, 0).r,
        depth_buffer.SampleLevel(ambient_point_wrap, float2(upper.x, lower.y), 0).r,
        depth_buffer.SampleLevel(ambient_point_wrap, float2(lower.x, upper.y), 0).r,
        depth_buffer.SampleLevel(ambient_point_wrap, upper, 0).r);
    weights /= abs(depths - center_depth) + 1e-6;
    weights /= max(dot(weights, 1.0.xxxx), 1e-20);
    const float4 a = ambient_diffuse.SampleLevel(ambient_point_wrap, lower, 0);
    const float4 b = ambient_diffuse.SampleLevel(ambient_point_wrap, float2(upper.x, lower.y), 0);
    const float4 c = ambient_diffuse.SampleLevel(ambient_point_wrap, float2(lower.x, upper.y), 0);
    const float4 d = ambient_diffuse.SampleLevel(ambient_point_wrap, upper, 0);
    ambient = a.rgb * weights.x + b.rgb * weights.y + c.rgb * weights.z + d.rgb * weights.w;
    // The same four texels: a, b, c and d are Gather's w, z, x and y.
    sky_weight = dot(weights, saturate(ambient_probe_sum.GatherAlpha(ambient_point_wrap, (block + 2.0) * inverse_size).wzxy));
    // Native ambient was rounded to FP16 before direct lighting was added, so
    // allow that rounding error when checking ambient <= total light. Reject
    // larger mismatches.
    const float3 rounding = max(abs(ambient), abs(center_light.rgb)) * (2.0 / 1024.0) + 1.2e-7;
    ambient_valid = all(float4(a.a, b.a, c.a, d.a) > 0.5)
                    && all(isfinite(ambient)) && all(ambient >= 0.0)
                    && all(ambient <= center_light.rgb + rounding)
                    && all(abs(size - full_size) < 0.5);
    ambient = ambient_valid ? min(ambient, max(center_light.rgb, 0.0)) : 0.0;
  }
  // 4. AO attenuates ambient alone. GI already integrates sampled visibility,
  // so multiplying it by AO again would double-count the same obstruction.
  // Receiving albedo is applied once later by native deferred composition.
  const float3 direct = center_light.rgb - ambient;
  // Only the sky's share of the ambient takes the sky's shape. The game's light
  // probes carry their own sky visibility, so their share keeps AO alone.
  const float3 applied_visibility = lerp(saturate(ao).xxx, ambient_visibility, saturate(sky_weight));
  const float3 shaded_diffuse = direct + ambient * applied_visibility;
  if (!gi_receiver_valid) {
    light_output[pixel] = float4(shaded_diffuse, center_light.a);
    return;
  }
  const float3 lit = shaded_diffuse + bounce;
  if (all(isfinite(lit))) light_change[pixel] = float4(clamp(lit - center_light.rgb, -65504.0, 65504.0), z);
  // Debug views replace diffuse only; surface color, native specular, fog,
  // and later image processing still affect how they look.
  float3 output = (diagnostic == 1) ? bounce : shaded_diffuse + bounce;
  if (diagnostic >= 2 && diagnostic <= 6) output = diagnostic_sum / max(diagnostic_weight, 1.0e-4);
  if (diagnostic == 7) output = ambient_valid ? ambient : float3(1.0, 0.0, 1.0);
  if (diagnostic == 8) output = ambient_valid ? direct : float3(1.0, 0.0, 1.0);
  if (diagnostic == 9) output = shaded_diffuse + bounce;
  if (diagnostic == 10) output = ambient_valid ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 1.0);
  if (diagnostic == 18) output = ambient_valid ? applied_visibility : float3(1.0, 0.0, 1.0);
  // 5. Write the same RGB to both buffers the skin-scattering passes read. Each
  // keeps its own alpha: accumulation alpha in the light buffer, the skin
  // mask in the copy. Only skin pixels of the copy are written. Clamp to the
  // RGBA16F maximum so high strengths stay finite.
  light_output[pixel] = float4(min(output, 65504.0), center_light.a);
  uint copy_width, copy_height;
  scattering_copy.GetDimensions(copy_width, copy_height);
  if (copy_width == buffer_width && copy_height == buffer_height) {
    const float4 original = scattering_copy.Load(pixel);
    if (original.a > 0.0) scattering_copy[pixel] = float4(min(output, 65504.0), original.a);
  }
}
