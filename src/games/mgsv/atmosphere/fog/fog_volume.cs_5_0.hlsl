// SPDX-License-Identifier: MIT

// Fills the fog volume with adaptive variance-clamped temporal froxel blending
// fused into front-to-back column integration using HG-Draine Mie phase,
// 2-octave Wrenninge multi-scattering, optical self-shadowing, and restored
// volumetric sunlight in fog, broken clouds, and sandstorms.

#include "../clouds/cloud_shadow.hlsli"
#include "./fog_volume.hlsli"

cbuffer PreviousFogDrawScene : register(b9) {
  FogScene previous_scene;
}

cbuffer SkyDrawMaterial : register(b11) {
  float4 sky_materials[8];
}

Texture2D<float> cloud_shadow_map : register(t1);
Texture2D<float2> history : register(t2);
Texture2D<float4> estimate : register(t3);
Texture2D<float4> rain_cover : register(t4);
Texture2D<float4> local_estimate : register(t5);
Texture2D<float4> local_history : register(t6);
Texture2D<float4> sky_values : register(t9);
Texture2D<float4> sky_level : register(t10);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> volume : register(u0);
RWTexture2D<float2> visibility_output : register(u1);
RWTexture2D<float4> local_light_output : register(u2);

groupshared float4 estimates[100];
groupshared float3 sky_thickness_self[100];

struct EstimateRange {
  float4 least;
  float4 greatest;
  float sky_least;
  float sky_greatest;
  float sky_mean;
  float sky_m2;
  float sun_mean;
  float sun_m2;
};

EstimateRange RangeAround(uint slice, uint2 cells, uint2 block, uint2 thread, uint thread_index) {
  GroupMemoryBarrierWithGroupSync();
  for (uint entry = thread_index; entry < 100u; entry += 64u) {
    const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells
                        + uint2(clamp(int2(block) + int2(entry % 10u, entry / 10u) - 1, 0, int2(cells) - 1));
    const float4 cell_estimate = estimate[texel];
    float4 value = float4(0.0, 0.0, 0.0, cell_estimate.x);
    if ((fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u) {
      value.rgb = local_estimate[texel].rgb;
    }
    estimates[entry] = value;
    sky_thickness_self[entry] = float3(cell_estimate.z, cell_estimate.y, cell_estimate.w);
  }
  GroupMemoryBarrierWithGroupSync();
  const uint center = (thread.y + 1u) * 10u + thread.x + 1u;
  EstimateRange range = {
      estimates[center],
      estimates[center],
      sky_thickness_self[center].x,
      sky_thickness_self[center].x,
      sky_thickness_self[center].x,
      sky_thickness_self[center].x * sky_thickness_self[center].x,
      estimates[center].a,
      estimates[center].a * estimates[center].a,
  };
  [unroll]
  for (uint around = 0u; around < 9u; ++around) {
    if (around == 4u) continue;
    const uint entry_index = (thread.y + around / 3u) * 10u + thread.x + around % 3u;
    const float4 value = estimates[entry_index];
    const float sky_value = sky_thickness_self[entry_index].x;
    range.least = min(range.least, value);
    range.greatest = max(range.greatest, value);
    range.sky_least = min(range.sky_least, sky_value);
    range.sky_greatest = max(range.sky_greatest, sky_value);
    range.sky_mean += sky_value;
    range.sky_m2 += sky_value * sky_value;
    range.sun_mean += value.a;
    range.sun_m2 += value.a * value.a;
  }
  range.sky_mean *= (1.0 / 9.0);
  range.sky_m2 *= (1.0 / 9.0);
  range.sun_mean *= (1.0 / 9.0);
  range.sun_m2 *= (1.0 / 9.0);
  return range;
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint thread_index : SV_GroupIndex) {
  const uint2 cells = uint2(fog_cells_x, fog_cells_y);
  const uint2 block = group.xy * 8u;
  const uint2 cell = block + thread.xy;
  const bool inside = all(cell < cells);
  const uint2 clamped_cell = min(cell, cells - 1u);

  const float2 clip = FogClip((float2(clamped_cell) + 0.5) / float2(cells));
  const float3 ray = FogViewPosition(clip, 1.0);
  const float3 world_view = normalize(mul(float4(ray, 0.0), fog_scene.m_view).xyz);
  const float sharpness = FogLobeSharpness(rain_cover, linear_clamp);

  const bool physical = (fog_flags & FOG_FLAG_PHYSICAL_MEDIUM) != 0u && sky_values.Load(SKY_VALUES_DISCS).w > 0.5;
  FogSource source;
  FogSource mist_source = (FogSource)0;
  float direct = 1.0;
  const float indoor_fallback = ((fog_flags & FOG_FLAG_INDOOR_EXPOSURE_FALLBACK) != 0u && fog_exposure > 0.0)
                                    ? saturate(fog_exposure / max(fog_scene.m_exposure.z, 1e-20))
                                    : 1.0;
  if (physical) {
    const bool has_sun = (fog_flags & FOG_FLAG_SHADOW_MAPS) != 0u;
    const float3 toward_beam = has_sun ? normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz) : fog_object.m_localParam[1].xyz;
    bool unused_cloud_gaps = false;
    const float3 beam_irradiance = has_sun
                                       ? AtmosphereVolumetricBeam(sun_light_params[1].xyz, fog_beam_share, fog_cloudiness, CloudShadowMean(cloud_shadow_map), toward_beam, fog_materials, fog_scene.m_exposure.z, unused_cloud_gaps)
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
    source = AtmospherePhysicalFogSource(
        fog_materials, sky_materials, sky_values,
        world_view, toward_beam, beam_irradiance, ground_radiance, sharpness, fog_scene.m_exposure.z, false);
    if (fog_mist_strength > 0.001) {
      mist_source = AtmosphereWaterMistSource(
          sky_materials, sky_values,
          world_view, toward_beam, beam_irradiance, ground_radiance, fog_scene.m_exposure.z, false);
    }
  } else {
    const float cosine = dot(fog_object.m_localParam[1].xyz, world_view);
    source = FogMediumSource(fog_materials, cosine, sharpness);
    direct = FogDirectShare(fog_materials, sun_light_params[1].xyz * (fog_exposure > 0.0 ? fog_exposure : sun_scene.m_exposure.z),
                            FogLightsMatch(fog_object.m_localParam[1].xyz, normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz)));
  }

  const bool local_lights = (fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u;
  const bool has_history = (fog_flags & FOG_FLAG_HISTORY) != 0u;
  const bool has_local_history = local_lights && (fog_flags & FOG_FLAG_LOCAL_HISTORY) != 0u;
  const float exposure_ratio = fog_scene.m_exposure.z / max(previous_scene.m_exposure.z, 1.0e-30);
  const float debug_scale = max(fog_scene.m_fogParam[1].y * max(fog_post_exposure_scale, 1e-6), 1e-6);
  float3 light = 0.0;
  float3 accumulated_local = 0.0;
  float3 self_emission = 0.0;
  float reached_scalar = 1.0;
  float3 reached_legacy = 1.0;
  float tau_total = 0.0;
  float optical_distance = 0.0;

  EstimateRange range_here = RangeAround(0u, cells, block, thread.xy, thread_index);
  EstimateRange range_before = range_here;
  for (uint slice = 0u; slice < uint(FOG_SLICES); ++slice) {
    const uint own_index = (thread.y + 1u) * 10u + thread.x + 1u;
    const float4 own = estimates[own_index];
    const float3 own_st = sky_thickness_self[own_index];
    EstimateRange range_after = range_here;
    if (slice + 1u < uint(FOG_SLICES)) {
      range_after = RangeAround(slice + 1u, cells, block, thread.xy, thread_index);
    }
    float lit = own.a;
    float sky_lit = own_st.x;
    float3 local_source = own.rgb;
    if (inside && has_history) {
      const float far_depth = FogSliceDepth(float(slice));
      const float near_depth = slice == 0u ? 0.0 : FogSliceDepth(float(slice) - 1.0);
      const float3 world = mul(float4(FogViewPosition(clip, slice == 0u ? 0.5 : sqrt(near_depth * far_depth)), 1.0), fog_scene.m_view).xyz;
      const float3 view = mul((float3x3)previous_scene.m_view, world - previous_scene.m_view[3].xyz);
      const float2 fraction = view.xy / (max(view.z, 1.0e-4) * previous_scene.m_projectionParam.xy * FOG_CLIP_SCALE) * 0.5 + 0.5;
      const float coordinate = max((FOG_SLICES - 1.0) * previous_scene.m_fogParam[1].x * log2(max(view.z, 1.0e-4)) + 0.5, 0.0);
      if (view.z > 0.0 && all(fraction >= 0.0) && all(fraction <= 1.0) && coordinate <= FOG_SLICES - 1.0) {
        const float lower = floor(coordinate);
        const float upper = min(lower + 1.0, FOG_SLICES - 1.0);
        const float2 in_tile = clamp(fraction, 0.5 / float2(cells), 1.0 - 0.5 / float2(cells));
        const float2 lower_uv = (float2(lower % FOG_TILES.x, floor(lower / FOG_TILES.x)) + in_tile) / FOG_TILES;
        const float2 upper_uv = (float2(upper % FOG_TILES.x, floor(upper / FOG_TILES.x)) + in_tile) / FOG_TILES;
        const float4 least = min(range_before.least, min(range_here.least, range_after.least));
        const float4 greatest = max(range_before.greatest, max(range_here.greatest, range_after.greatest));
        const float sun_mean = (range_before.sun_mean + range_here.sun_mean + range_after.sun_mean) * (1.0 / 3.0);
        const float sun_m2 = (range_before.sun_m2 + range_here.sun_m2 + range_after.sun_m2) * (1.0 / 3.0);
        const float sun_sigma = sqrt(max(sun_m2 - sun_mean * sun_mean, 0.0));
        const float sun_lo = max(least.a, sun_mean - 1.5 * sun_sigma);
        const float sun_hi = min(greatest.a, sun_mean + 1.5 * sun_sigma);
        const float sky_least = min(range_before.sky_least, min(range_here.sky_least, range_after.sky_least));
        const float sky_greatest = max(range_before.sky_greatest, max(range_here.sky_greatest, range_after.sky_greatest));
        const float sky_mean = (range_before.sky_mean + range_here.sky_mean + range_after.sky_mean) * (1.0 / 3.0);
        const float sky_m2 = (range_before.sky_m2 + range_here.sky_m2 + range_after.sky_m2) * (1.0 / 3.0);
        const float sky_sigma = sqrt(max(sky_m2 - sky_mean * sky_mean, 0.0));
        const float sky_lo = max(sky_least, sky_mean - 1.5 * sky_sigma);
        const float sky_hi = min(sky_greatest, sky_mean + 1.5 * sky_sigma);
        const float2 previous = lerp(history.SampleLevel(linear_clamp, lower_uv, 0.0), history.SampleLevel(linear_clamp, upper_uv, 0.0), coordinate - lower);
        const float prev_clamped = clamp(previous.x, sun_lo, sun_hi);
        const float adaptive_weight = lerp(0.08, 0.30, saturate(abs(lit - prev_clamped) * 4.0));
        lit = lerp(prev_clamped, lit, adaptive_weight);
        const float prev_sky_clamped = clamp(previous.y, sky_lo, sky_hi);
        const float sky_adaptive_weight = lerp(0.08, 0.30, saturate(abs(sky_lit - prev_sky_clamped) * 4.0));
        sky_lit = lerp(prev_sky_clamped, sky_lit, sky_adaptive_weight);
        if (has_local_history) {
          const float3 previous_source = lerp(local_history.SampleLevel(linear_clamp, lower_uv, 0.0).rgb, local_history.SampleLevel(linear_clamp, upper_uv, 0.0).rgb, coordinate - lower)
                                         * exposure_ratio;
          local_source = lerp(clamp(previous_source, least.rgb, greatest.rgb), local_source, 0.12);
        }
      }
    }
    if (inside) {
      const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells + cell;
      visibility_output[texel] = float2(lit, sky_lit);
      if (local_lights) {
        local_light_output[texel] = float4(local_source, 0.0);
      }
      float transmittance;
      if (physical) {
        tau_total += own_st.y;
        transmittance = exp(-tau_total);
        const float slab = reached_scalar - transmittance;
        const float sky_vis = (indoor_fallback < 1.0)
                                  ? min(sky_lit, lerp(indoor_fallback, 1.0, smoothstep(25.0, 100.0, FogSliceDepth(float(slice) + 0.5))))
                                  : sky_lit;
        float t_self = 1.0;
        float mist_frac = 0.0;
        UnpackSelfAndMist(own_st.z, t_self, mist_frac);
        const float ms_vis = lerp(lit, sqrt(max(lit, 0.0)), 0.35);
        const float3 haze_contrib = source.sunlit * (lit * t_self) + source.sunlit_ms * (ms_vis * sqrt(max(t_self, 0.0))) + source.skylit * sky_vis;
        const float3 mist_contrib = mist_source.sunlit * (lit * t_self) + mist_source.sunlit_ms * (ms_vis * (1.0 - t_self) * sqrt(max(t_self, 0.0))) + mist_source.skylit * sky_vis;
        light += lerp(haze_contrib, mist_contrib, mist_frac) * slab;
        self_emission += fog_materials[7].xyz * (1.0 - mist_frac) * slab;
        accumulated_local += local_source * fog_local_lights / max(source.scattering, 1.0e-12) * slab;
        reached_scalar = transmittance;
      } else {
        optical_distance += own_st.y;
        transmittance = exp(-optical_distance * fog_materials[0].x);
        const float3 passed = exp(-source.scattering * optical_distance);
        const float3 slab = reached_legacy - passed;
        light += (source.sunlit * lerp(1.0, lit, direct) + source.skylit) / max(source.scattering, 1.0e-6) * slab;
        accumulated_local += local_source * fog_local_lights / max(source.scattering, 1.0e-6) * slab;
        reached_legacy = passed;
      }
      const float3 total_emission = physical ? self_emission : (fog_materials[7].xyz * (1.0 - transmittance));
      float4 result = float4(min(max(light + accumulated_local + total_emission, 0.0) / max(fog_scene.m_fogParam[1].y, 1.0e-6), 65504.0), saturate(transmittance));
      if (fog_debug_view == 1u) {
        result = float4(min(lit * 0.3 / debug_scale, 65504.0) * float3(1.0, 1.0, 1.0), 0.25);
      } else if (fog_debug_view == 2u) {
        result = float4(accumulated_local / max(fog_scene.m_fogParam[1].y, 1.0e-6), 0.25);
      } else if (fog_debug_view == 3u) {
        result = float4(min(sky_lit * 0.3 / debug_scale, 65504.0) * float3(1.0, 1.0, 1.0), 0.25);
      }
      volume[texel] = result;
    }
    range_before = range_here;
    range_here = range_after;
  }
}
