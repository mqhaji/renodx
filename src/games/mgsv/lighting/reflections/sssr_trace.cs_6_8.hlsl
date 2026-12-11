// SPDX-License-Identifier: MIT
#include "common.hlsli"
#include "../../sky/atmosphere.hlsli"

// Enhanced reflection trace, run on D3D12 in the diffuse chain's submission,
// before the game composes the frame. For each receiver, sample one GGX
// reflection direction and march it through this frame's depth pyramids. A hit
// gathers the previous frame's lit scene where the hit surface was then; the
// rest falls back to the environment light the game gave the receiver in the
// previous frame, with the sky environment map in place of the sky it holds.
// reflected_light holds the demodulated light (material response divided out)
// and normalized hit distance in NRD REBLUR packing. environment_weight holds
// the importance weight left for the environment in RGB and, in alpha, whether
// the ray was not blocked by geometry. The other two outputs are NRD's guides.

Texture2D<float> depth_pyramid : register(t0);
// The previous frame's scene before its reflections were added: linear light,
// with the G-buffer's view depth in alpha (0: no usable color).
Texture2D<float4> previous_scene : register(t1);
Texture2D<float4> normals : register(t2);
Texture2D<float4> materials : register(t3);
Texture2D<float4> brdf_table : register(t4);
Texture2D<float2> sampling_noise : register(t5);
// The environment light composition gave each pixel in the previous frame,
// with its fog transmission in alpha (negative: none).
Texture2D<float4> previous_environment : register(t6);
// Each cell's farthest depth, from level 1 up.
Texture2D<float> farthest_pyramid : register(t7);
// Per pixel: previous-minus-current UV motion without jitter, the view depth
// the surface had in the previous frame and how far a record of it may differ.
Texture2D<float4> motion : register(t8);
// The environment light the game's light draws added in this frame, before
// its occlusion and fog (alpha below 0.5: not captured).
Texture2D<float4> captured_environment : register(t9);
// The sky environment map with mips, and its level texel: per channel, the
// game's sky light over the map's (sky/sky_environment.cs_5_0.hlsl).
Texture2D<float4> sky_environment : register(t10);
Texture2D<float4> sky_environment_level : register(t11);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> reflected_light : register(u0);
RWTexture2D<float4> environment_weight : register(u1);
RWTexture2D<float4> normal_roughness_output : register(u2);
RWTexture2D<float> view_depth_output : register(u3);

// Under clutter (gratings, railings) a ray can need far more steps than
// this; one that runs out takes the environment. 96 resolves as many rays as
// 128 did before the pyramid held farthest depths.
static const uint MAX_TRACE_STEPS = 96u;

// Trace the projected segment through the depth pyramid's cells, moving up a
// level after a cell the ray cannot hit in and down when a cell may hold a
// hit. A cell cannot hold a hit when the ray stays in front of its nearest
// surface or stays behind the back of its farthest one. Without the second
// test a ray behind foreground geometry would cross it one pixel at a time.
// Reciprocal view depth is linear along the screen-space segment; view depth
// itself is not.
bool TraceReflection(float3 origin, float3 direction, int2 receiver, out float2 hit_uv, out float distance) {
  hit_uv = 0.0;
  distance = 0.0;
  const float near_z = GetReflectionDepth(1.0);
  float ray_length = min(GetReflectionDepth(0.0), 1e6);
  if (direction.z < -1e-6) ray_length = min(ray_length, (near_z - origin.z) / direction.z);
  const float3 endpoint = origin + direction * ray_length;
  if (!(ray_length > 0.0) || !(endpoint.z > 0.0)) return false;
  const float2 size = float2(reflection_size);
  const float2 start = ((origin.xy / (origin.z * projection_parameters.xy) + camera_center_offset)
                            * float2(0.5, -0.5)
                        + 0.5)
                       * size;
  const float2 end = ((endpoint.xy / (endpoint.z * projection_parameters.xy) + camera_center_offset)
                          * float2(0.5, -0.5)
                      + 0.5)
                     * size;
  const float2 delta = end - start;
  if (!all(isfinite(delta)) || dot(delta, delta) < 1e-8) return false;
  const bool2 moving = abs(delta) >= 1e-8;
  const float2 inverse_delta = select(moving, rcp(delta), 0.0);
  float last = 1.0;
  [unroll]
  for (uint axis = 0u; axis < 2u; ++axis) {
    if (moving[axis]) last = min(last, max(-start[axis] * inverse_delta[axis], (size[axis] - start[axis]) * inverse_delta[axis]));
  }
  const float epsilon = 1e-3 / max(length(delta), 1.0);
  const float inverse_start = rcp(origin.z);
  const float inverse_end = rcp(endpoint.z);
  // A single depth layer has no back surface. A surface is taken to be a slab
  // REFLECTION_SURFACE_THICKNESS deep plus one pixel's footprint at its depth, rather than
  // accepting any crossed depth. The slab's back is nearer for a nearer
  // surface, so a ray behind the back of a cell's farthest surface is behind
  // every surface in the cell.
  const float footprint = 1.0 + abs(projection_parameters.y) * (2.0 / size.y);
  float current = epsilon;
  int level = 0;
  [loop]
  for (uint step = 0u; step < MAX_TRACE_STEPS && current < last; ++step) {
    const float2 position = start + current * delta;
    if (any(position < 0.0) || any(position >= size)) return false;
    const int2 pixel = int2(position);
    const int2 mip_size = max(int2(reflection_size) >> level, 1);
    const int2 cell = min(pixel >> level, mip_size - 1);
    const float2 lower = float2(cell << level);
    const float2 upper = float2(cell.x + 1 == mip_size.x ? reflection_size.x : (cell.x + 1) << level,
                                cell.y + 1 == mip_size.y ? reflection_size.y : (cell.y + 1) << level);
    const float2 boundary = float2(delta.x > 0.0 ? upper.x : lower.x, delta.y > 0.0 ? upper.y : lower.y);
    const float2 crossing = select(moving, (boundary - start) * inverse_delta, 1e30);
    const float next = min(last, max(min(crossing.x, crossing.y), current + epsilon));
    // Nearest and farthest raw depth of the cell; the same at level 0.
    const float raw_depth = depth_pyramid.Load(int3(cell, level));
    float farthest_depth = raw_depth;
    if (level > 0) farthest_depth = farthest_pyramid.Load(int3(cell, level));
    const float surface_inverse_z = (raw_depth - projection_parameters.w) / projection_parameters.z;
    const float inverse_z0 = lerp(inverse_start, inverse_end, current);
    const float inverse_z1 = lerp(inverse_start, inverse_end, next);
    // Background, or a depth that is not a number, has no surface to hit.
    const bool in_front = !(raw_depth > 0.0) || min(inverse_z0, inverse_z1) > surface_inverse_z;
    const bool behind = farthest_depth > 0.0 && max(inverse_z0, inverse_z1) * (GetReflectionDepth(farthest_depth) * footprint + REFLECTION_SURFACE_THICKNESS) < 1.0;
    if (in_front || behind) {
      current = next + epsilon;
      level = min(level + 1, int(maximum_mip));
      continue;
    }
    if (level > 0) {
      --level;
      continue;
    }
    // Neither in front of this pixel's surface nor behind its slab: a hit,
    // unless the pixel is the receiver's own neighborhood.
    if (max(abs(pixel.x - receiver.x), abs(pixel.y - receiver.y)) > 1) {
      const float t = saturate((surface_inverse_z - inverse_start) / (inverse_end - inverse_start));
      // Kept inside the pixel that was tested: the segment ends on its border,
      // and the caller reads the hit's normal and color at this position.
      const float2 hit = clamp(abs(inverse_end - inverse_start) > 1e-10 ? start + clamp(t, current, next) * delta : position,
                               float2(pixel) + 0.001, float2(pixel) + 0.999);
      hit_uv = hit / size;
      distance = length(GetReflectionPosition(hit_uv * size, raw_depth) - origin);
      return true;
    }
    current = next + epsilon;
  }
  // A ray that remains in view all the way to the far plane can see the drawn
  // sky. Do not turn an off-screen exit or an exhausted step budget into sky.
  if (current >= 1.0 && last >= 1.0 && direction.z > 0.0
      && all(end >= 0.0) && all(end < size)
      && depth_pyramid.Load(int3(int2(end), 0)) <= 0.0) {
    hit_uv = clamp(end / size, 0.5 / size, 1.0 - 0.5 / size);
    distance = 0.0;  // Sky has an angular footprint, not a surface distance.
    return true;
  }
  return false;
}

// The previous frame's pixel that showed the surface now at pixel. False
// where it was off screen, something else was there, or that frame cannot be
// read.
bool FindPreviousPixel(int2 pixel, out int2 previous) {
  previous = 0;
  if ((reflection_flags & 4u) == 0u) return false;
  const float4 moved = motion.Load(int3(pixel, 0));
  const float2 uv = (float2(pixel) + 0.5) / float2(reflection_size) - current_jitter_uv + moved.xy + previous_jitter_uv;
  if (any(uv < 0.0) || any(uv >= 1.0)) return false;
  previous = int2(uv * float2(reflection_size));
  const float recorded = previous_scene.Load(int3(previous, 0)).a;
  return recorded > 0.0 && abs(recorded - moved.z) <= moved.w;
}

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  if (any(id.xy >= reflection_size)) return;
  const int2 pixel = id.xy;
  reflected_light[pixel] = 0.0;
  environment_weight[pixel] = float4(0.0, 0.0, 0.0, 1.0);
  const float4 guide = normals.Load(int3(pixel, 0));
  const float4 material = materials.Load(int3(pixel, 0));
  // A surface that is not a receiver, or has no reflection rate, is not
  // traced and the resolve writes its result itself. It lies outside NRD's
  // denoising range: its zero light would be blurred into reflective pixels
  // beside it on the same plane.
  if (guide.a < 0.0 || material.a <= 0.0) {
    normal_roughness_output[pixel] = NRD_FrontEnd_PackNormalAndRoughness(float3(0.0, 0.0, 1.0), 1.0, 0.0);
    view_depth_output[pixel] = 1e6;
    return;
  }

  // The receiver, material response and tangent frame are shared by all rays.
  // Directions are sampled from the GGX lobe, so each hit distance tracks the
  // specular reflection; the radiance estimate still evaluates both single
  // and multiple scattering below.
  const float3 position = GetReflectionPosition(float2(pixel) + 0.5, depth_pyramid.Load(int3(pixel, 0)));
  const float3 view = normalize(-position);
  // Normals facing away from the camera are flipped, for NRD's guide too.
  const float3 normal = guide.xyz * (dot(guide.xyz, view) < 0.0 ? -1.0 : 1.0);
  normal_roughness_output[pixel] = NRD_FrontEnd_PackNormalAndRoughness(normalize(mul(view_to_world, float4(normal, 0.0))), guide.a, 0.0);
  view_depth_output[pixel] = position.z;
  const float3 tangent = normalize(cross(abs(normal.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0), normal));
  const float3 bitangent = cross(normal, tangent);
  const float3 local_view = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
  // Read the FAST noise atlas on this pass's pixel grid. Its 32 layers are
  // stacked vertically; the scene's camera sample, not Present, picks the
  // layer. The camera's jitter can repeat every 32 samples too, which would
  // give each jitter position the same layer forever, so each cycle of 32
  // also moves the tile across the screen. Decode each byte at its bin
  // center to keep the GGX input strictly inside (0, 1).
  const uint2 noise_shift = (reflection_sample >> 5u) * uint2(79u, 51u);
  const uint2 noise_pixel = uint2((id.x + noise_shift.x) & 127u, ((id.y + noise_shift.y) & 127u) + (reflection_sample & 31u) * 128u);
  const float2 noise = (sampling_noise.Load(int3(noise_pixel, 0)) * 255.0 + 0.5) / 256.0;
  const float no_v = saturate(local_view.z);
  const float3 integral = GetSpecularBRDFIntegral(brdf_table, no_v, guide.a);
  const SpecularResponse response = GetSpecularResponse(material.rgb, integral);
  const float alpha = max(guide.a * guide.a, SPECULAR_MIN_ALPHA);
  const float a2 = alpha * alpha;
  const float view_root = sqrt(a2 + (1.0 - a2) * no_v * no_v);

  // A single nonnegative estimate includes both screen and environment light.
  // Demodulate the environment by this receiver's material response and fog
  // transmission; the resolve restores that response exactly once. The
  // environment is the one composition gave this surface in the previous
  // frame. A surface that was not on screen then takes this frame's captured
  // environment light, which lacks the game's occlusion and the cubes its
  // materials and rain add, until the next frame.
  int2 previous_pixel;
  float4 environment = float4(0.0, 0.0, 0.0, -1.0);
  if (FindPreviousPixel(pixel, previous_pixel)) environment = previous_environment.Load(int3(previous_pixel, 0));
  if (!(environment.a >= 0.0) || !all(isfinite(environment))) environment = float4(captured_environment.Load(int3(pixel, 0)).rgb, 1.0);
  const float3 energy = response.energy * material.a * environment.a;
  const float3 fallback = select(energy > 1e-20, environment.rgb / max(energy, 1e-20), 0.0);
  // How open the sky is over the mirror lobe: the game's light there over the
  // map's at the game's level. That share of the game's light becomes the
  // map; what it has beyond the sky (lamps) stays.
  float openness = 0.0;
  float3 residual = fallback;
  const float4 sky_level = sky_environment_level.Load(int3(0, 0, 0));
  if ((reflection_flags & 8u) != 0u && sky_level.a > 0.5) {
    const float3 mirror = normalize(mul(view_to_world, float4(reflect(-view, normal), 0.0)));
    const float3 expected = sky_level.rgb * sky_environment.SampleLevel(linear_clamp, SkyEnvironmentUv(mirror), clamp(log2(alpha) + 6.0, 0.0, 8.0)).rgb;
    openness = saturate(dot(fallback, 1.0) / max(dot(expected, 1.0), 1e-20));
    residual = max(fallback - openness * expected, 0.0);
  }
  const float bias = max(1e-4, abs(position.z) * 1e-5);
  const float3 local_half = SampleSpecularVisibleNormal(local_view, alpha, noise);
  const float3 sampled_half = tangent * local_half.x + bitangent * local_half.y + normal * local_half.z;
  const float3 direction = reflect(-view, sampled_half);
  const float no_l = dot(normal, direction);
  float3 light = 0.0;
  float3 remaining_weight = 0.0;
  float visibility = 1.0;
  // Zero is NRD's no-hit distance.
  float hit_distance_for_denoiser = 0.0;
  // A direction below the surface contributes zero radiance and no hit.
  [branch]
  if (no_l > 0.0) {
    // Evaluate the full BRDF (single plus reciprocal multiple scattering) over
    // the visible-normal GGX sampling PDF.
    const float3 half_vector = normalize(view + direction);
    const float no_h = saturate(dot(normal, half_vector));
    const float light_root = sqrt(a2 + (1.0 - a2) * no_l * no_l);
    // Avoid subtracting nearly equal values at sharp normal incidence.
    const float denominator = (1.0 - no_h) * (1.0 + no_h) + a2 * no_h * no_h;
    const float distribution = a2 / (SPECULAR_BRDF_PI * denominator * denominator);
    const float pdf = distribution / (2.0 * (no_v + view_root));
    const float cosine_pdf = no_l / SPECULAR_BRDF_PI;
    const float fresnel = pow(1.0 - saturate(dot(view, half_vector)), 5.0);
    const float3 single = (material.rgb * (1.0 - fresnel) + fresnel) * distribution * no_l
                          / max(2.0 * (no_l * view_root + no_v * light_root), 1e-20);
    const float3 light_integral = GetSpecularBRDFIntegral(brdf_table, no_l, guide.a);
    const float3 multiple = response.multiple_scattering * (1.0 - integral.x - integral.y)
                            * (1.0 - light_integral.x - light_integral.y) * cosine_pdf / max(1.0 - integral.z, 1e-6);
    // Demodulate by the complete response. Importance weights can exceed one;
    // capping them would discard valid reflected energy.
    const float3 weight = select(response.energy > 0.0, (single + multiple) / max(pdf * response.energy, 1e-20), 0.0);
    remaining_weight = weight;
    // Whether the environment's share of this ray is blocked: geometry was
    // hit and its color could not be used.
    bool blocked = false;
    float2 hit_uv;
    float hit_distance;
    const bool hit = TraceReflection(position + normal * bias, direction, pixel, hit_uv, hit_distance);
    hit_distance_for_denoiser = NRD_FP16_MAX;
    if (hit) {
      const int2 hit_pixel = min(int2(hit_uv * reflection_size), int2(reflection_size) - 1);
      const float4 hit_normal = normals.Load(int3(hit_pixel, 0));
      const bool sky_hit = depth_pyramid.Load(int3(hit_pixel, 0)) <= 0.0;
      visibility = sky_hit ? 1.0 : 0.0;
      blocked = !sky_hit;
      // A rejected source color still represents a geometric blocker. Sky and
      // unresolved exits use a long distance, never a false zero-distance hit.
      if (!sky_hit) hit_distance_for_denoiser = hit_distance;
      if (sky_hit || (all(isfinite(hit_normal.xyz)) && dot(hit_normal.xyz, -direction) > 0.0)) {
        // The hit surface's color is not known yet in this frame, so it comes
        // from the previous frame's pixel that showed the surface: that
        // pixel's own color, since a filtered read would mix in the background
        // across a silhouette. A surface that pixel did not show (newly in
        // view, or the first frame) takes the environment, unblocked.
        blocked = false;
        int2 previous_hit;
        if (FindPreviousPixel(hit_pixel, previous_hit)) {
          // Fade screen light out near the screen edge, where the next ray
          // leaves the screen and takes the environment; the faded share
          // takes the environment too, unblocked.
          const float edge = min(min(hit_uv.x, hit_uv.y), min(1.0 - hit_uv.x, 1.0 - hit_uv.y));
          const float confidence = smoothstep(0.0, 0.025, edge);
          light = previous_scene.Load(int3(previous_hit, 0)).rgb * weight * confidence;
          remaining_weight = weight * (1.0 - confidence);
        }
      }
    }
    // Confirmed geometry blocks the environment only where it faces away from
    // the ray. Accepted screen radiance already contains visibility.
    float3 environment_light = residual;
    if (openness > 0.0) environment_light += openness * sky_environment.SampleLevel(linear_clamp, SkyEnvironmentUv(normalize(mul(view_to_world, float4(direction, 0.0)))), 0.0).rgb;
    light += environment_light * remaining_weight * (blocked ? 1.0 - environment_occlusion_strength : 1.0);
  }
  const float normalized_distance = REBLUR_FrontEnd_GetNormHitDist(hit_distance_for_denoiser, position.z, hit_distance_parameters, guide.a);
  reflected_light[pixel] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(light, normalized_distance, true);
  environment_weight[pixel] = float4(remaining_weight, (reflection_flags & 16u) != 0u ? openness : visibility);
}
