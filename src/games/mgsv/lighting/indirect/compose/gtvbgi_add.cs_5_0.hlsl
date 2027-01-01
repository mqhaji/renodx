// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// GT-VBGI application, run at full render resolution just before the game's
// first skin-scattering pass.
//
// Reads the lighting-resolution result denoised by NRD (packed as in
// indirect_diffuse.hlsli; the temporal average or the trace result when those
// steps are missing), depth, normals, and the game's half-resolution ambient
// diffuse with its upsample weights, light probe sum and the probes'
// direction. Each pixel resolves the interpolated GI for its normal. Updates
// the native diffuse light buffer and the skin-scattering copy in place, in
// linear pre-exposed light. AO darkens only the native ambient part, its sky
// share by the sky's light and its probe share by the probes' light from the
// blocked directions; direct light is kept, and GI is added once. With the
// physical sky's light, the ambient follows it: its sky share takes that
// light, and its probe share the change of the sky's light from where the
// probes' light comes. Where no sky map is filled, the sun's or moon's light
// a closed sky keeps off surfaces joins the game's sky light.
// Fog, tone curves, and display encoding happen in later game passes.
// It also records, for the next frame's source pass (gtvbgi_source), how much
// it changed each pixel's light, with the pixel's view depth; 0 depth where
// it records nothing. And it measures the ground's color for the physical
// sky's light.

#include "../../../materials/material_record.hlsli"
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
// The linear part of the probe sum's luminance over the view-space normal,
// weighted as the sum is (the light probe volume ports). Without probe
// volumes it is not drawn; the sum is then zero and the direction unused.
Texture2D<float4> ambient_probe_direction : register(t7);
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
  // m_exposure of the sky's draw; z exposes the light.
  float4 sky_exposure;
}
// The sun's or moon's light a closed sky keeps off surfaces
// (engine/sky_state.hpp), on level ground, in lux.
cbuffer WithheldLight : register(b5) {
  float3 withheld_light;
}
// Texels 1 to 12: the physical sky's light in the same form
// (atmosphere/sky/sky_environment.cs_5_0.hlsl), 13 the light of the ground in
// it, and 14 that of the sea under Mother Base's platforms, with the height it
// reaches in alpha; unbound unless the sky drew it.
Texture2D<float4> physical_sky_light : register(t8);
// The scene's albedo, and the mean of it over the ground in view, which the
// physical sky's light takes as the ground's color
// (atmosphere/sky/sky_environment.cs_5_0.hlsl); alpha is 0 until it is measured.
Texture2D<float4> albedo_buffer : register(t9);
RWTexture2D<float4> ground_color : register(u3);
RWTexture2D<float4> light_output : register(u0);
RWTexture2D<float4> light_change : register(u1);
RWTexture2D<float4> scattering_copy : register(u2);
// The environment light the game's light draws added, and how open the sky is
// over each surface, which the pass writes for the composition
// (lighting/compose/specular_composition.hlsli); the first's alpha is 2 where it
// has.
RWTexture2D<float4> captured_environment : register(u4);
RWTexture2D<float4> sky_openness : register(u5);
RWTexture2D<float4> bent_ao : register(u6);

// The most the GI's change with facing may brighten it; measured against one
// trace per pixel, 4 matched 2 in error and flickered less.
#define GI_DIRECTION_MAX_GAIN 4.0

groupshared float4 ground_samples[64];

[numthreads(8, 8, 1)]
void main(uint3 thread_id: SV_DispatchThreadID, uint3 group: SV_GroupID, uint lane: SV_GroupIndex) {
  // The first group measures the ground's color: the mean albedo of the
  // pixels, out of 1024 spread over the view, whose surface faces up, blended
  // over about 32 frames. A view with little ground keeps the last color.
  if (all(group == 0u)) {
    float4 ground = 0.0;
    [loop] for (uint index = 0u; index < 16u; ++index) {
      const int3 at = int3((float2(lane % 8u, lane / 8u) + (float2(index % 4u, index / 4u) + 0.5) * 0.25) * 0.125 * float2(buffer_width, buffer_height), 0);
      if (depth_buffer.Load(at).x > 0.0 && dot(sky_view_to_world[1].xyz, DecodeNormal(normal_buffer.Load(at).xyz)) > 0.7) {
        ground += float4(albedo_buffer.Load(at).rgb, 1.0);
      }
    }
    ground_samples[lane] = ground;
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u) {
      [loop] for (uint other = 1u; other < 64u; ++other) {
        ground += ground_samples[other];
      }
      const float4 previous = ground_color.Load(uint2(0u, 0u));
      if (ground.a >= 16.0) ground_color[uint2(0u, 0u)] = float4(lerp(previous.rgb, ground.rgb / ground.a, previous.a > 0.0 ? 1.0 / 32.0 : 1.0), 1.0);
    }
  }
  // 1. Interpolate AO and GI from the four nearest lighting pixels. The trace
  // placed lighting pixel q at full-resolution pixel floor((q + 0.5) * scale),
  // which is q * scale + floor(scale / 2) for the divisors 1, 2, 4 and 8. Depth
  // weights keep foreground light from spreading into the background. AO and
  // GI are each normalized over their own valid taps.
  const uint2 pixel = thread_id.xy;
  if (pixel.x >= buffer_width || pixel.y >= buffer_height) return;
  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  uint gi_width, gi_height;
  lighting_buffer.GetDimensions(gi_width, gi_height);
  const float2 position = (float2(pixel) - floor(0.5 * scale)) / scale;
  const int2 base = (int2)floor(position);
  const float2 fraction = frac(position);

  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float z = LinearZ(depth);
  uint open_width, open_height;
  sky_openness.GetDimensions(open_width, open_height);
  const bool write_openness = (open_width == buffer_width && open_height == buffer_height);
  light_change[pixel] = 0.0;
  if (!(depth > 0.0 && z > 0.0) || z > 1.0e6) {
    if (write_openness) sky_openness[pixel] = float4(1.0, 1.0, 1.0, 0.0);
    return;
  }
  const bool gi_receiver_valid = depth > 0.0 && z < 1.0e6;
  const float inv_z = 1.0 / z;

  float visibility = 0.0;
  float3 blocked_lean = 0.0;
  float visibility_weight = 0.0;
  const int diagnostic = (int)clamp(CUSTOM_MGSV_INDIRECT_LIGHTING_DEBUG_VIEW, 0.0, 19.0);
  float3 diagnostic_sum = 0.0;
  float diagnostic_weight = 0.0;
  float3 radiance = 0.0;
  float4 direction = 0.0;
  float weight_sum = 0.0;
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
      if (HasAmbientVisibility(tap)) {
        const float3 tap_lean = occlusion_direction_buffer.Load(int3(q, 0)).xyz;
        if (all(isfinite(tap_lean))) blocked_lean += tap_lean * weight;
      }
      visibility_weight += weight;
      // Valid black GI stays usable; missing or invalid results and taps
      // without valid geometry do not.
      const bool traced = qdepth > 0.0 && qz > 0.0 && qz < 1.0e6;
      if (gi_receiver_valid && traced && HasDiffuseGI(tap)) {
        radiance += tap.rgb * weight;
        direction += direction_buffer.Load(int3(q, 0)) * weight;
        weight_sum += weight;
      }
      // Debug views keep their own weights so invalid GI still shows in the
      // validity view. They never feed the radiance result.
      if (diagnostic >= 2 && diagnostic <= 6 && gi_receiver_valid && traced) {
        diagnostic_sum += diagnostic_buffer.Load(int3(q, 0)).rgb * weight;
        diagnostic_weight += weight;
      }
    }
  }

  // 2. Rebuild the native ambient diffuse exactly as the game upsampled it, so
  // subtracting it from the light buffer leaves direct light unchanged. The
  // trace upsample above differs and cannot be reused for this.
  // The normal is mirrored toward the camera as in the trace.
  const float3 stored_normal = DecodeNormal(normal_buffer.Load(int3(pixel, 0)).xyz);
  const float3 surface_view = normalize(-ViewPos(float2(pixel), z));
  const float3 normal = stored_normal - 2.0 * min(dot(stored_normal, surface_view), 0.0) * surface_view;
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
  // The open share's first moment for this normal: ao of the hemisphere's,
  // 2/3 of the normal, less how far the blocked share leans from blocking
  // every direction alike, which the trace measured around the lighting
  // pixel's normal.
  // The sky's irradiance has a constant, a linear and a quadratic part. The
  // light from the open directions is exact for the first two; for the third,
  // the irradiance's quadratic part is taken at the open directions' mean, so
  // nothing blocked gives 1. Each channel's ambient keeps that light's share
  // of the whole hemisphere's.
  // Uniform light gives ao.
  float3 ambient_visibility = saturate(ao);
  const bool directional = visibility_weight > 1.0e-4 && all(isfinite(normal));
  const float3 view_open_moment = (2.0 / 3.0) * saturate(ao) * normal - blocked_lean / max(visibility_weight, 1.0e-4);
  const float3x3 view_to_sky = float3x3(-sky_view_to_world[0].xyz, -sky_view_to_world[2].xyz, sky_view_to_world[1].xyz);
  const float3 sky_normal = mul(view_to_sky, normal);
  // The sky light the ambient is relit with: the physical sky's where it is
  // drawn.
  float4 relight_sky[12];
  [unroll] for (uint row = 0u; row < 12u; ++row) {
    relight_sky[row] = physical_sky_light.Load(int3(row + 1u, 0, 0));
  }
  const bool sky_drawn = relight_sky[3].w + relight_sky[7].w + relight_sky[11].w > 0.0;
  const bool adds_withheld_light = !sky_drawn && any(withheld_light > 0.0) && sky_light[3].w + sky_light[7].w + sky_light[11].w > 0.0;
  // Without a drawn sky it is the game's sky light plus the withheld light,
  // evenly from above. In the physical sky's, the sea takes the ground's place
  // below the platforms' decks: at once for what faces down, and over 4 units
  // for walls, which go on above them. Radiance L from the upper half (side 1)
  // or the lower (-1) lights a surface with pi L (1 + side * up) / 2.
  float3 even_radiance = 0.0;
  float side = 1.0;
  if (adds_withheld_light) {
    relight_sky = sky_light;
    even_radiance = withheld_light / 3.14159265;
  } else if (sky_drawn) {
    const float4 sea = physical_sky_light.Load(int3(14, 0, 0));
    even_radiance = (sea.rgb - physical_sky_light.Load(int3(13, 0, 0)).rgb)
                    * saturate((sea.a - dot(sky_view_to_world[1], float4(ViewPos(float2(pixel), z), 1.0))) / lerp(0.1, 4.0, saturate(1.0 + sky_normal.z)));
    side = -1.0;
  }
  [unroll] for (uint channel = 0u; channel < 3u; ++channel) {
    relight_sky[channel * 4u + 2u].w += 0.25 * side * even_radiance[channel];
    relight_sky[channel * 4u + 3u].z += 0.25 * side * even_radiance[channel];
    relight_sky[channel * 4u + 3u].w += 0.5 * even_radiance[channel];
  }
  const bool relight = sky_drawn || adds_withheld_light;
  if (directional) {
    const float3 open_moment = mul(view_to_sky, view_open_moment);
    const float open_length = length(open_moment);
    const float3 open_mean = open_length > 1.0e-4 ? open_moment / open_length : sky_normal;
    [unroll] for (uint channel = 0u; channel < 3u; ++channel) {
      const uint first = channel * 4u;
      const float4x4 light = relight ? float4x4(relight_sky[first], relight_sky[first + 1u], relight_sky[first + 2u], relight_sky[first + 3u])
                                      : float4x4(sky_light[first], sky_light[first + 1u], sky_light[first + 2u], sky_light[first + 3u]);
      const float whole = dot(float4(sky_normal, 1.0), mul(light, float4(sky_normal, 1.0)));
      // Irradiance's linear part is 2/3 of the radiance's.
      const float open = saturate(ao) * (dot(open_mean, mul((float3x3)light, open_mean)) + light._44) + 1.5 * dot(light._14_24_34 + light._41_42_43, open_moment);
      if (whole > 1.0e-8) ambient_visibility[channel] = saturate(open / whole);
    }
  }
  float3 ambient = 0.0;
  float3 probe_sum = 0.0;
  float sky_weight = 0.0;
  float probe_visibility = saturate(ao);
  // Where the probes' light comes from, in the sky's frame, and how much of it
  // comes from there (0: evenly from every side).
  float4 probe_toward = float4(sky_normal, 0.0);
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
    const float2 corner = (block + 2.0) * inverse_size;
    sky_weight = dot(weights, saturate(ambient_probe_sum.GatherAlpha(ambient_point_wrap, corner).wzxy));
    // The probes' luminance is taken as a constant plus a linear part over the
    // normal, with the game's sum as the whole at the stored normal. The linear
    // part is shortened until its light is negative from no direction (1.5
    // times its length within the constant), so a blocked direction never adds
    // light. The open directions keep ao of the constant and the linear part
    // of their moment, as for the sky above.
    probe_sum = float3(dot(weights, ambient_probe_sum.GatherRed(ambient_point_wrap, corner).wzxy),
                       dot(weights, ambient_probe_sum.GatherGreen(ambient_point_wrap, corner).wzxy),
                       dot(weights, ambient_probe_sum.GatherBlue(ambient_point_wrap, corner).wzxy));
    const float probe_light = renodx::color::y::from::BT709(probe_sum);
    float3 probe_direction = float3(dot(weights, ambient_probe_direction.GatherRed(ambient_point_wrap, corner).wzxy),
                                    dot(weights, ambient_probe_direction.GatherGreen(ambient_point_wrap, corner).wzxy),
                                    dot(weights, ambient_probe_direction.GatherBlue(ambient_point_wrap, corner).wzxy));
    probe_direction *= saturate(probe_light / max(1.5 * length(probe_direction) + dot(probe_direction, stored_normal), 1.0e-8));
    const float probe_constant = probe_light - dot(probe_direction, stored_normal);
    const float probe_whole = probe_constant + dot(probe_direction, normal);
    const float probe_reach = length(probe_direction);
    if (probe_reach > 1.0e-8 && probe_constant > 1.0e-8) {
      probe_toward = float4(mul(view_to_sky, probe_direction / probe_reach), saturate(1.5 * probe_reach / probe_constant));
    }
    if (directional && probe_whole > 1.0e-8) {
      probe_visibility = saturate((saturate(ao) * probe_constant + 1.5 * dot(probe_direction, view_open_moment)) / probe_whole);
    }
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
  // 3. AO attenuates ambient alone. GI already integrates sampled visibility,
  // so multiplying it by AO again would double-count the same obstruction.
  // Receiving albedo is applied once later by native deferred composition.
  const float3 direct = center_light.rgb - ambient;
  // The game's ambient is the sky's light (its sphere map: exposure times v^T
  // M v) and the probe sum, mixed by the sky's weight, times its own
  // occlusion. Relit, the sky's share takes the relight's sky light (the
  // physical sky's, or the game's plus the withheld light) and the probes' is
  // scaled by the change of the sky's light: on the surface's facing where the
  // probes' light is even, and toward where it comes from as far as it is
  // directional (a room's comes in through its openings). The occlusion is
  // kept.
  float3 relit = ambient;
  if (relight && ambient_valid && all(isfinite(sky_normal))) {
    const float4 v = float4(sky_normal, 1.0);
    [unroll] for (uint channel = 0u; channel < 3u; ++channel) {
      const uint first = channel * 4u;
      const float4x4 game = float4x4(sky_light[first], sky_light[first + 1u], sky_light[first + 2u], sky_light[first + 3u]);
      const float4x4 sky = float4x4(relight_sky[first], relight_sky[first + 1u], relight_sky[first + 2u], relight_sky[first + 3u]);
      const float game_facing = dot(v, mul(game, v));
      const float sky_facing = max(dot(v, mul(sky, v)), 0.0);
      const float4 toward = float4(probe_toward.xyz, 1.0);
      const float game_toward = dot(toward, mul(game, toward));
      // Each within a quarter and four times the change on an upward surface
      // (v = (0, 0, 1, 1)), which bounds it where the game's light in a
      // direction is near zero.
      const float game_up = game._33 + game._34 + game._43 + game._44;
      const float up_scale = game_up > 1.0e-20 ? max(sky._33 + sky._34 + sky._43 + sky._44, 0.0) / game_up : 1.0;
      const float facing_scale = clamp(sky_facing / max(game_facing, 1.0e-20), 0.25 * up_scale, 4.0 * up_scale);
      const float toward_scale = clamp(max(dot(toward, mul(sky, toward)), 0.0) / max(game_toward, 1.0e-20), 0.25 * up_scale, 4.0 * up_scale);
      const float probes = (1.0 - saturate(sky_weight)) * probe_sum[channel];
      const float before = saturate(sky_weight) * sky_exposure.z * max(game_facing, 0.0) + probes;
      const float after = saturate(sky_weight) * sky_exposure.z * sky_facing + probes * lerp(facing_scale, toward_scale, probe_toward.w);
      if (before > 1.0e-8) relit[channel] *= min(after / before, 16.0);
    }
  }
  // The sky's share of the ambient takes the sky's shape and the rest the
  // probes'.
  const float3 applied_visibility = lerp(probe_visibility.xxx, ambient_visibility, saturate(sky_weight));
  // The share of the sky that is open over the surface: the game's ambient over
  // its sky light on that facing, by what the view leaves of it. The occlusion
  // volumes and the light probes, which hold the sky's light around them, lower
  // the first under roofs and in rooms. Each channel has its share, since the
  // probes' light can have another color than the sky's: it comes off a room's
  // walls.
  const float stored_z = min(z, 65504.0);
  if (write_openness) sky_openness[pixel] = float4(1.0, 1.0, 1.0, 0.0);
  if (ambient_valid) {
    const float4 v = float4(mul(view_to_sky, stored_normal), 1.0);
    float3 facing;
    [unroll] for (uint channel = 0u; channel < 3u; ++channel) {
      const uint first = channel * 4u;
      facing[channel] = dot(v, mul(float4x4(sky_light[first], sky_light[first + 1u], sky_light[first + 2u], sky_light[first + 3u]), v));
    }
    const float3 open_light = sky_exposure.z * facing;
    uint captured_width, captured_height;
    captured_environment.GetDimensions(captured_width, captured_height);
    if (any(open_light > 0.0) && captured_width == buffer_width && captured_height == buffer_height) {
      const float4 captured = captured_environment.Load(pixel);
      if (captured.a >= 0.5) {
        captured_environment[pixel] = float4(captured.rgb, 2.0);
        // Pure macro sky openness from the game's probes/occlusion volumes, with
        // an L2 SH ringing guard so a near-zero channel cannot saturate to 1.0.
        const float open_luma = max(renodx::color::y::from::BT709(max(open_light, 0.0)), 1.0e-20);
        if (write_openness) sky_openness[pixel] = float4(saturate(ambient / max(open_light, 0.05 * open_luma)), stored_z);
        float3 bent_normal = normal;
        float open_ao = 1.0;
        if (directional) {
          open_ao = saturate(ao);
          const float open_len = length(view_open_moment);
          const float3 raw_bent = open_len > 1.0e-4 ? view_open_moment / open_len : normal;
          const float3 hemi_bent = raw_bent - min(dot(raw_bent, normal), 0.0) * normal;
          bent_normal = dot(hemi_bent, hemi_bent) > 1.0e-6 ? normalize(hemi_bent) : normal;
        }
        bent_ao[pixel] = float4(bent_normal * 0.5 + 0.5, open_ao);
      }
    }
  }
  const float3 shaded_diffuse = direct + relit * applied_visibility;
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
  // 4. Write the same RGB to both buffers the skin-scattering passes read. Each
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
