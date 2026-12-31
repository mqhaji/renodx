// SPDX-License-Identifier: MIT

// The light the frame's local lights (spots and point lights) scatter toward
// the camera in each fog cell, per unit of scattering and exposed as the scene
// is. A cell covers its column between its slice and the one before. The
// result is one frame's estimate; the history pass blends it over time, as it
// does the sun's visibility, and the volume pass adds it along the column. A
// cell whose bin holds no light skips the rest.
//
// The game's fog has no such term, so a light is scattered as a medium of the
// fog's density scatters light. A light's falloff is steep, so it is not
// sampled at a point: its inverse-square part and the scattering's dependence
// on the angle are integrated along the slab's stretch of the view ray in
// closed form, which stays steady when a lamp sits inside a cell. The rest
// (the fade toward the light's reach, a spot's cone and shadow, and what the
// fog takes on the way) is taken at four points of the stretch, spread across
// the cell at places that change every frame. Over time a cell on a beam's
// edge takes the share of the beam that crosses it, and the edge moves
// smoothly across the cells as the camera turns. The same holds for the
// clipping box a light may have, outside which the game lights nothing.

#include "./fog_lights.hlsli"

// The visibility pass's estimate, for the slab's thickness.
Texture2D<float4> sun_estimate : register(t3);
Texture2D<float4> rain_cover : register(t4);
Texture2D<uint2> light_bins : register(t8);
Texture2D<float> spot_shadows : register(t10);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> estimate : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  const uint2 cells = uint2(fog_cells_x, fog_cells_y);
  if (id.x >= cells.x * uint(FOG_TILES.x) || id.y >= cells.y * uint(FOG_TILES.y)) return;
  const uint2 tile = id.xy / cells;
  const uint2 cell = id.xy - tile * cells;
  const uint slice = tile.y * uint(FOG_TILES.x) + tile.x;
  const uint2 bin_count = FogBins(cells);
  const uint row = ((slice / FOG_BIN_SLICES) * bin_count.y + cell.y / FOG_BIN_CELLS) * bin_count.x + cell.x / FOG_BIN_CELLS;
  if (light_bins[uint2(0u, row)].x == FOG_BIN_END) {
    estimate[id.xy] = 0.0;
    return;
  }
  const float far_depth = FogSliceDepth(float(slice));
  const float near_depth = slice == 0u ? 0.0 : FogSliceDepth(float(slice) - 1.0);

  // 1. The column's ray, and the cell's stretch of it.
  const float3 ray = FogViewPosition(FogClip((float2(cell) + 0.5) / float2(cells)), 1.0);
  const float ray_length = length(ray);
  const float3 direction = ray / ray_length;
  const float slab_start = near_depth * ray_length;
  const float slab_end = far_depth * ray_length;
  // The radius of the disk as large as the cell's section across the ray,
  // per unit of distance along the ray.
  const float2 cell_sides = 2.0 * FOG_CLIP_SCALE / float2(cells) * fog_scene.m_projectionParam.xy;
  const float cell_radius_scale = sqrt(abs(cell_sides.x * cell_sides.y) / (3.14159265359 * ray_length * ray_length * ray_length));

  // 2. How the fog scatters a lamp's light: by all three of the fog
  // material's terms, each sending on all the light it takes (its share over
  // the whole sphere is 1). The forward term's color is authored to tint the
  // sun's white number, so a lamp takes its largest channel; the term's
  // constant share goes evenly in every direction, as the third term's does,
  // and the rest by the lobe.
  const float sharpness = FogLobeSharpness(rain_cover, linear_clamp);
  const bool physical = (fog_flags & FOG_FLAG_PHYSICAL_MEDIUM) != 0u;
  const float3 omega = physical ? AtmosphereMediumDustAlbedo(fog_materials, AtmosphereMediumDensity(fog_materials)) : 1.0;
  // Physical mode uses RGB Mie and dust albedo omega, keeping clear-air isotropic
  // haze beta_U weighted by omega so night lamp cones remain visible when beta_M is tiny.
  const float3 lamp_forward = physical ? (omega * max(fog_materials[2].xyz, 0.0)) : max(fog_materials[2].x, max(fog_materials[2].y, fog_materials[2].z));
  const float3 lamp_even = physical ? (omega * (0.0795774683 * (max(fog_materials[2].xyz, 0.0) * fog_materials[0].y + max(fog_materials[3].w, 0.0))))
                                    : (0.0795774683 * (max(fog_materials[2].x, max(fog_materials[2].y, fog_materials[2].z)) * fog_materials[0].y + fog_materials[3].w));
  const float3 physical_rayleigh = physical ? AtmospherePhysicalRayleigh(fog_materials[3].xyz) : fog_materials[3].xyz;
  const float3 lamp_rayleigh = physical ? (omega * physical_rayleigh) : fog_materials[3].xyz;
  const float4 sun_est = sun_estimate[id.xy];
  float mist_frac = 0.0;
  if (physical) {
    float unused_self = 1.0;
    UnpackSelfAndMist(sun_est.w, unused_self, mist_frac);
  }
  const float3 total_scat = max(fog_materials[2].xyz, 0.0) + physical_rayleigh + max(fog_materials[3].w, 0.0);
  const float sigma_t_haze = max(max(fog_materials[0].x, max(total_scat.r, max(total_scat.g, total_scat.b))), 1.0e-12);
  // What the slab's fog takes from a lamp's light per unit of distance on its
  // way to the ray, as the volume's transmittance counts it.
  const float lamp_extinction = (physical ? sun_est.y : (fog_materials[0].x * sun_est.y)) / max(slab_end - slab_start, 1.0e-6);

  // 3. The bin's lights. The four points move every frame: the first of them
  // starts at a share of the span's first quarter, and across the cell they
  // follow a second sequence.
  const float3 offset = CellPoints(id.xy);
  float3 local_source = 0.0;
  [loop]
  for (uint slot = 0u; slot < FOG_BIN_LIGHTS; ++slot) {
    const uint2 binned = light_bins[uint2(slot, row)];
    const uint entry = binned.x;
    if (entry == FOG_BIN_END) break;
    const uint index = entry & FOG_BIN_LIGHT_MASK;
    const uint shadow_tile = (entry >> FOG_BIN_SHADOW_SHIFT) & FOG_BIN_SHADOW_MASK;
    const uint type = asuint(FogLightVector(index, FOG_LIGHT_KIND).x);
    const float3 position = FogLightVector(index, 3u).xyz;
    // Where along the ray the light is nearest, and how far off the ray.
    const float along = dot(position, direction);
    const float3 across = position - direction * along;
    const float offset_squared = dot(across, across);
    const float reach = f16tof32(entry >> 16u);
    if (offset_squared >= reach * reach) continue;
    // The part of the slab within the light's reach and, along the cell's
    // middle ray, inside its clipping box grown by the cell's half width, so
    // the stretch holds every place of the cell inside the box. The four
    // points below then leave out the places outside it.
    const float half_chord = sqrt(reach * reach - offset_squared);
    float from = max(slab_start, along - half_chord);
    float to = min(slab_end, along + half_chord);
    const FogLightBox box = FogLightClippingBox(index);
    if (box.clips) {
      const float3 start = FogBoxPlace(box, 0.0);
      const float3 slope = float3(dot(box.axes[0], direction), dot(box.axes[1], direction), dot(box.axes[2], direction));
      const float3 inverse = 1.0 / (abs(slope) > 1.0e-6 ? slope : 1.0e-6);
      const float3 grown = box.half_size + 0.5 * length(cell_sides) * slab_end / ray_length;
      const float3 first_side = (-grown - start) * inverse;
      const float3 second_side = (grown - start) * inverse;
      const float3 entries = min(first_side, second_side);
      const float3 exits = max(first_side, second_side);
      from = max(from, max(entries.x, max(entries.y, entries.z)));
      to = min(to, min(exits.x, min(exits.y, exits.z)));
    }
    if (from >= to) continue;

    // The falloff's inverse-square part, averaged over the slab: the integral
    // of 1 / (offset^2 + s^2) is atan(s / offset) / offset. The cell's light
    // stands for every ray through the cell, not only its middle one. Near a
    // lamp the falloff changes fast across the cell, and the middle ray's
    // value would swing as the camera turns and the lamp slides between rays.
    // So the offset is first replaced by the one whose falloff is the mean
    // over the cell's section where the lamp is nearest: for a disk of radius
    // R with its middle at offset h, the mean of 1 / distance is (2 - k^2
    // (0.5806 - 0.2735 k^2 + 0.4197 k^4)) / R inside it (k = h / R) and (1 +
    // q / 8 + 3 q^2 / 64 + 0.1013 q^3) / h outside (q = 1 / k^2), fitted to
    // the elliptic integral within 2.2%.
    const float cell_radius = cell_radius_scale * clamp(along, from, to);
    const float cell_ratio = sqrt(offset_squared) / max(cell_radius, 1.0e-6);
    const float cell_ratio_squared = cell_ratio * cell_ratio;
    const float cell_share = 1.0 / max(cell_ratio_squared, 1.0e-12);
    float offset_from_ray = cell_ratio <= 1.0
                                ? cell_radius / (2.0 - cell_ratio_squared * (0.5806 + cell_ratio_squared * (-0.2735 + 0.4197 * cell_ratio_squared)))
                                : sqrt(offset_squared) / (1.0 + cell_share * (0.125 + cell_share * (0.046875 + 0.1013 * cell_share)));
    // The game keeps a light from growing without bound near its source: a
    // least distance (limits.x, and for a point light an added [6].x) and for
    // a spot a greatest falloff (limits.w). Both become a least offset from
    // the ray, applied after the mean so no cell is brighter than the game's
    // limit allows.
    const float4 limits = FogLightVector(index, FOG_LIGHT_FALLOFF_LIMITS);
    const bool spot = (type & 1u) != 0u;
    offset_from_ray = max(offset_from_ray, max(limits.x, 0.05));
    if (spot && limits.w > 0.0) {
      offset_from_ray = max(offset_from_ray, rsqrt(limits.w));
    }
    if (!spot) {
      offset_from_ray = max(offset_from_ray + FogLightVector(index, 6u).x, 0.05);
    }
    // In terms of the angle between the view ray and the direction to the
    // light, the falloff's weight is the same at every angle: the integral of
    // 1 / (offset^2 + s^2) over the stretch is the angle it spans over the
    // offset. The angle at a point of the ray is that of the right triangle
    // with the offset opposite it and, beside it, the distance along the ray
    // from the point to where the light is nearest: legs holds that distance
    // at the stretch's two ends. Where the light lies before the stretch's
    // middle the angles are near 180 degrees and lose precision, so they are
    // taken from the ray's other direction instead and the lobe turned around.
    const bool behind = along < 0.5 * (from + to);
    const float2 legs = behind ? float2(to - along, from - along) : float2(along - from, along - to);
    const float2 hypotenuses = sqrt(offset_from_ray * offset_from_ray + legs * legs);
    const float2 sines = offset_from_ray / hypotenuses;
    const float2 cosines = legs / hypotenuses;
    const float span = atan2(offset_from_ray * (legs.x - legs.y), offset_from_ray * offset_from_ray + legs.x * legs.y);
    const float inverse_square = span / (offset_from_ray * (slab_end - slab_start));

    // The scattering's dependence on that angle, averaged over it in closed
    // form. Near the light it changes fastest, and samples spread along the
    // ray would miss most of the angles there. The lobe's integral over the
    // angle x is k sin x / (1 - k cos x) + 2 / sqrt(1 - k^2) atan(sqrt((1 + k)
    // / (1 - k)) tan(x / 2)), over 4 pi, with the two ends' arctangents taken
    // as one of their difference; the blue term's is 3 / (16 pi) (1.5 x +
    // sin(2 x) / 4). Over a tiny span the quotient loses its precision, and
    // the ends' mean cosine stands in.
    const float lobe_sharpness = clamp(behind ? -sharpness : sharpness, -0.9999, 0.9999);
    const float2 half_tangents = sqrt((1.0 + lobe_sharpness) / (1.0 - lobe_sharpness)) * sines / max(1.0 + cosines, 1.0e-6);
    const float mean_cosine = 0.5 * (cosines.x + cosines.y);
    const float light_lobe = span > 1.0e-3
                                 ? 0.0795774683 / span
                                       * (lobe_sharpness * (sines.y / (1.0 - lobe_sharpness * cosines.y) - sines.x / (1.0 - lobe_sharpness * cosines.x))
                                          + 2.0 * rsqrt(1.0 - lobe_sharpness * lobe_sharpness)
                                                * atan((half_tangents.y - half_tangents.x) / (1.0 + half_tangents.x * half_tangents.y)))
                                 : 0.0795774683 * (1.0 - lobe_sharpness * lobe_sharpness) / ((1.0 - lobe_sharpness * mean_cosine) * (1.0 - lobe_sharpness * mean_cosine));
    const float light_blue = span > 1.0e-3 ? 0.0596831031 * (1.5 + 0.5 * (sines.y * cosines.y - sines.x * cosines.x) / span)
                                           : 0.0596831031 * (1.0 + mean_cosine * mean_cosine);
    float3 lamp_phase = lamp_even + lamp_forward * (1.0 - fog_materials[0].y) * light_lobe + lamp_rayleigh * light_blue;
    if (physical && mist_frac > 0.001) {
      // Closed-form slab-integrated water-droplet forward lobe at fixed k = 0.78
      // (independent of weather and rain-shelter sharpness).
      const float mk = behind ? -0.78 : 0.78;
      const float2 mh = sqrt((1.0 + mk) / (1.0 - mk)) * sines / max(1.0 + cosines, 1.0e-6);
      const float mist_lobe = span > 1.0e-3
                                  ? 0.0795774683 / span
                                        * (mk * (sines.y / (1.0 - mk * cosines.y) - sines.x / (1.0 - mk * cosines.x))
                                           + 2.0 * rsqrt(1.0 - mk * mk)
                                                 * atan((mh.y - mh.x) / (1.0 + mh.x * mh.y)))
                                  : 0.0795774683 * (1.0 - mk * mk) / ((1.0 - mk * mean_cosine) * (1.0 - mk * mean_cosine));
      lamp_phase = lerp(lamp_phase, sigma_t_haze * (0.15 * 0.0795774683 + 0.85 * mist_lobe), mist_frac);
    }

    // The rest is taken at four angles, one in each quarter of the span, which
    // the falloff weighs alike. Their sines and cosines come from the first
    // end's by turning: to the first point, then a quarter at a time.
    const float3 axis = FogLightVector(index, 5u).xyz;
    const float3 cone = FogLightVector(index, 7u).xyz;
    float2 first;
    sincos(0.25 * offset.z * span, first.y, first.x);
    float2 quarter;
    sincos(0.25 * span, quarter.y, quarter.x);
    float2 turned = float2(cosines.x * first.x - sines.x * first.y, sines.x * first.x + cosines.x * first.y);
    float shares = 0.0;
    for (uint point_index = 0u; point_index < 4u; ++point_index) {
      const float place = along + (behind ? offset_from_ray : -offset_from_ray) * turned.x / turned.y;
      turned = float2(turned.x * quarter.x - turned.y * quarter.y, turned.y * quarter.x + turned.x * quarter.y);
      // Its place across the cell; the ray's view depth is its distance over
      // ray_length.
      const float2 within = frac(offset.xy + float(point_index) * float2(0.7548776662, 0.5698402910)) - 0.5;
      const float3 sample_point = direction * place + float3(within * cell_sides * (place / ray_length), 0.0);
      const float3 toward = position - sample_point;
      const float distance = max(length(toward), 1.0e-4);
      // The fade toward the light's reach: the game's 1 - k d^4, or 1 - k d^16.
      const float fade_base = distance / reach;
      const float fade_power = fade_base * fade_base * fade_base * fade_base;
      float share = saturate(1.0 - (type >= 3u ? fade_power * fade_power * fade_power * fade_power : fade_power));
      if (box.clips && any(abs(FogBoxPlace(box, sample_point)) > box.half_size)) {
        share = 0.0;
      }
      if (spot) {
        share *= pow(saturate((dot(axis, -toward / distance) - cone.x) * cone.y), cone.z);
      }
      if (shadow_tile != 0u && share > 0.0) {
        // The light's kept shadow map, as the light's draw reads the game's:
        // the point through the light's projection, then lit where no stored
        // depth is nearer the light. Larger stored depths are nearer the
        // light.
        const uint record = (shadow_tile - 1u) * FOG_SPOT_SHADOW_VECTORS;
        const float4 point_position = float4(sample_point, 1.0);
        const float4 projected = float4(dot(point_position, fog_spot_shadows.Load(record + 1u)), dot(point_position, fog_spot_shadows.Load(record + 2u)),
                                        dot(point_position, fog_spot_shadows.Load(record + 3u)), dot(point_position, fog_spot_shadows.Load(record + 4u)));
        const float2 map_fraction = projected.xy / projected.w;
        if (projected.w > 0.0 && all(map_fraction > 0.0) && all(map_fraction < 1.0)) {
          const float reference = projected.z / projected.w;
          share *= dot(step(spot_shadows.GatherRed(linear_clamp, (float2((shadow_tile - 1u) % FOG_SPOT_SHADOW_TILES, (shadow_tile - 1u) / FOG_SPOT_SHADOW_TILES) + map_fraction)
                                                                     / float(FOG_SPOT_SHADOW_TILES)),
                            reference + max(reference * 0.002, 2.0e-6)),
                       0.25);
        }
      }
      shares += share * exp(-lamp_extinction * distance);
    }
    // The light's constants give its light on a surface facing it as the
    // light shaders count it, which is the light arriving over pi.
    local_source += lamp_phase
                    * (FogLightVector(index, 4u).xyz * (shares * asfloat(binned.y)) * (3.14159265359 * FogLightVector(index, 8u).y * fog_scene.m_exposure.z * inverse_square * 0.25));
  }
  // Kept within half floats: a bright lamp next to the camera can pass them.
  estimate[id.xy] = float4(min(local_source, 65504.0), 0.0);
}
