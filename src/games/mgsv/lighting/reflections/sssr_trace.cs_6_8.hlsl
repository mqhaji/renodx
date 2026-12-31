// SPDX-License-Identifier: MIT
#include "common.hlsli"
#include "../../atmosphere/sky/atmosphere.hlsli"
#include "../indirect/signal_exposure.hlsli"

// Enhanced reflection trace, run on D3D12 in the diffuse chain's submission,
// before the game composes the frame. For each receiver, sample one GGX
// reflection direction and march it through this frame's depth pyramids. A hit
// gathers the previous frame's lit scene where the hit surface was then; the
// rest falls back to the environment light the game gave the receiver in the
// previous frame, with the sky environment map in place of the sky it holds.
// All of that light is at the previous frame's exposure.
// reflected_light holds the demodulated light (material response and exposure
// divided out) and normalized hit distance in NRD REBLUR packing.
// environment_weight holds the importance weight left for the environment in
// RGB and, in alpha, whether the ray was not blocked by geometry. The other two
// outputs are NRD's guides.

Texture2D<float> depth_pyramid : register(t0);
// The previous frame's scene before its reflections were added: linear light,
// with the G-buffer's view depth in alpha (0: no usable color).
Texture2D<float4> previous_scene : register(t1);
Texture2D<float4> normals : register(t2);
Texture2D<float4> materials : register(t3);
Texture2D<float2> sampling_noise : register(t4);
// The environment light composition gave each pixel in the previous frame,
// with its fog transmission in alpha (negative: none).
Texture2D<float4> previous_environment : register(t5);
// Each cell's farthest depth, from level 1 up.
Texture2D<float> farthest_pyramid : register(t6);
// Per pixel: previous-minus-current UV motion without jitter, the view depth
// the surface had in the previous frame and how far a record of it may differ.
Texture2D<float4> motion : register(t7);
// The environment light the game's light draws added in this frame, before
// its occlusion and fog (alpha below 0.5: not captured).
Texture2D<float4> captured_environment : register(t8);
// The sky environment map with mips, and its level texel: per channel, the
// game's sky light over the map's (atmosphere/sky/sky_environment.cs_5_0.hlsl).
Texture2D<float4> sky_environment : register(t9);
Texture2D<float4> sky_environment_level : register(t10);
// The share of even light each pixel's surface reflected in the previous frame.
Texture2D<float4> previous_response : register(t11);
Texture2D<float2> specular_brdf_lut : register(t12);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> reflected_light : register(u0);
RWTexture2D<float4> environment_weight : register(u1);
RWTexture2D<float4> normal_roughness_output : register(u2);
RWTexture2D<float> view_depth_output : register(u3);

// Under clutter (gratings, railings) a ray can need far more steps than
// this; one that runs out takes the environment. 96 resolves as many rays as
// 128 did before the pyramid held farthest depths.
static const uint MAX_TRACE_STEPS = 96u;

float2 DepthTraceCell(int2 cell, int level) {
  const float nearest = depth_pyramid.Load(int3(cell, level));
  float farthest = nearest;
  if (level > 0) farthest = farthest_pyramid.Load(int3(cell, level));
  return float2(nearest, farthest);
}

#include "../../rendering/depth_trace.hlsli"

bool TraceReflection(float3 origin, float3 direction, int2 receiver, out float2 hit_uv, out float distance) {
  hit_uv = 0.0;
  distance = 0.0;
  const float near_z = GetReflectionDepth(1.0);
  float ray_length = min(GetReflectionDepth(0.0), 1e6);
  if (direction.z < -1e-6) ray_length = min(ray_length, (near_z - origin.z) / direction.z);
  const float3 endpoint = origin + direction * ray_length;
  if (!(ray_length > 0.0) || !(endpoint.z > 0.0)) return false;
  const float2 size = float2(reflection_size);
  DepthTraceRay ray;
  ray.start = ((origin.xy / (origin.z * projection_parameters.xy) + camera_center_offset)
                   * float2(0.5, -0.5)
               + 0.5)
              * size;
  ray.end = ((endpoint.xy / (endpoint.z * projection_parameters.xy) + camera_center_offset)
                 * float2(0.5, -0.5)
             + 0.5)
            * size;
  ray.inverse_start = rcp(origin.z);
  ray.inverse_end = rcp(endpoint.z);
  ray.size = size;
  ray.grid = int2(reflection_size);
  ray.maximum_level = int(maximum_mip);
  ray.maximum_steps = MAX_TRACE_STEPS;
  ray.depth_scale = projection_parameters.z;
  ray.depth_offset = projection_parameters.w;
  // A single depth layer has no back surface. A surface is taken to be a slab
  // REFLECTION_SURFACE_THICKNESS deep plus one pixel's footprint at its depth, rather than
  // accepting any crossed depth. The slab's back is nearer for a nearer
  // surface, so a ray behind the back of a cell's farthest surface is behind
  // every surface in the cell.
  ray.thickness = REFLECTION_SURFACE_THICKNESS;
  ray.footprint = 1.0 + abs(projection_parameters.y) * (2.0 / size.y);
  ray.receiver = receiver;
  DepthTraceResult result;
  if (TraceDepth(ray, result)) {
    hit_uv = result.position / size;
    distance = length(GetReflectionPosition(hit_uv * size, result.raw_depth) - origin);
    return true;
  }
  // A ray that remains in view all the way to the far plane can see the drawn
  // sky. Do not turn an off-screen exit or an exhausted step budget into sky.
  if (result.current >= 1.0 && result.last >= 1.0 && direction.z > 0.0
      && all(ray.end >= 0.0) && all(ray.end < size)
      && depth_pyramid.Load(int3(int2(ray.end), 0)) <= 0.0) {
    hit_uv = clamp(ray.end / size, 0.5 / size, 1.0 - 0.5 / size);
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
  // specular reflection.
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
  const SpecularResponse response = GetSpecularResponse(specular_brdf_lut, linear_clamp, material.rgb, no_v, guide.a);
  const float alpha = max(guide.a * guide.a, SPECULAR_MIN_ALPHA);
  const float a2 = alpha * alpha;
  const float view_root = sqrt(a2 + (1.0 - a2) * no_v * no_v);

  // A single nonnegative estimate includes both screen and environment light.
  // Demodulate the environment by the material response and fog transmission it
  // was composed with; the resolve restores this receiver's response once. The
  // environment is the one composition gave this surface in the previous
  // frame. A surface that was not on screen then takes this frame's captured
  // environment light, which lacks the game's occlusion and the cubes its
  // materials and rain add, until the next frame.
  // The previous pixel can show another surface at the same depth: jitter swaps
  // a grass blade and the ground it stands on. Divided by the blade's much
  // lower response, the ground's light would be many times too bright, and the
  // denoiser would spread it over the ground.
  int2 previous_pixel;
  float4 environment = float4(0.0, 0.0, 0.0, -1.0);
  float3 energy = 0.0;
  if (FindPreviousPixel(pixel, previous_pixel)) {
    environment = previous_environment.Load(int3(previous_pixel, 0));
    energy = previous_response.Load(int3(previous_pixel, 0)).rgb;
  }
  if (!(environment.a >= 0.0) || !all(isfinite(environment)) || !any(energy > 0.0)) {
    environment = float4(captured_environment.Load(int3(pixel, 0)).rgb * (previous_signal_unit / signal_unit), 1.0);
    energy = response.energy * material.a;
  }
  energy *= environment.a;
  const float3 fallback = select(energy > 1e-20, environment.rgb / max(energy, 1e-20), 0.0);
  // How open the sky is over the mirror lobe: the environment's light there over
  // the sky map's, per color channel. That share of it becomes the map along
  // each ray; what it has beyond the sky (baked cubes, lamps) stays.
  float3 openness = 0.0;
  float3 residual = fallback;
  if ((reflection_flags & 8u) != 0u && sky_environment_level.Load(int3(0, 0, 0)).a > 0.5) {
    const float3 mirror = normalize(mul(view_to_world, float4(reflect(-view, normal), 0.0)));
    const float3 expected = sky_environment.SampleLevel(linear_clamp, SkyEnvironmentUv(mirror), SkyEnvironmentMip(alpha)).rgb;
    openness = saturate(fallback / max(expected, 1e-20));
    residual = max(fallback - openness * expected, 0.0);
  }
  const float bias = max(1e-4, abs(position.z) * 1e-5);
  float bound;
  const float3 local_half = SampleSpecularVisibleNormal(local_view, alpha, noise, bound);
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
    // The BRDF over the visible-normal GGX sampling PDF, in which the
    // distribution cancels: Fresnel times the masking of the light. Energy
    // compensation scales the whole lobe, so it cancels in the demodulation too.
    // Importance weights can exceed one; capping them would discard valid
    // reflected energy.
    const float light_root = sqrt(a2 + (1.0 - a2) * no_l * no_l);
    const float masking = no_l * (bound * no_v + view_root) / max(no_l * view_root + no_v * light_root, 1e-20);
    const float fresnel = pow(1.0 - saturate(dot(view, sampled_half)), 5.0);
    const float3 weight = select(response.single > 0.0, (material.rgb * (1.0 - fresnel) + fresnel) * masking / max(response.single, 1e-20), 0.0);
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
          const float4 previous_sample = previous_scene.Load(int3(previous_hit, 0));
          // Sky pixels clamp to MAX_STORED_DEPTH (60000); reject foreground objects that reprojected onto sky.
          if (!sky_hit || previous_sample.a >= 59400.0) {
            // Fade screen light out near the screen edge, where the next ray
            // leaves the screen and takes the environment; the faded share
            // takes the environment too, unblocked.
            const float edge = min(min(hit_uv.x, hit_uv.y), min(1.0 - hit_uv.x, 1.0 - hit_uv.y));
            const float confidence = smoothstep(0.0, 0.025, edge);
            light = previous_sample.rgb * weight * confidence;
            remaining_weight = weight * (1.0 - confidence);
          }
        }
      }
    }
    // Confirmed geometry blocks the environment only where it faces away from
    // the ray. Accepted screen radiance already contains visibility.
    float3 environment_light = residual;
    if (any(openness > 0.0)) environment_light += openness * sky_environment.SampleLevel(linear_clamp, SkyEnvironmentUv(normalize(mul(view_to_world, float4(direction, 0.0)))), 0.0).rgb;
    light += environment_light * remaining_weight * (blocked ? 1.0 - environment_occlusion_strength : 1.0);
  }
  const float normalized_distance = REBLUR_FrontEnd_GetNormHitDist(hit_distance_for_denoiser, position.z, hit_distance_parameters, guide.a);
  reflected_light[pixel] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(light / previous_signal_unit, normalized_distance, true);
  environment_weight[pixel] = float4(remaining_weight, (reflection_flags & 16u) != 0u ? dot(openness, 1.0 / 3.0) : visibility);
}
