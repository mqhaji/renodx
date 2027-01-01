// SPDX-License-Identifier: MIT

// Half-resolution D3D11 near-field volumetric raymarch (0..z_max, up to 140 m).
// Runs directly on D3D11 so it reads the native 8192x8192 cascade shadow map,
// terrain shadow sweeps, 2048x2048 spot shadow atlas, 128^3 3D noise, and
// native reverse-Z depth with zero D3D11->D3D12 copies. Outputs compact shared
// half-res RGBA16F in-scattering/transmittance and RGBA32F depth (linear Z and reprojection NDC Z) for
// Block 1's D3D12 SM 6.8 temporal + bilateral filter (fog_near_temporal.cs_6_8).

#define TERRAIN_SHADOW_SWEEP
#include "../../lighting/shadows/terrain_shadows.hlsli"
#include "../clouds/cloud_shadow.hlsli"
#include "./fog_density.hlsli"
#include "./fog_lights.hlsli"

cbuffer SunDrawObject : register(b7) {
  FogObject sun_object;
}

cbuffer PreviousFogDrawScene : register(b9) {
  FogScene previous_scene;
}

cbuffer SkyDrawMaterial : register(b11) {
  float4 sky_materials[8];
}

Texture2D<float> shadow_map : register(t0);
Texture2D<float4> cloud_shadow : register(t1);
Texture2D<float> cloud_shadow_map : register(t2);
Texture2D<float4> prev_sky_openness : register(t3);
Texture2D<float4> rain_cover : register(t4);
Texture2D<float4> world_shadow_mask : register(t5);
Texture2D<float2> terrain_shadow_near : register(t6);
// t7 is fog_lights (fog_lights.hlsli)
Texture2D<float2> terrain_shadow_far : register(t8);
// t9 is fog_spot_shadows (fog_lights.hlsli)
Texture2DArray<float2> fast_noise : register(t10);
Texture3D<float2> noise_3d : register(t11);
Texture2D<float> terrain_heights : register(t12);
StructuredBuffer<float4> terrain_shadow_record : register(t13);
Texture2D<float> scene_depth : register(t14);
Texture2D<float4> sky_values : register(t15);
Texture2D<float4> sky_level : register(t16);
Texture2D<uint2> light_bins : register(t17);
Texture2D<float> spot_shadows : register(t18);

SamplerState linear_clamp : register(s0);
SamplerComparisonState less_linear_clamp : register(s1);
SamplerState linear_wrap : register(s2);

RWTexture2D<float4> near_raw_out : register(u0);
RWTexture2D<float4> near_depth_out : register(u1);

static const uint MARCH_STEPS = 28u;
static const float T_NEAR = 0.25;
static const float LIGHT_WIDTH = 0.0093;

float SunVisibilityNear(float3 view_position) {
  const float3 projected = mul(float4(view_position, 1.0), sun_scene.m_shadowProjection).xyz;
  uint width, height;
  shadow_map.GetDimensions(width, height);
  for (uint cascade = 0u; cascade < 4u; ++cascade) {
    const float4 transform = cascade == 0u ? float4(0.0, 0.0, 0.0, 1.0) : sun_scene.m_shadowProjection2[max(cascade, 1u) - 1u];
    const float3 clip = projected * transform.w + transform.xyz;
    const float depth = (1.0 + clip.z) * sun_scene.m_shadowProjection2._m30;
    if (1.0 - max(abs(clip.x), abs(clip.y)) <= 4.0 / float(width) || depth <= 0.0) continue;
    const float2 uv = float2(cascade & 1u, cascade >> 1u) * 0.5 + 0.25 + clip.xy * float2(0.25, -0.25) + 0.5 / float2(width, height);
    float lit = 1.0 - shadow_map.SampleCmpLevelZero(less_linear_clamp, uv, depth);
    lit *= lit;
    const float3 from_center = view_position - float3(0.0, 0.0, sun_light_params[8].x);
    const float fade = from_center.z >= 0.0 ? saturate(sun_light_params[6].x * max(length(from_center) - sun_light_params[8].y, 0.0)) : 0.0;
    float beyond = 1.0;
    if ((fog_flags & FOG_FLAG_WORLD_SHADOW_MASK) != 0u) {
      beyond = world_shadow_mask.SampleLevel(linear_wrap, sun_light_params[3].zw * mul(float4(view_position, 1.0), sun_scene.m_view).xz + 0.5, 0.0).x;
    }
    lit = saturate(lit + fade * fade * (beyond - lit));
    if ((fog_flags & FOG_FLAG_CLOUD_SHADOW) != 0u) {
      const float cloud = cloud_shadow.SampleLevel(
          linear_wrap, float2(dot(sun_object.m_localParam[0], float4(view_position, 1.0)), dot(sun_object.m_localParam[1], float4(view_position, 1.0))), 0.0).x;
      lit *= saturate(smoothstep(0.0, 1.0, cloud / max(sun_object.m_localParam[3].z, 1.0e-6)) * sun_object.m_localParam[3].w);
    }
    return lit;
  }
  return 1.0;
}

float TerrainSunVisibilityNear(float3 world_position, float4 terrain_light, float4 far_level, float4 near_level) {
  if (terrain_light.w < 0.5) return 1.0;
  const float2 near_texel = TerrainShadowTexel(near_level, terrain_light.xy, world_position.xz);
  const float near_edge = min(min(near_texel.x, near_texel.y), min(near_level.w - 1.0 - near_texel.x, near_level.w - 1.0 - near_texel.y));
  const float near_weight = (near_level.w > 0.0 ? saturate(near_edge / TERRAIN_SHADOW_BLEND_TEXELS) : 0.0);
  float terrain_vis = 1.0;
  if (near_weight < 1.0) {
    const float2 far_texel = TerrainShadowTexel(far_level, terrain_light.xy, world_position.xz);
    if (all(far_texel >= 0.0) && all(far_texel <= far_level.w - 1.0)) {
      const float2 top = SampleTerrainShadow(terrain_shadow_far, linear_clamp, far_texel, far_level.w);
      if (top.x > 0.5 * TERRAIN_SHADOW_NONE) {
        const float texel_climb = far_level.z * terrain_light.z;
        const float half_width = max(0.5 * top.y * LIGHT_WIDTH * (1.0 + terrain_light.z * terrain_light.z), max(texel_climb, 0.5));
        terrain_vis = smoothstep(-half_width, half_width, world_position.y - top.x);
      }
    }
  }
  if (near_weight > 0.0) {
    const float2 top = SampleTerrainShadow(terrain_shadow_near, linear_clamp, near_texel, near_level.w);
    if (top.x > 0.5 * TERRAIN_SHADOW_NONE) {
      const float texel_climb = near_level.z * terrain_light.z;
      const float half_width = max(0.5 * top.y * LIGHT_WIDTH * (1.0 + terrain_light.z * terrain_light.z), max(texel_climb, 0.5));
      terrain_vis = lerp(terrain_vis, smoothstep(-half_width, half_width, world_position.y - top.x), near_weight);
    } else {
      terrain_vis = lerp(terrain_vis, 1.0, near_weight);
    }
  }
  return terrain_vis;
}

float3 EvaluateLocalLightsOverStep(
    float3 view_dir,
    float ray_len_scale,
    float d0,
    float d1,
    float z0,
    float z1,
    float2 clip,
    float2 pixel_sides,
    float pixel_radius_scale,
    float sigma_t,
    float3 source_scattering,
    float lamp_sharpness,
    float jitter_y,
    float mist_frac) {
  const uint2 cells = uint2(fog_cells_x, fog_cells_y);
  const float2 tile_fraction = saturate((clip / FOG_CLIP_SCALE) * 0.5 + 0.5);
  const uint2 cell = min(uint2(tile_fraction * float2(cells)), cells - 1u);
  const uint slice0 = uint(clamp(ceil((FOG_SLICES - 1.0) * fog_scene.m_fogParam[1].x * log2(max(z0, 1.0e-4))), 0.0, FOG_SLICES - 1.0));
  const uint slice1 = uint(clamp(ceil((FOG_SLICES - 1.0) * fog_scene.m_fogParam[1].x * log2(max(z1, 1.0e-4))), 0.0, FOG_SLICES - 1.0));
  const uint bin0 = slice0 / FOG_BIN_SLICES;
  const uint bin1 = slice1 / FOG_BIN_SLICES;
  const uint2 bin_count = FogBins(cells);
  const uint2 screen_bin = cell / FOG_BIN_CELLS;
  const uint screen_offset = screen_bin.y * bin_count.x + screen_bin.x;

  const float3 omega = AtmosphereMediumDustAlbedo(fog_materials, AtmosphereMediumDensity(fog_materials));
  // Matches fog_local_lights.cs_5_0.hlsl physical mode (RGB Mie, dust albedo omega, isotropic beta_U).
  const float3 lamp_forward = omega * max(fog_materials[2].xyz, 0.0);
  const float3 lamp_even = omega * (0.0795774683 * (max(fog_materials[2].xyz, 0.0) * fog_materials[0].y + max(fog_materials[3].w, 0.0)));
  const float3 lamp_rayleigh = omega * AtmospherePhysicalRayleigh(fog_materials[3].xyz);
  const float3 inv_scat = 1.0 / max(source_scattering, 1.0e-12);
  const float slab_len = max(d1 - d0, 1.0e-4);
  float3 sum = 0.0;
  [loop]
  for (uint b = bin0; b <= bin1; ++b) {
    const uint row = b * (bin_count.y * bin_count.x) + screen_offset;
    if (light_bins[uint2(0u, row)].x == FOG_BIN_END) continue;
    const float bin_near_z = (b == 0u) ? 0.0 : FogSliceDepth(float(b * FOG_BIN_SLICES) - 1.0);
    const float bin_far_z = FogSliceDepth(float((b + 1u) * FOG_BIN_SLICES) - 1.0);
    const float seg_d0 = max(d0, bin_near_z * ray_len_scale);
    const float seg_d1 = min(d1, bin_far_z * ray_len_scale);
    if (seg_d0 >= seg_d1) continue;

    [loop]
    for (uint slot = 0u; slot < FOG_BIN_LIGHTS; ++slot) {
      const uint2 binned = light_bins[uint2(slot, row)];
      const uint entry = binned.x;
      if (entry == FOG_BIN_END) break;
      const uint index = entry & FOG_BIN_LIGHT_MASK;
      const uint shadow_tile = (entry >> FOG_BIN_SHADOW_SHIFT) & FOG_BIN_SHADOW_MASK;
      const uint type = asuint(FogLightVector(index, FOG_LIGHT_KIND).x);
      const float3 position = FogLightVector(index, 3u).xyz;
      const float along = dot(position, view_dir);
      const float3 across = position - view_dir * along;
      const float offset_squared = dot(across, across);
      const float reach = f16tof32(entry >> 16u);
      if (offset_squared >= reach * reach) continue;

      const float half_chord = sqrt(reach * reach - offset_squared);
      float from = max(seg_d0, along - half_chord);
      float to = min(seg_d1, along + half_chord);
      const FogLightBox box = FogLightClippingBox(index);
      if (box.clips) {
        const float3 start = FogBoxPlace(box, 0.0);
        const float3 slope = float3(dot(box.axes[0], view_dir), dot(box.axes[1], view_dir), dot(box.axes[2], view_dir));
        const float3 inverse = 1.0 / (abs(slope) > 1.0e-6 ? slope : 1.0e-6);
        const float3 grown = box.half_size + 0.5 * length(pixel_sides) * seg_d1 / ray_len_scale;
        const float3 first_side = (-grown - start) * inverse;
        const float3 second_side = (grown - start) * inverse;
        const float3 entries = min(first_side, second_side);
        const float3 exits = max(first_side, second_side);
        from = max(from, max(entries.x, max(entries.y, entries.z)));
        to = min(to, min(exits.x, min(exits.y, exits.z)));
      }
      if (from >= to) continue;

      const float pixel_radius = pixel_radius_scale * clamp(along, from, to);
      const float cell_ratio = sqrt(offset_squared) / max(pixel_radius, 1.0e-6);
      const float cell_ratio_squared = cell_ratio * cell_ratio;
      const float cell_share = 1.0 / max(cell_ratio_squared, 1.0e-12);
      float offset_from_ray = cell_ratio <= 1.0
                                  ? pixel_radius / (2.0 - cell_ratio_squared * (0.5806 + cell_ratio_squared * (-0.2735 + 0.4197 * cell_ratio_squared)))
                                  : sqrt(offset_squared) / (1.0 + cell_share * (0.125 + cell_share * (0.046875 + 0.1013 * cell_share)));
      const float4 limits = FogLightVector(index, FOG_LIGHT_FALLOFF_LIMITS);
      const bool spot = (type & 1u) != 0u;
      offset_from_ray = max(offset_from_ray, max(limits.x, 0.05));
      if (spot && limits.w > 0.0) {
        offset_from_ray = max(offset_from_ray, rsqrt(limits.w));
      }
      if (!spot) {
        offset_from_ray = max(offset_from_ray + FogLightVector(index, 6u).x, 0.05);
      }

      const bool behind = along < 0.5 * (from + to);
      const float2 legs = behind ? float2(to - along, from - along) : float2(along - from, along - to);
      const float2 hypotenuses = sqrt(offset_from_ray * offset_from_ray + legs * legs);
      const float2 sines = offset_from_ray / hypotenuses;
      const float2 cosines = legs / hypotenuses;
      const float span = atan2(offset_from_ray * (legs.x - legs.y), offset_from_ray * offset_from_ray + legs.x * legs.y);
      const float inverse_square = span / (offset_from_ray * slab_len);

      const float lobe_sharpness = clamp(behind ? -lamp_sharpness : lamp_sharpness, -0.9999, 0.9999);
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
      float3 lamp_phase = (lamp_even + lamp_forward * (1.0 - fog_materials[0].y) * light_lobe + lamp_rayleigh * light_blue) * inv_scat;
      if (mist_frac > 0.001) {
        // Matches fog_local_lights.cs_5_0.hlsl fixed water-droplet lobe (k = 0.78).
        const float mk = behind ? -0.78 : 0.78;
        const float2 mh = sqrt((1.0 + mk) / (1.0 - mk)) * sines / max(1.0 + cosines, 1.0e-6);
        const float mist_lobe = span > 1.0e-3
                                    ? 0.0795774683 / span
                                          * (mk * (sines.y / (1.0 - mk * cosines.y) - sines.x / (1.0 - mk * cosines.x))
                                             + 2.0 * rsqrt(1.0 - mk * mk)
                                                   * atan((mh.y - mh.x) / (1.0 + mh.x * mh.y)))
                                    : 0.0795774683 * (1.0 - mk * mk) / ((1.0 - mk * mean_cosine) * (1.0 - mk * mean_cosine));
        lamp_phase = lerp(lamp_phase, 0.15 * 0.0795774683 + 0.85 * mist_lobe, mist_frac);
      }

      const float3 axis = FogLightVector(index, 5u).xyz;
      const float3 cone = FogLightVector(index, 7u).xyz;
      float2 first;
      sincos(0.25 * jitter_y * span, first.y, first.x);
      float2 quarter;
      sincos(0.25 * span, quarter.y, quarter.x);
      float2 turned = float2(cosines.x * first.x - sines.x * first.y, sines.x * first.x + cosines.x * first.y);
      float shares = 0.0;
      [unroll]
      for (uint point_index = 0u; point_index < 4u; ++point_index) {
        const float place = clamp(along + (behind ? offset_from_ray : -offset_from_ray) * turned.x / max(turned.y, 1.0e-6), from, to);
        turned = float2(turned.x * quarter.x - turned.y * quarter.y, turned.y * quarter.x + turned.x * quarter.y);
        const float3 sample_point = view_dir * place;
        const float3 toward = position - sample_point;
        const float distance = max(length(toward), 1.0e-4);
        const float fade_base = distance / max(reach, 1.0e-4);
        const float fade_power = fade_base * fade_base * fade_base * fade_base;
        float share = saturate(1.0 - (type >= 3u ? fade_power * fade_power * fade_power * fade_power : fade_power));
        if (box.clips && any(abs(FogBoxPlace(box, sample_point)) > box.half_size)) {
          share = 0.0;
        }
        if (spot) {
          share *= pow(saturate((dot(axis, -toward / distance) - cone.x) * cone.y), cone.z);
        }
        if (shadow_tile != 0u && share > 0.0) {
          const uint record = (shadow_tile - 1u) * FOG_SPOT_SHADOW_VECTORS;
          const float4 point_position = float4(sample_point, 1.0);
          const float4 projected = float4(
              dot(point_position, fog_spot_shadows.Load(record + 1u)),
              dot(point_position, fog_spot_shadows.Load(record + 2u)),
              dot(point_position, fog_spot_shadows.Load(record + 3u)),
              dot(point_position, fog_spot_shadows.Load(record + 4u)));
          const float2 map_fraction = projected.xy / projected.w;
          if (projected.w > 0.0 && all(map_fraction > 0.0) && all(map_fraction < 1.0)) {
            const float reference = projected.z / projected.w;
            const float2 tile_uv = (float2((shadow_tile - 1u) % FOG_SPOT_SHADOW_TILES, (shadow_tile - 1u) / FOG_SPOT_SHADOW_TILES) + map_fraction)
                                   / float(FOG_SPOT_SHADOW_TILES);
            share *= dot(step(spot_shadows.GatherRed(linear_clamp, tile_uv), reference + max(reference * 0.002, 2.0e-6)), 0.25);
          }
        }
        shares += share * exp(-sigma_t * distance);
      }
      sum += lamp_phase
             * (FogLightVector(index, 4u).xyz * (shares * asfloat(binned.y)) * (3.14159265359 * FogLightVector(index, 8u).y * fog_scene.m_exposure.z * inverse_square * 0.25));
    }
  }
  return sum;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint out_w, out_h;
  near_raw_out.GetDimensions(out_w, out_h);
  if (id.x >= out_w || id.y >= out_h) return;

  uint full_w, full_h;
  scene_depth.GetDimensions(full_w, full_h);
  const float2 uv = (float2(id.xy) + 0.5) / float2(out_w, out_h);
  const int2 full_base = min(int2(id.xy * 2u), int2(full_w, full_h) - 1);
  // Static spatial 2x2 depth checkerboard to avoid frame-to-frame depth flipping on thin silhouettes.
  const int2 sample_px = min(full_base + int2((id.x + id.y) & 1u, id.y & 1u), int2(full_w, full_h) - 1);
  const float raw_z = scene_depth.Load(int3(sample_px, 0));

  const bool is_sky = (raw_z <= 0.0);
  const float2 clip = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - fog_scene.m_cameraCenterOffset.xy;
  const float z_max = FogNearFieldMaxDepth(fog_scene.m_fogParam[1].x);
  // Reverse-Z projection decode matching ReconstructViewPos2.
  const float pixel_z = is_sky ? z_max : max(fog_scene.m_projectionParam.z / max(raw_z - fog_scene.m_projectionParam.w, 1.0e-7), T_NEAR);
  const float t_end_z = min(pixel_z, z_max);
  const float3 view_ray_unit_z = float3(clip * fog_scene.m_projectionParam.xy, 1.0);
  const float ray_len_scale = length(view_ray_unit_z);
  const float3 view_dir = view_ray_unit_z / ray_len_scale;
  const float3 world_dir = normalize(mul(float4(view_dir, 0.0), fog_scene.m_view).xyz);
  const float sharpness = FogLobeSharpness(rain_cover, linear_clamp);

  const bool physical = (fog_flags & FOG_FLAG_PHYSICAL_MEDIUM) != 0u && sky_values.Load(SKY_VALUES_DISCS).w > 0.5;
  if (!physical || fog_shadow_strength < 0.0 || t_end_z <= T_NEAR) {
    near_raw_out[id.xy] = float4(0.0, 0.0, 0.0, 1.0);
    near_depth_out[id.xy] = float4(t_end_z, max(raw_z, 0.0), t_end_z, 0.0);
    return;
  }

  const bool has_sun = (fog_flags & FOG_FLAG_SHADOW_MAPS) != 0u;
  const float3 toward_fog_light = fog_object.m_localParam[1].xyz;
  const float3 toward_beam = has_sun ? normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz) : toward_fog_light;
  const float cloud_mean = CloudShadowMean(cloud_shadow_map);
  bool use_raw_cloud_gaps = false;
  const float3 beam_irradiance = has_sun
                                     ? AtmosphereVolumetricBeam(sun_light_params[1].xyz, fog_beam_share, fog_cloudiness, cloud_mean, toward_beam, fog_materials, fog_scene.m_exposure.z, use_raw_cloud_gaps)
                                     : 0.0;
  float3 ground_radiance = 0.0;
  if ((fog_flags & FOG_FLAG_SKY_LEVEL) != 0u && sky_level.Load(int3(13, 0, 0)).a > 0.5) {
    const float4 sea = sky_level.Load(int3(14, 0, 0));
    ground_radiance = (fog_object.m_localParam[0].y < sea.a ? sea.rgb : sky_level.Load(int3(13, 0, 0)).rgb) * fog_scene.m_exposure.z;
  } else {
    const float3 tint = SkyTint(sky_values, sky_materials);
    const float3 sky_mean = min((sky_values.Load(SKY_VALUES_MEAN).rgb + SKY_FLOOR_COLOR * sky_materials[7].x) * fog_scene.m_exposure.z, 65504.0) * tint;
    ground_radiance = SKY_GROUND_ALBEDO * (sky_mean + beam_irradiance * saturate(toward_beam.y) / 3.14159265);
  }
  const FogSource source = AtmospherePhysicalFogSource(
      fog_materials, sky_materials, sky_values,
      world_dir, toward_beam, beam_irradiance, ground_radiance, sharpness, fog_scene.m_exposure.z, true);

  const float from_maps = fog_shadow_strength * FogLightsMatch(toward_fog_light, toward_beam);
  const float from_terrain = (fog_flags & FOG_FLAG_TERRAIN) != 0u ? fog_shadow_strength : 0.0;
  const bool do_local_lights = (fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u && fog_local_lights > 0.001;
  const float indoor_fallback = ((fog_flags & FOG_FLAG_INDOOR_EXPOSURE_FALLBACK) != 0u && fog_exposure > 0.0)
                                    ? saturate(fog_exposure / max(fog_scene.m_exposure.z, 1e-20))
                                    : 1.0;
  float surf_openness = indoor_fallback;
  if (!is_sky && pixel_z < 100.0 && (fog_flags & FOG_FLAG_SKY_OPENNESS) != 0u) {
    const float2 sample_uv = (float2(sample_px) + 0.5) / float2(full_w, full_h);
    const float2 sample_clip = float2(sample_uv.x * 2.0 - 1.0, 1.0 - sample_uv.y * 2.0) - fog_scene.m_cameraCenterOffset.xy;
    const float3 surf_world = mul(float4(FogViewPosition(sample_clip, pixel_z), 1.0), fog_scene.m_view).xyz;
    bool matched = false;
    surf_openness = SamplePrevSkyOpenness(prev_sky_openness, previous_scene, surf_world, pixel_z, matched);
  }
  float4 terrain_light = 0.0, far_level = 0.0, near_level = 0.0;
  if (from_terrain > 0.0) {
    terrain_light = terrain_shadow_record[0];
    far_level = terrain_shadow_record[1];
    near_level = terrain_shadow_record[2];
  }

  // IS-FAST blue-noise step jitter and pixel footprint for analytic local-light integration.
  const float2 pixel_sides = (2.0 / float2(out_w, out_h)) * fog_scene.m_projectionParam.xy;
  const float pixel_radius_scale = sqrt(abs(pixel_sides.x * pixel_sides.y) / (3.14159265359 * ray_len_scale * ray_len_scale * ray_len_scale));
  const float2 jitter_2d = fast_noise.Load(int4(int2(id.xy & 127u), int(fog_frame & 31u), 0)).xy;
  const float jitter = jitter_2d.x;
  const float ratio = z_max / T_NEAR;
  const float terrain_base = ((fog_flags & FOG_FLAG_TERRAIN_MAP) != 0u) ? terrain_object.m_localParam[2].y : 0.0;
  const float uneven = GlobalFogUnevenWeight();
  const float3 mist_state = EvaluateMistState(toward_fog_light);
  const bool mist_active = (mist_state.z > 0.5);
  FogSource mist_source = (FogSource)0;
  if (mist_active) {
    mist_source = AtmosphereWaterMistSource(
        sky_materials, sky_values,
        world_dir, toward_beam, beam_irradiance, ground_radiance, fog_scene.m_exposure.z, true);
  }
  const bool need_noise = (uneven > 0.0) || (mist_active && fog_unevenness > 0.0);
  const float ss_z_near = max(0.25 * t_end_z, 1.0);
  const float ss_z_far = max(0.85 * t_end_z, ss_z_near + 0.5);
  float ss_near = 1.0;
  float ss_far = 1.0;
  if (fog_shadow_strength > 0.0 && full_w > 0u && full_h > 0u) {
    const float3 toward_ss_light = (from_maps > 0.0) ? toward_beam : toward_fog_light;
    const float3 toward_sun_view = normalize(mul((float3x3)fog_scene.m_view, toward_ss_light));
    if (toward_sun_view.z > 0.05) {
      if (t_end_z > 8.0) {
        ss_near = lerp(1.0, ScreenSpaceSunVisibility(scene_depth, view_ray_unit_z * ss_z_near, toward_sun_view, frac(jitter + 0.5), full_w, full_h), fog_shadow_strength);
        ss_far = lerp(1.0, ScreenSpaceSunVisibility(scene_depth, view_ray_unit_z * ss_z_far, toward_sun_view, jitter_2d.y, full_w, full_h), fog_shadow_strength);
      } else {
        const float ss_mid = lerp(1.0, ScreenSpaceSunVisibility(scene_depth, view_ray_unit_z * max(0.6 * t_end_z, 0.75), toward_sun_view, frac(jitter + 0.5), full_w, full_h), fog_shadow_strength);
        ss_near = ss_mid;
        ss_far = ss_mid;
      }
    }
  }
  float3 accum_light = 0.0;
  float accum_trans = 1.0;
  float accum_z = 0.0;
  float accum_z_weight = 0.0;

  for (uint step = 0u; step < MARCH_STEPS; ++step) {
    const float f0 = float(step) / float(MARCH_STEPS);
    const float f1 = float(step + 1u) / float(MARCH_STEPS);
    const float z0 = T_NEAR * pow(ratio, f0);
    if (z0 >= t_end_z) break;
    const float z1 = min(T_NEAR * pow(ratio, f1), t_end_z);
    const float z_mid = lerp(z0, z1, jitter);
    const float d0 = z0 * ray_len_scale;
    const float d1 = z1 * ray_len_scale;
    const float ds = max(d1 - d0, 1.0e-4);

    const float3 view_pos = view_ray_unit_z * z_mid;
    const float3 world_pos = mul(float4(view_pos, 1.0), fog_scene.m_view).xyz;

    // Uses FogMediumThickness and EvaluateMistExtinction matching Tier A's density model.
    const float2 ground_concavity = mist_active ? SampleTerrainGroundAndConcavity(terrain_heights, linear_clamp, world_pos) : float2(0.0, 0.0);
    const float2 noise_bw = need_noise ? SampleFogNoise3D(noise_3d, linear_wrap, world_pos, ds) : float2(0.5, 0.5);
    const float mod = uneven > 0.0 ? max(1.0 + uneven * (1.25 * (noise_bw.x - 0.5) + 0.70 * (noise_bw.y - 0.5)), 0.08) : 1.0;
    const float tau_haze = FogMediumThickness(fog_materials, d0, d1, fog_object.m_localParam[0].y - terrain_base, world_dir.y, fog_height_falloff) * fog_materials[0].x * mod;
    const float y_near = fog_object.m_localParam[0].y + world_dir.y * d0;
    const float y_far = fog_object.m_localParam[0].y + world_dir.y * d1;
    const float sigma_mist = mist_active ? EvaluateMistExtinction(y_near - ground_concavity.x, y_far - ground_concavity.x, ground_concavity.y, noise_bw, mist_state) : 0.0;
    const float tau_mist = sigma_mist * ds;
    const float tau_step = tau_haze + tau_mist;
    if (tau_step <= 1.0e-7) continue;
    const float mist_frac = saturate(tau_mist / tau_step);
    const float sigma_t = tau_step / ds;

    float sun_vis = 1.0;
    if (from_maps > 0.0) {
      const float clouds = use_raw_cloud_gaps
                               ? smoothstep(0.42, 0.92, CloudShadowRaw(cloud_shadow_map, linear_wrap, view_pos, sun_scene.m_view, sun_light_params[0].xyz))
                               : CloudShadow(cloud_shadow_map, linear_wrap, view_pos, sun_scene.m_view, sun_light_params[0].xyz);
      sun_vis = lerp(1.0, SunVisibilityNear(view_pos) * clouds, from_maps);
    }
    if (from_terrain > 0.0) {
      sun_vis *= lerp(1.0, TerrainSunVisibilityNear(world_pos, terrain_light, far_level, near_level), from_terrain);
    }
    sun_vis *= lerp(ss_near, ss_far, saturate((z_mid - ss_z_near) / max(ss_z_far - ss_z_near, 0.5)));
    const float t_self = (fog_shadow_strength > 0.0) ? lerp(1.0, EvaluateSelfShadow(terrain_heights, noise_3d, linear_clamp, linear_wrap, world_pos, toward_fog_light, sigma_t, ground_concavity), fog_shadow_strength) : 1.0;
    const float sky_vis = lerp(1.0, lerp(surf_openness, 1.0, smoothstep(25.0, 100.0, z_mid)), fog_shadow_strength);

    const float ms_vis = lerp(sun_vis, sqrt(max(sun_vis, 0.0)), 0.35);
    const float3 haze_contrib = source.sunlit * (sun_vis * t_self)
                                + source.sunlit_ms * (ms_vis * sqrt(max(t_self, 0.0)))
                                + source.skylit * sky_vis;
    const float3 mist_contrib = mist_source.sunlit * (sun_vis * t_self)
                                + mist_source.sunlit_ms * (ms_vis * (1.0 - t_self) * sqrt(max(t_self, 0.0)))
                                + mist_source.skylit * sky_vis;
    float3 step_source = lerp(haze_contrib, mist_contrib, mist_frac);
    if (do_local_lights) {
      step_source += EvaluateLocalLightsOverStep(
                         view_dir, ray_len_scale, d0, d1, z0, z1, clip,
                         pixel_sides, pixel_radius_scale, sigma_t, source.scattering, sharpness, jitter_2d.y, mist_frac)
                     * fog_local_lights;
    }

    const float step_trans = exp(-tau_step);
    const float slab = accum_trans * (1.0 - step_trans);
    const float3 step_contrib = (step_source + fog_materials[7].xyz * (1.0 - mist_frac)) * slab;
    accum_light += step_contrib;
    const float step_w = dot(step_contrib, float3(0.2126, 0.7152, 0.0722));
    accum_z += z_mid * step_w;
    accum_z_weight += step_w;
    accum_trans *= step_trans;
    if (accum_trans < 0.005) break;
  }

  const float reproj_z = (accum_z_weight > 1.0e-7) ? clamp(accum_z / accum_z_weight, T_NEAR, t_end_z) : t_end_z;
  const float reproj_ndc = saturate(fog_scene.m_projectionParam.z / max(reproj_z, T_NEAR) + fog_scene.m_projectionParam.w);
  near_raw_out[id.xy] = float4(min(max(accum_light, 0.0), 65504.0), saturate(accum_trans));
  near_depth_out[id.xy] = float4(t_end_z, reproj_ndc, reproj_z, 0.0);
}
