// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// GT-VBGI trace (ground-truth visibility-bitmask global illumination), run at
// the diffuse lighting resolution before the game's skin-scattering passes.
//
// For each receiver, search the depth buffer in both screen directions along
// several slices around the view direction. Each depth sample covers a range of
// angles in the slice; a 32-bit mask records which angles are already blocked.
// The same samples give ambient visibility (AO) and the diffuse light bounced
// from newly blocked angles (GI).
//
// Reads native reverse-Z depth, encoded normals, IS-FAST noise, and linear
// pre-exposed source radiance (prepared by CopyBuffer, or rebuilt here from the
// source inputs when it is missing).
// Writes GI and AO to lighting_output, the GI's change with facing to
// direction_output and the blocked share's direction to
// occlusion_direction_output, packed as in indirect_diffuse.hlsli, and debug
// views to diagnostic_output. The temporal pass (gtvbgi_temporal)
// averages GI and AO over frames, and the application pass (gtvbgi_add) applies
// AO only to native ambient and adds GI.

#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../indirect_diffuse.hlsli"
#include "../source_radiance.hlsli"

#define AO_PI 3.14159265358979323846
// Each mask bit covers an equal share of the slice's cosine-weighted measure.
#define AO_SECTORS 32u
// How far each side of a slice searches, as a share of the render width. In a
// sweep at the Mother Base containers, shorter reaches lost a wall's farther
// occluders and bounce light, and longer ones spread the steps thinner for no
// gain.
#define AO_SEARCH_RADIUS 0.52
// The most an occluder is taken to be thick, in game units. The automatic
// thickness grows with how far an occluder runs along the search, which on a
// long continuous surface (a Mother Base pillar and the deck it joins) reached
// tens of units. Slabs that deep, under the random scale, now and then swung
// across a shaded pixel's hemisphere and lit it with a sunlit surface it cannot
// see: red specks that flashed from frame to frame. Up to 4 units they are gone.
#define AO_MAX_OCCLUDER_THICKNESS 4.0
// Foliage (grass, bushes and tree leaves) is G-buffer material 43. A direction
// that only foliage blocks keeps this share of the ambient light, through the
// leaves and the gaps between them smaller than a pixel; where two or more
// separate leafy occluders cover it, its square. Opaque blocking turned bushes
// into dark blobs.
#define AO_FOLIAGE_MATERIAL 43u
#define AO_FOLIAGE_PASS     0.5
// The least cosine between a sample's direction and the receiver's normal
// used to weight it in the GI's direction, so a sample near the horizon
// cannot outweigh the rest.
#define AO_DIRECTION_MIN_COSINE 0.25
// Sine of how far behind a source's surface a receiver may lie and still take
// its light (about 3 degrees), which covers the error of a facing rebuilt from
// depth.
#define AO_BACKFACE_MARGIN 0.05
// How far, as a share of the depth change over a search step, the depth may
// miss the slope of the step before and still count as the same surface.
#define AO_SURFACE_SLOPE 0.25

Texture2D<float4> depth_buffer : register(t0);
Texture2D<float4> normal_buffer : register(t1);
Texture2DArray<float2> fast_noise : register(t6);
Texture2D<float4> native_material : register(t7);

Texture2D<float4> source_diffuse : register(t3);
Texture2D<float4> source_albedo : register(t4);
Texture2D<float4> clean_material : register(t11);
Texture2D<uint4> material_owner : register(t12);
Texture2D<float4> prepared_source : register(t13);
RWTexture2D<float4> direction_output : register(u0);
RWTexture2D<float4> lighting_output : register(u1);
RWTexture2D<float4> diagnostic_output : register(u2);
RWTexture2D<float4> occlusion_direction_output : register(u3);

// Returns a mask with sectors [first, end) set. Empty and full ranges are
// handled first because shifting a 32-bit value by 32 is undefined.
uint GetSectorMask(uint first, uint end) {
  if (end <= first || first >= AO_SECTORS) return 0u;
  uint high = 0xFFFFFFFFu;
  if (end < AO_SECTORS) high = (1u << end) - 1u;
  return high & ~((1u << first) - 1u);
}

// Importance-sample slice directions toward the projected surface normal, as
// in mode 3 of the reference shader. This spends more slices where diffuse
// light matters. The asin form avoids the precision loss of the reference's
// formula when the stretch is small.
float2 SampleCosineSliceDirection(float2 normal_xy, float phase) {
  const float angle = phase * AO_PI;
  float2 direction = float2(cos(angle), sin(angle));
  const float normal_length = length(normal_xy);
  if (normal_length == 0.0) return direction;
  direction *= dot(direction, normal_xy) < 0.0 ? -1.0 : 1.0;
  const float2 aligned_normal = normal_xy / normal_length;
  const float x = direction.x * aligned_normal.y - direction.y * aligned_normal.x;
  float stretch_weight = saturate(normal_length);
  stretch_weight += (stretch_weight - stretch_weight * stretch_weight) * 0.15;
  const float stretch = stretch_weight * (AO_PI * 0.5);
  const float y = asin(clamp(x * sin(stretch), -1.0, 1.0)) / stretch;
  const float aligned_x = sqrt(saturate(1.0 - y * y));
  return float2(aligned_x * aligned_normal.x - y * aligned_normal.y, y * aligned_normal.x + aligned_x * aligned_normal.y);
}

// Cumulative cosine-weighted measure along a slice. x spans the receiver's
// hemisphere; endpoints must be handled before evaluating the interior formula.
// sin_n and cdf_scale (the reciprocal of the measure's total) are fixed per
// slice, so the caller computes them once.
float GetSliceCosineCDF(float x, float normal_angle, float cos_n, float sin_n, float cdf_scale,
                        bool direction_is_right) {
  if (x <= 0.0 || x >= 1.0) return x;
  const float phi = x * AO_PI - AO_PI * 0.5;
  const float constant_weight = direction_is_right ? 3.0 : 1.0;
  const float cosine_weight = direction_is_right ? -1.0 : 1.0;
  const float angle_weight = direction_is_right ? 4.0 : 0.0;
  return (constant_weight * cos_n + cosine_weight * cos(normal_angle - 2.0 * phi)
          + (angle_weight * normal_angle + cosine_weight * 2.0 * phi + AO_PI) * sin_n)
         * cdf_scale;
}

// The point x of the slice whose cumulative measure is share: bisection, then
// a straight line between the last bracket's ends.
float InverseSliceCDF(float share, float normal_angle, float cos_n, float sin_n, float cdf_scale) {
  if (share <= 0.0 || share >= 1.0) return saturate(share);
  const float view_x = normal_angle / AO_PI + 0.5;
  float2 x = float2(0.0, 1.0);
  float2 measure = float2(0.0, 1.0);
  [unroll] for (int step = 0; step < 8; ++step) {
    const float middle = 0.5 * (x.x + x.y);
    const float at_middle = GetSliceCosineCDF(middle, normal_angle, cos_n, sin_n, cdf_scale, middle >= view_x);
    if (at_middle < share) {
      x.x = middle;
      measure.x = at_middle;
    } else {
      x.y = middle;
      measure.y = at_middle;
    }
  }
  return lerp(x.x, x.y, saturate((share - measure.x) / max(measure.y - measure.x, 1e-12)));
}

// Antiderivatives, along the view direction (x) and the slice direction (y),
// of a direction at angle t from the view direction times sin(t) cos(t - a),
// the slice's measure on the side of positive t for a normal at angle a.
float2 SliceMomentAntiderivative(float t, float a) {
  return float2(-cos(3.0 * t - a) / 12.0 - cos(t + a) / 4.0,
                sin(t - a) / 2.0 - sin(3.0 * t - a) / 12.0 - sin(t + a) / 4.0);
}

// Returns the sectors one depth sample blocks (x) and those its own slab
// covers (y). The sample is treated as a slab from its depth to depth +
// thickness, not as an infinitely thick wall. For occlusion its back reaches
// at least as far as the back of the occluder it belongs to, taken from where
// that occluder started (occluder_start, view space). Those extra sectors show
// the occluder's hidden part, not the surface the sample saw, so only the
// sample's own slab sends its light (y). A joined sample continues the surface
// of the sample before it: that surface also blocks the angles between the two
// and sends this sample's light. last_front_cosine carries the previous
// sample's direction in and this sample's out; above 1 means there is none.
uint2 GetCoverageMask(float3 sample_point, float thickness, float3 occluder_start, bool joined,
                      inout float last_front_cosine, float3 position, float3 view_direction, float side,
                      float normal_angle, float cos_n, float sin_n, float cdf_scale, float sector_offset) {
  // Project the slab's ends into the slice. Moving a view-space point back
  // along its camera ray scales it.
  const float3 front = sample_point - position;
  const float3 back = sample_point * (1.0 + thickness / sample_point.z) - position;
  const float3 start_back = occluder_start * (1.0 + thickness / occluder_start.z) - position;
  const float3 lengths_squared = float3(dot(front, front), dot(back, back), dot(start_back, start_back));
  if (any(lengths_squared < 1e-12)) {
    last_front_cosine = 2.0;
    return 0u;
  }
  float3 cosines = clamp(float3(dot(front, view_direction), dot(back, view_direction), dot(start_back, view_direction)) * rsqrt(lengths_squared), -1.0, 1.0);
  const float front_cosine = cosines.x;
  if (joined && last_front_cosine <= 1.0) {
    cosines.x = max(cosines.x, last_front_cosine);
    cosines.y = min(cosines.y, last_front_cosine);
  }
  last_front_cosine = front_cosine;
  // Front, own back, and the occluder's back.
  float3 horizon = saturate(acos(float3(cosines.x, cosines.y, min(cosines.y, cosines.z))) * (side / AO_PI) + normal_angle / AO_PI + 0.5);
  horizon.x = GetSliceCosineCDF(horizon.x, normal_angle, cos_n, sin_n, cdf_scale, side > 0.0);
  horizon.y = GetSliceCosineCDF(horizon.y, normal_angle, cos_n, sin_n, cdf_scale, side > 0.0);
  horizon.z = GetSliceCosineCDF(horizon.z, normal_angle, cos_n, sin_n, cdf_scale, side > 0.0);
  const uint3 sectors = (uint3)floor(saturate(horizon + sector_offset) * float(AO_SECTORS));
  // The search's direction decides which end is which.
  return side < 0.0 ? uint2(GetSectorMask(sectors.z, sectors.x), GetSectorMask(sectors.y, sectors.x))
                    : uint2(GetSectorMask(sectors.x, sectors.z), GetSectorMask(sectors.x, sectors.y));
}

// Linear, pre-exposed outgoing radiance of one full-resolution pixel (albedo
// was decoded by its sRGB view): the prepared source where it exists, else
// rebuilt from the source inputs. Alpha only flags a cube-material fallback.
float4 LoadTraceSource(int2 pixel, float depth, bool prepared_available) {
  // One return: FXC reports a value returned early from a branch as
  // potentially uninitialized.
  float4 source;
  [branch] if (prepared_available) {
    source = prepared_source.Load(int3(pixel, 0));
  } else {
    source = LoadSourceRadiance(source_diffuse, source_albedo, native_material, clean_material, material_owner,
                                pixel, uint2(buffer_width, buffer_height), normal_buffer.Load(int3(pixel, 0)), depth, true);
  }
  return source;
}

[numthreads(8, 8, 1)] void main(uint3 thread_id : SV_DispatchThreadID) {
  // 1. Pick one full-resolution receiver for this lighting pixel. The lighting
  // grid is rounded up, so clamp its last receiver to the render edge.
  const uint2 ao_pixel = thread_id.xy;
  uint ao_width, ao_height;
  lighting_output.GetDimensions(ao_width, ao_height);
  if (ao_pixel.x >= ao_width || ao_pixel.y >= ao_height) return;
  uint prepared_width, prepared_height;
  prepared_source.GetDimensions(prepared_width, prepared_height);
  const bool prepared_available = prepared_width == buffer_width && prepared_height == buffer_height;
  const int diagnostic = (int)CUSTOM_MGSV_INDIRECT_LIGHTING_DEBUG_VIEW;
  // Debug views 2 to 6 read diagnostic_output. Fill it first so pixels that
  // exit early still show a defined value.
  if (diagnostic >= 2 && diagnostic <= 6) {
    diagnostic_output[ao_pixel] = diagnostic == 4 ? float4(1.0, 0.0, 0.0, 1.0) : float4(0.0, 0.0, 0.0, 1.0);
    if (diagnostic == 6) diagnostic_output[ao_pixel] = 1.0;
  }

  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  const int2 receiver_pixel = min((int2)floor((float2(ao_pixel) + 0.5) * scale),
                                  int2(buffer_width, buffer_height) - 1);
  const float depth = depth_buffer.Load(int3(receiver_pixel, 0)).x;
  const float z = LinearZ(depth);
  direction_output[ao_pixel] = 0.0;
  occlusion_direction_output[ao_pixel] = 0.0;
  if (!(depth > 0.0 && z > 0.0) || z > 1.0e6) {
    lighting_output[ao_pixel] = PackIndirectDiffuse(0.0, false, 1.0, true);
    return;
  }

  // 2. Reconstruct the receiver in view space. Thin foliage may have shading
  // normals facing away from the camera. Mirror the normal's view component
  // when it faces away; this changes smoothly, unlike flipping the whole
  // normal.
  const float2 pixel = float2(receiver_pixel);
  float3 normal = DecodeNormal(normal_buffer.Load(int3(receiver_pixel, 0)).xyz);
  const float3 surface_position = ViewPos(pixel, z);
  const float3 surface_view = normalize(-surface_position);
  normal -= 2.0 * min(dot(normal, surface_view), 0.0) * surface_view;
  // The search's samples are rebuilt at the pixel centers whose depth they
  // read (below), so the receiver's own surface lies on its plane and does not
  // shade it. What is left to clear is rounding. The scene depth is a 32-bit
  // float, so the view depth it gives is good to about one part in 2^23: the
  // receiver and a neighbor can each be half of that off, and rebuilding their
  // positions rounds about as much again. Four parts in 2^23 of the view depth
  // cover both. Keep the biased point on the view-facing side of the receiver
  // plane; half the available distance leaves a margin for nearly tangent
  // normals.
  const float offset = min(4.76837158e-7 * z, 0.5 * max(dot(normal, -surface_position), 0.0));
  const float3 position = surface_position + normal * offset;
  const float3 view_direction = normalize(-position);
  // The reference CDF assumes a view-facing receiver. Do not extrapolate its
  // measure to backfacing shading normals; use neutral visibility instead.
  if (any(!isfinite(normal)) || !(position.z > 0.0) || dot(normal, view_direction) < 0.0) {
    // The Result Validity view colors each rejection reason.
    if (diagnostic == 4) {
      float3 reason = float3(0.0, 0.0, 1.0);
      if (any(!isfinite(normal)))
        reason = float3(1.0, 1.0, 0.0);
      else if (!(position.z > 0.0))
        reason = float3(0.0, 1.0, 1.0);
      diagnostic_output[ao_pixel] = float4(reason, 1.0);
    }
    lighting_output[ao_pixel] = PackIndirectDiffuse(0.0, false, 1.0, true);
    return;
  }

  // Project the offset position back to render pixels; the search starts there.
  const float2 ray_start = ((position.xy / (projection_parameters.xy * position.z) + camera_center_offset)
                                * float2(1.0, -1.0)
                            + 1.0)
                           * 0.5 * float2(buffer_width, buffer_height);
  const int slices = (int)max(CUSTOM_MGSV_DIFFUSE_DIRECTION_COUNT, 1.0);
  const int steps = (int)max(CUSTOM_MGSV_DIFFUSE_SAMPLES_PER_SIDE, 1.0);
  const float radius_px = AO_SEARCH_RADIUS * float(buffer_width);
  const float inverse_steps = rcp(float(steps));

  // 3. Build a basis around the view direction; slices rotate about it. The
  // basis is singular only when view_direction is +Z. Positive view depth
  // keeps view_direction.z negative.
  const float basis_scale = rcp(1.0 - view_direction.z);
  const float3 axis_x = float3(1.0 - view_direction.x * view_direction.x * basis_scale, -view_direction.x * view_direction.y * basis_scale, view_direction.x);
  const float3 axis_y = float3(-view_direction.x * view_direction.y * basis_scale, 1.0 - view_direction.y * view_direction.y * basis_scale, view_direction.y);
  const float2 normal_xy = float2(dot(normal, axis_x), dot(normal, axis_y));

  float visibility = 0.0;
  float3 indirect = 0.0;
  // The sum of each sample's luminance times its direction, over the cosine
  // of that direction: close to the first moment of the light over the
  // hemisphere divided by pi (the floor weighs samples near the horizon less).
  float3 moment = 0.0;
  float accepted_coverage = 0.0;
  // The blocked share's directions, each weighted by its share: the first
  // moment of the blocked part of the cosine-weighted hemisphere.
  float3 blocked_moment = 0.0;

  // With reconstruction on, the noise changes with each camera sample so the
  // temporal pass averages it. With reconstruction off, a fixed pattern
  // keeps the image still.
  const uint noise_frame = CUSTOM_RECONSTRUCTION_MODE != 0.0 ? (uint)CUSTOM_MGSV_DIFFUSE_NOISE_FRAME : 0u;
  const uint2 noise_pixel = ao_pixel & 127u;

  // 4. Rotate each slice using IS-FAST noise (EA's importance-sampled
  // filter-adapted spatiotemporal noise). Each slice searches both screen
  // directions, with distances growing as the cube of the step.
  [loop] for (int slice = 0; slice < slices; ++slice) {
    // The noise texel holds two uniform values: slice angle and step phase.
    // A second read at an R2-sequence offset supplies the sector offset and
    // the thickness scale, following EA's guidance. Noise is indexed by
    // lighting pixel, so a reduced lighting resolution does not skip noise
    // texels.
    const uint sample_index = (noise_frame * (uint)slices + (uint)slice) & 31u;
    float4 phases;
    phases.xy = fast_noise.Load(int4(noise_pixel, sample_index, 0));
    phases.zw = fast_noise.Load(int4((noise_pixel + uint2(96u, 72u)) & 127u, sample_index, 0));
    // Map the 256 stored ranks to bin centers, excluding exact zero/one.
    phases = (phases * 255.0 + 0.5) / 256.0;
    const float2 slice_direction = SampleCosineSliceDirection(normal_xy, (float(slice) + phases.x) / float(slices));
    const float3 slice_direction_3d = axis_x * slice_direction.x + axis_y * slice_direction.y;
    // Project the view-space slice direction to a screen direction with the
    // derivative of ViewPos's projection at this point (signed X, flipped
    // screen Y). Picking uniform screen angles instead would distort the slice
    // distribution chosen above.
    const float2 screen_direction = normalize(float2(
        float(buffer_width) / projection_parameters.x * (slice_direction_3d.x - position.x / position.z * slice_direction_3d.z),
        -float(buffer_height) / projection_parameters.y * (slice_direction_3d.y - position.y / position.z * slice_direction_3d.z)));
    const float3 slice_normal = cross(view_direction, slice_direction_3d);
    const float3 projected_normal = normal - slice_normal * dot(normal, slice_normal);
    const float projected_length_squared = dot(projected_normal, projected_normal);
    if (projected_length_squared < 1e-12) {
      visibility += 1.0;
      continue;
    }
    const float projected_inverse_length = rsqrt(projected_length_squared);
    const float3 projected_tangent = cross(slice_normal, projected_normal);
    const float cos_n = clamp(dot(projected_normal, view_direction) * projected_inverse_length, 0.0, 1.0);
    const float normal_sign = dot(view_direction, projected_tangent) < 0.0 ? -1.0 : 1.0;
    const float normal_angle = normal_sign * acos(cos_n);
    const float sin_n = sin(normal_angle);
    const float cdf_scale = 0.25 / (cos_n + normal_angle * sin_n);
    const float sector_offset = phases.z / float(AO_SECTORS);
    const float radial_phase = phases.y;
    // Auto thickness, after bjornornorn's GT-VBAO thickness heuristic
    // (https://www.shadertoy.com/view/3clGWB, under its MIT option; see the
    // README's credits). Behind a visible surface the depth buffer shows
    // nothing, so how far back an occluder goes is a guess: it is taken to be
    // as thick as it is long along the search. That length is how far its
    // front surface has run since it started, plus the part the search
    // skipped before the sample where it first met it. The occluder's edge
    // lies anywhere between that sample and the one before, so the skipped
    // part is taken as half that gap, in view space at the sample's depth. A
    // new occluder starts where the search crosses background, or steps
    // mostly toward or away from the camera (a depth jump, not the same
    // surface going on). A surface the camera sees at a shallow angle, such as
    // the ground ahead, steps toward the camera too. Its depth tells it from a
    // jump: the stored depth is linear across the screen on a plane, so a step
    // that keeps the slope of the step before stays on the same surface.
    // Taken for separate thin occluders, such a surface left most of the
    // angles between its samples open, and a wall above it got a fraction of
    // its shade and light. The first occluder starts at the receiver itself,
    // so a surface joined to it without a depth jump (a floor running into a
    // wall) blocks down to the horizon.
    //
    // A scale of 2^(-1..1), per pixel, slice and camera sample, multiplies
    // every thickness and, as in the reference, the sideways part of the step
    // in the new-occluder test, so the heuristic's guesses average out under
    // temporal reconstruction instead of leaving bands. With reconstruction
    // off the noise, and this scale, hold still.
    const float thickness_scale = exp2(2.0 * phases.w - 1.0);
    // ViewPos is linear in depth and in the pixel, so a gap of g pixels along
    // this slice at depth z spans g * z * gap_scale in view space, on either
    // side.
    const float gap_scale = length(ViewPos(ray_start + screen_direction, 1.0) - ViewPos(ray_start, 1.0));
    // A set bit means a nearer sampled surface already owns this angular band.
    // Share one mask across both search sides so GI cannot count it twice.
    uint occupied = 0u;
    // Sectors blocked by anything but foliage, by one foliage occluder, and by
    // more than one. A solid found later still blocks a leafy sector, so the
    // search stops only when solids cover every sector.
    uint solid = 0u;
    uint one_leaf = 0u;
    uint more_leaves = 0u;
    [loop] for (int side = 0; side < 2 && solid != 0xFFFFFFFFu; ++side) {
      const float side_sign = side == 0 ? -1.0 : 1.0;
      const float2 ray_direction = screen_direction * side_sign;
      const float side_phase = side == 0 ? radial_phase : 1.0 - radial_phase;
      float3 occluder_start = position;
      float3 previous_point = position;
      // The previous surface sample's stored depth and its change per pixel
      // from the one before. slope_samples counts the surface samples in a
      // row up to the previous one, the receiver included, capped at 2; the
      // change is a slope to compare against only at 2.
      float previous_depth = depth;
      float previous_slope = 0.0;
      uint slope_samples = 1u;
      float last_front_cosine = 2.0;
      float previous_distance_px = 0.0;
      // Half the gap before the current occluder's first sample.
      float skipped_run = 0.0;
      // Whether the search crossed background (sky) since the last surface:
      // the next surface then starts a new occluder, so objects with sky
      // between them are not joined into one.
      bool crossed_background = false;
      // Sectors the current occluder's foliage samples cover. Its samples
      // overlap, so they count as one leafy occluder.
      uint occluder_leaves = 0u;
      [loop] for (int step = 0; step < steps; ++step) {
        // Cube spacing, at least a pixel per step near the receiver. Growing by
        // a constant factor spent most steps within a few pixels, many on the
        // same pixel, and missed more occlusion at the same step count.
        const float step_position = (float(step) + side_phase) * inverse_steps;
        const float sample_distance = max(radius_px * step_position * step_position * step_position, float(step) + 1.0);
        const float gap_px = sample_distance - previous_distance_px;
        previous_distance_px = sample_distance;
        // One shared geometry sample supplies both visibility and bounce.
        const int2 sample_pixel = (int2)floor(ray_start + ray_direction * sample_distance + 0.5);
        if (any(sample_pixel < 0) || any(sample_pixel >= int2(buffer_width, buffer_height))) break;

        const float sample_depth = depth_buffer.Load(int3(sample_pixel, 0)).x;
        const float sample_z = LinearZ(sample_depth);
        uint covered = 0u;
        bool foliage = false;
        // The sectors whose light this sample sends: its own slab.
        uint lit_sectors = 0u;
        // Native reverse-Z zero is background, not a finite surface slab.
        if (!(sample_depth > 0.0 && sample_z > 0.0 && sample_z <= 1.0e6)) {
          crossed_background = true;
          slope_samples = 0u;
        } else {
          // At the center of the pixel whose depth was read, so a point of the
          // receiver's plane lies on that plane. Rebuilt at the search's own
          // position instead, it would be up to half a pixel off and sloped
          // surfaces would shade themselves.
          const float3 sample_point = ViewPos(float2(sample_pixel), sample_z);
          float3 step_offset = sample_point - previous_point;
          step_offset.xy *= thickness_scale;
          const float toward_camera = dot(step_offset, view_direction);
          const float change = sample_depth - previous_depth;
          const bool along_surface = slope_samples == 2u && abs(change - previous_slope * gap_px) <= AO_SURFACE_SLOPE * abs(change);
          previous_depth = sample_depth;
          previous_slope = change / gap_px;
          slope_samples = min(slope_samples + 1u, 2u);
          const bool starts = crossed_background || (!along_surface && toward_camera * toward_camera > 0.81 * dot(step_offset, step_offset));
          if (starts) {
            occluder_start = sample_point;
            skipped_run = 0.5 * gap_px * sample_z * gap_scale;
            more_leaves |= one_leaf & occluder_leaves;
            one_leaf |= occluder_leaves;
            occluder_leaves = 0u;
          }
          crossed_background = false;
          previous_point = sample_point;
          const uint2 masks = GetCoverageMask(sample_point, min(thickness_scale * (skipped_run + length(sample_point - occluder_start)), AO_MAX_OCCLUDER_THICKNESS), occluder_start,
                                              !starts, last_front_cosine, position, view_direction, side_sign,
                                              normal_angle, cos_n, sin_n, cdf_scale, sector_offset);
          covered = masks.x;
          lit_sectors = masks.y;
          [branch] if (covered != 0u) {
            foliage = (uint)round(saturate(native_material.Load(int3(sample_pixel, 0)).b) * 255.0) == AO_FOLIAGE_MATERIAL;
          }
        }
        // 5. Gather radiance only for newly covered diffuse sectors. Sectors
        // the occluder blocks but its sample does not light still block; they
        // send no light.
        uint fresh = covered & lit_sectors & ~occupied;
        if (fresh != 0u) {
          // A surface the receiver sees from behind still occludes but sends
          // no light: the receiver would see its hidden side, not the color
          // the camera sees. The surface's facing comes from the depth
          // around it, on the side of each axis that continues it. The
          // G-buffer normal follows normal maps, which turn parts of a flat
          // wall away from receivers on the same wall. Foliage is lit
          // through, so it is exempt.
          [branch] if (!foliage) {
            const float3 source_point = ViewPos(float2(sample_pixel), sample_z);
            const float2 z_x = float2(LinearZ(depth_buffer.Load(int3(sample_pixel.x - 1, sample_pixel.y, 0)).x),
                                      LinearZ(depth_buffer.Load(int3(sample_pixel.x + 1, sample_pixel.y, 0)).x));
            const float2 z_y = float2(LinearZ(depth_buffer.Load(int3(sample_pixel.x, sample_pixel.y - 1, 0)).x),
                                      LinearZ(depth_buffer.Load(int3(sample_pixel.x, sample_pixel.y + 1, 0)).x));
            const float3 along_x = abs(z_x.x - sample_z) < abs(z_x.y - sample_z)
                                       ? source_point - ViewPos(float2(sample_pixel.x - 1, sample_pixel.y), z_x.x)
                                       : ViewPos(float2(sample_pixel.x + 1, sample_pixel.y), z_x.y) - source_point;
            const float3 along_y = abs(z_y.x - sample_z) < abs(z_y.y - sample_z)
                                       ? source_point - ViewPos(float2(sample_pixel.x, sample_pixel.y - 1), z_y.x)
                                       : ViewPos(float2(sample_pixel.x, sample_pixel.y + 1), z_y.y) - source_point;
            // Toward the camera, which sees the surface's front.
            float3 source_facing = cross(along_x, along_y);
            source_facing *= dot(source_facing, source_point) > 0.0 ? -1.0 : 1.0;
            const float3 to_receiver = position - source_point;
            // Within AO_BACKFACE_MARGIN of the surface's plane still counts
            // as in front, so a flat surface lights itself where a
            // receiver's normal map tips its hemisphere below the surface.
            if (dot(source_facing, to_receiver) < -AO_BACKFACE_MARGIN * sqrt(dot(source_facing, source_facing) * dot(to_receiver, to_receiver))) fresh = 0u;
          }
          if (fresh != 0u) {
            // Black is a valid source. One that is not finite adds no light
            // but still blocks: marking the result invalid instead would
            // void the GI of every receiver whose search reaches that pixel.
            const float3 radiance = LoadTraceSource(sample_pixel, sample_depth, prepared_available).rgb;
            if (all(isfinite(radiance))) {
              const float fresh_coverage = float(countbits(fresh)) / float(AO_SECTORS);
              // Foliage sends its light from the share it does not pass. A
              // solid behind it still blocks the passed share, which then
              // stays dark: tracking it cost more than the light it adds.
              const float3 light = max(radiance, 0.0) * fresh_coverage * (foliage ? 1.0 - AO_FOLIAGE_PASS : 1.0);
              indirect += light;
              const float3 toward = normalize(ViewPos(float2(sample_pixel), sample_z) - position);
              moment += renodx::color::y::from::BT709(light) / max(dot(toward, normal), AO_DIRECTION_MIN_COSINE) * toward;
              accepted_coverage += fresh_coverage;
            }
          }
        }
        // Rejected or invalid source radiance must not make geometry transparent.
        occupied |= covered;
        if (foliage) {
          occluder_leaves |= covered;
        } else {
          solid |= covered;
        }
        if (solid == 0xFFFFFFFFu) break;
      }
      more_leaves |= one_leaf & occluder_leaves;
      one_leaf |= occluder_leaves;
    }

    // Importance sampling already weights the slices, so each counts equally.
    const float passed = AO_FOLIAGE_PASS * float(countbits(one_leaf & ~more_leaves & ~solid))
                         + AO_FOLIAGE_PASS * AO_FOLIAGE_PASS * float(countbits(more_leaves & ~solid));
    visibility += 1.0 - (float(countbits(occupied)) - passed) / float(AO_SECTORS);
    // The blocked share's first moment in this slice. The slice's measure is
    // |sin t| cos(t - a) / (cos a + a sin a) at angle t from the view
    // direction, with the normal at a, and foliage blocks part. The weight
    // changes only at sector boundaries, so the moment is the sum over those
    // of the change times the moment up to the boundary; constant terms cancel
    // because the weight is 0 before the first sector and after the last.
    const uint3 kind_masks = uint3(solid, one_leaf & ~more_leaves & ~solid, more_leaves & ~solid);
    const float3 kind_weights = float3(1.0, 1.0 - AO_FOLIAGE_PASS, 1.0 - AO_FOLIAGE_PASS * AO_FOLIAGE_PASS);
    const uint3 previous_masks = kind_masks << 1u;
    uint changes = (kind_masks.x ^ previous_masks.x) | (kind_masks.y ^ previous_masks.y) | (kind_masks.z ^ previous_masks.z);
    const float2 moment_at_view = SliceMomentAntiderivative(0.0, -normal_angle);
    float2 slice_moment = 0.0;
    float previous_weight = 0.0;
    [loop] while (changes != 0u || previous_weight != 0.0) {
      const uint boundary = changes != 0u ? firstbitlow(changes) : AO_SECTORS;
      changes &= changes - 1u;
      const float weight = boundary < AO_SECTORS ? dot(float3((kind_masks >> boundary) & 1u), kind_weights) : 0.0;
      const float share = boundary < AO_SECTORS ? saturate(float(boundary) / float(AO_SECTORS) - sector_offset) : 1.0;
      const float t = (InverseSliceCDF(share, normal_angle, cos_n, sin_n, cdf_scale) - 0.5) * AO_PI - normal_angle;
      // The moment up to t; sin(t) changes sign at the view direction.
      const float2 moment = SliceMomentAntiderivative(t, -normal_angle);
      slice_moment += (previous_weight - weight) * (t <= 0.0 ? -moment : moment - 2.0 * moment_at_view);
      previous_weight = weight;
    }
    blocked_moment += 4.0 * cdf_scale * (slice_moment.x * view_direction + slice_moment.y * slice_direction_3d);
  }

  // 6. Average the slices. Open sectors count as ambient visibility; blocked
  // sectors have contributed their source radiance once.
  const float occlusion = saturate(1.0 - visibility / float(slices));
  const float applied = saturate(occlusion * CUSTOM_MGSV_AMBIENT_OCCLUSION_STRENGTH);
  if (diagnostic == 6) {
    diagnostic_output[ao_pixel] = float4((1.0 - applied).xxx, 1.0);
  }
  // No hits or only black sources give a valid zero. GI validity is stored
  // separately from AO. Clamp only to the RGBA16F range.
  const float3 bounce = indirect / float(slices);
  const bool gi_valid = all(isfinite(bounce));
  lighting_output[ao_pixel] = PackIndirectDiffuse(clamp(bounce, 0.0, 65504.0), gi_valid, 1.0 - applied, true);
  // Scaled with the blocked share by Ambient Occlusion Strength.
  occlusion_direction_output[ao_pixel] = float4(occlusion > 0.0 ? blocked_moment / float(slices) * (applied / occlusion) : 0.0, 0.0);
  // A linear (L1) fit of the light over the gathered hemisphere, shifted to be
  // exact at this normal. For uniform light it is within about 2% of the
  // (1 + cos) / 2 falloff of a tilted plane.
  const float3 gradient = clamp(0.5 * moment / float(slices), -65504.0, 65504.0);
  const float fit_offset = renodx::color::y::from::BT709(clamp(bounce, 0.0, 65504.0)) - dot(gradient, normal);
  if (gi_valid && all(isfinite(float4(gradient, fit_offset)))) {
    direction_output[ao_pixel] = float4(gradient, fit_offset);
  }
  if (diagnostic >= 2 && diagnostic <= 5) {
    float3 value = occlusion.xxx;
    if (diagnostic == 3) value = (accepted_coverage / float(slices)).xxx;
    if (diagnostic == 4) value = gi_valid ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    if (diagnostic == 5) {
      // What the search gathers from this pixel when it is a source.
      value = LoadTraceSource(receiver_pixel, depth, prepared_available).rgb;
      value = all(isfinite(value)) ? clamp(value, 0.0, 65504.0) : float3(1.0, 0.0, 0.0);
    }
    diagnostic_output[ao_pixel] = float4(value, 1.0);
  }
}
