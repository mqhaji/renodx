// SPDX-License-Identifier: MIT

// Fills the fog volume with temporal froxel blending fused into the front-to-
// back column integration: for each screen column, blends each slice's sun
// visibility, sky visibility, and local-light estimate with the previous
// frame's history (clamped to the 27-cell neighborhood), writes the updated
// history, and integrates scattered light (RGB, divided by the scene's fog
// scale) and transmittance (alpha) across all 128 slices.

#include "./fog_volume.hlsli"

// The fog draw's scene constants of the previous execution.
cbuffer PreviousFogDrawScene : register(b9) {
  FogScene previous_scene;
}

cbuffer SkyDrawMaterial : register(b11) {
  float4 sky_materials[8];
}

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

static const float NEW_WEIGHT = 0.05;

// One slice's estimates in the 8x8 block and the ring of cells around it: the
// local lights' light in RGB, the sun's visibility in alpha, and the sky's
// visibility (x) with slab optical thickness (y) separately.
groupshared float4 estimates[100];
groupshared float2 sky_and_thickness[100];

struct EstimateRange {
  float4 least;
  float4 greatest;
  float sky_least;
  float sky_greatest;
};

// Reads a slice's estimates around the block, then returns their range over
// the cell and its eight neighbors in that slice. Every thread of the group
// must call it at the same time.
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
    sky_and_thickness[entry] = float2(cell_estimate.z, cell_estimate.y);
  }
  GroupMemoryBarrierWithGroupSync();
  const uint center = thread.y * 10u + thread.x;
  EstimateRange range = {
      estimates[center],
      estimates[center],
      sky_and_thickness[center].x,
      sky_and_thickness[center].x,
  };
  [unroll]
  for (uint around = 1u; around < 9u; ++around) {
    const uint entry_index = (thread.y + around / 3u) * 10u + thread.x + around % 3u;
    const float4 value = estimates[entry_index];
    const float sky_value = sky_and_thickness[entry_index].x;
    range.least = min(range.least, value);
    range.greatest = max(range.greatest, value);
    range.sky_least = min(range.sky_least, sky_value);
    range.sky_greatest = max(range.sky_greatest, sky_value);
  }
  return range;
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint thread_index : SV_GroupIndex) {
  const uint2 cells = uint2(fog_cells_x, fog_cells_y);
  const uint2 block = group.xy * 8u;
  const uint2 cell = block + thread.xy;
  const bool inside = all(cell < cells);
  const uint2 clamped_cell = min(cell, cells - 1u);

  // 1. The column's ray. Do not return early for !inside threads because
  // RangeAround synchronizes the whole thread group with barriers.
  const float2 clip = FogClip((float2(clamped_cell) + 0.5) / float2(cells));
  const float3 ray = FogViewPosition(clip, 1.0);
  const float3 world_view = normalize(mul(float4(ray, 0.0), fog_scene.m_view).xyz);
  const float sharpness = FogLobeSharpness(rain_cover, linear_clamp);

  // 2. The light a unit of optical distance scatters toward the camera. When
  // the physical sky tables and material are bound, use the unified physical
  // medium; otherwise keep the game's medium for Sky on Vanilla parity.
  const bool physical = (fog_flags & FOG_FLAG_PHYSICAL_MEDIUM) != 0u && sky_values.Load(SKY_VALUES_DISCS).w > 0.5;
  FogSource source;
  float direct = 1.0;
  const float fog_adaptation = fog_exposure > 0.0 ? saturate(fog_exposure / max(fog_scene.m_exposure.z, 1e-20)) : 1.0;
  if (physical) {
    const bool has_sun = (fog_flags & FOG_FLAG_SHADOW_MAPS) != 0u;
    const float3 toward_beam = has_sun ? normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz) : fog_object.m_localParam[1].xyz;
    const float3 beam_irradiance = has_sun ? (3.14159265 * sun_light_params[1].xyz * fog_scene.m_exposure.z) : 0.0;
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
        world_view, toward_beam, beam_irradiance, ground_radiance, sharpness, fog_scene.m_exposure.z);
  } else {
    const float cosine = dot(fog_object.m_localParam[1].xyz, world_view);
    source = FogMediumSource(fog_materials, cosine, sharpness);
    direct = FogDirectShare(fog_materials, sun_light_params[1].xyz * (fog_exposure > 0.0 ? fog_exposure : sun_scene.m_exposure.z),
                            FogLightsMatch(fog_object.m_localParam[1].xyz, normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz)));
  }

  // 3. Front to back across all 128 slices, blending temporal history and
  // integrating scattered light in one pass.
  const bool local_lights = (fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u;
  const bool has_history = (fog_flags & FOG_FLAG_HISTORY) != 0u;
  const bool has_local_history = local_lights && (fog_flags & FOG_FLAG_LOCAL_HISTORY) != 0u;
  const float exposure_ratio = fog_scene.m_exposure.z / max(previous_scene.m_exposure.z, 1.0e-30);
  const float debug_scale = max(fog_scene.m_fogParam[1].y * max(fog_post_exposure_scale, 1e-6), 1e-6);
  float3 light = 0.0;
  float3 accumulated_local = 0.0;
  float3 reached = 1.0;
  float reached_alpha = 1.0;
  float optical_distance = 0.0;

  EstimateRange range_here = RangeAround(0u, cells, block, thread.xy, thread_index);
  EstimateRange range_before = range_here;
  for (uint slice = 0u; slice < uint(FOG_SLICES); ++slice) {
    // Capture this cell's own estimates before RangeAround overwrites groupshared memory.
    const uint own_index = (thread.y + 1u) * 10u + thread.x + 1u;
    const float4 own = estimates[own_index];
    const float2 own_st = sky_and_thickness[own_index];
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
      const float coordinate = max(FOG_SLICES * previous_scene.m_fogParam[1].x * log2(max(view.z, 1.0e-4)) + 0.5, 0.0);
      if (view.z > 0.0 && all(fraction >= 0.0) && all(fraction <= 1.0) && coordinate <= FOG_SLICES - 1.0) {
        const float lower = floor(coordinate);
        const float upper = min(lower + 1.0, FOG_SLICES - 1.0);
        const float2 in_tile = clamp(fraction, 0.5 / float2(cells), 1.0 - 0.5 / float2(cells));
        const float2 lower_uv = (float2(lower % FOG_TILES.x, floor(lower / FOG_TILES.x)) + in_tile) / FOG_TILES;
        const float2 upper_uv = (float2(upper % FOG_TILES.x, floor(upper / FOG_TILES.x)) + in_tile) / FOG_TILES;
        const float4 least = min(range_before.least, min(range_here.least, range_after.least));
        const float4 greatest = max(range_before.greatest, max(range_here.greatest, range_after.greatest));
        const float sky_least = min(range_before.sky_least, min(range_here.sky_least, range_after.sky_least));
        const float sky_greatest = max(range_before.sky_greatest, max(range_here.sky_greatest, range_after.sky_greatest));
        const float2 previous = lerp(history.SampleLevel(linear_clamp, lower_uv, 0.0), history.SampleLevel(linear_clamp, upper_uv, 0.0), coordinate - lower);
        lit = lerp(clamp(previous.x, least.a, greatest.a), lit, NEW_WEIGHT);
        sky_lit = lerp(clamp(previous.y, sky_least, sky_greatest), sky_lit, NEW_WEIGHT);
        if (has_local_history) {
          const float3 previous_source = lerp(local_history.SampleLevel(linear_clamp, lower_uv, 0.0).rgb, local_history.SampleLevel(linear_clamp, upper_uv, 0.0).rgb, coordinate - lower)
                                         * exposure_ratio;
          local_source = lerp(clamp(previous_source, least.rgb, greatest.rgb), local_source, NEW_WEIGHT);
        }
      }
    }
    if (inside) {
      const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells + cell;
      visibility_output[texel] = float2(lit, sky_lit);
      if (local_lights) {
        local_light_output[texel] = float4(local_source, 0.0);
      }
      optical_distance += own_st.y;
      const float transmittance = exp(-optical_distance * fog_materials[0].x);
      if (physical) {
        // Interim near-field indoor-haze clamp: caps sky visibility by the
        // fog-to-scene exposure ratio inside rooms while leaving rain_cover
        // masking intact (min) and fading back to full physical sky past 25-100m.
        const float cell_adaptation = lerp(fog_adaptation, 1.0, smoothstep(25.0, 100.0, FogSliceDepth(float(slice) + 0.5)));
        const float sky_vis = min(sky_lit, cell_adaptation);
        const float slab = reached_alpha - transmittance;
        light += (source.sunlit * lit + source.skylit * sky_vis) * slab;
        accumulated_local += local_source * fog_local_lights / max(fog_materials[0].x, 1.0e-6) * slab;
        reached_alpha = transmittance;
      } else {
        const float3 passed = exp(-source.scattering * optical_distance);
        light += (source.sunlit * lerp(1.0, lit, direct) + source.skylit) / max(source.scattering, 1.0e-6) * (reached - passed);
        accumulated_local += local_source * fog_local_lights / max(source.scattering, 1.0e-6) * (reached - passed);
        reached = passed;
      }
      float4 result = float4(min(max(light + accumulated_local + fog_materials[7].xyz * (1.0 - transmittance), 0.0) / max(fog_scene.m_fogParam[1].y, 1.0e-6), 65504.0), saturate(transmittance));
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
