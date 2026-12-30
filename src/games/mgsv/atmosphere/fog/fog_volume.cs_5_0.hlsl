// SPDX-License-Identifier: MIT

// Fills the fog volume: for each screen column, the light scattered toward the
// camera (RGB, divided by the scene's fog scale) and the transmittance (alpha)
// from the camera to each of the 128 slices.
//
// The fog is the game's (VolFog_TppVolFog, VS 0x13EEB68B and PS 0x99BEE81F):
// daylight scattering along the view ray, with that draw's constants. The
// game's shader gives every cell the light of an unshadowed path. This pass
// adds the light slab by slab from the camera outward. Where the sun does not
// reach a cell, the slab loses the share of its sun light that comes straight
// from the sun (FogDirectShare), so fog in shadow is darker and shafts form:
// deep ones in clear weather, faint ones in fog and rain, where most of the
// light arrives scattered. With every cell lit, and the corrections
// described below switched off or out of reach, the two agree to half-float
// rounding, except that the game clamps the stored light to 1 and this pass
// does not: at a low sun the far haze toward it goes past 1 and the game's
// clamp flattened it. Every reader multiplies the stored light by the scale
// it was divided by, or reads only the transmittance.
//
// How much of each cell the sun reaches, and the local lights' light in it,
// are the history pass's blends over time (fog_history.cs_5_0.hlsl). Only
// these two are carried over time; the sun's color and direction are applied
// fresh, so they never trail. Each slab's optical thickness, with the
// corrections for height and unevenness, comes from the visibility pass.
//
// Local lights (spots and point lights) add their light to the same slabs
// (fog_local_lights.cs_5_0.hlsl). The game's fog has no such term.

#include "./fog_volume.hlsli"

cbuffer SkyDrawMaterial : register(b11) {
  float4 sky_materials[8];
}

Texture2D<float2> visibility : register(t2);
Texture2D<float4> estimate : register(t3);
Texture2D<float4> rain_cover : register(t4);
Texture2D<float4> cell_local_light : register(t6);
Texture2D<float4> sky_values : register(t9);
Texture2D<float4> sky_level : register(t10);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> volume : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  volume.GetDimensions(width, height);
  const uint2 cells = uint2(width, height) / uint2(FOG_TILES);
  if (id.x >= cells.x || id.y >= cells.y) return;

  // 1. The column's ray.
  const float2 clip = FogClip((float2(id.xy) + 0.5) / float2(cells));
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

  // 3. Front to back. With the source constant over a slab, the light it adds
  // is the source over the scattering coefficient times the drop in
  // transmittance across it.
  const bool local_lights = (fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u;
  float3 light = 0.0;
  float3 local_light = 0.0;
  float3 reached = 1.0;
  float reached_alpha = 1.0;
  float optical_distance = 0.0;
  // Four slices at a time, so their reads are issued together.
  [loop] for (uint first = 0u; first < uint(FOG_SLICES); first += 4u) {
    [unroll] for (uint slice = first; slice < first + 4u; ++slice) {
      const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells + id.xy;
      const float2 vis = visibility[texel];
      float3 local_source = 0.0;
      if (local_lights) {
        local_source = cell_local_light[texel].rgb;
      }
      optical_distance += estimate[texel].y;
      const float transmittance = exp(-optical_distance * fog_materials[0].x);
      if (physical) {
        // Interim near-field indoor-haze clamp: caps sky visibility by the
        // fog-to-scene exposure ratio inside rooms while leaving rain_cover
        // masking intact (min) and fading back to full physical sky past 25-100m.
        const float cell_adaptation = lerp(fog_adaptation, 1.0, smoothstep(25.0, 100.0, FogSliceDepth(float(slice) + 0.5)));
        const float sky_vis = min(vis.y, cell_adaptation);
        const float slab = reached_alpha - transmittance;
        light += (source.sunlit * vis.x + source.skylit * sky_vis) * slab;
        local_light += local_source * fog_local_lights / max(fog_materials[0].x, 1.0e-6) * slab;
        reached_alpha = transmittance;
      } else {
        const float3 passed = exp(-source.scattering * optical_distance);
        light += (source.sunlit * lerp(1.0, vis.x, direct) + source.skylit) / max(source.scattering, 1.0e-6) * (reached - passed);
        local_light += local_source * fog_local_lights / max(source.scattering, 1.0e-6) * (reached - passed);
        reached = passed;
      }
      float4 result = float4(min(max(light + local_light + fog_materials[7].xyz * (1.0 - transmittance), 0.0) / max(fog_scene.m_fogParam[1].y, 1.0e-6), 65504.0), saturate(transmittance));
      // The debug views, over a dimmed scene: sun visibility, local lights,
      // or sky visibility. Scaled into true exposed linear units so the
      // overlay stays visible when post-scene exposure is active.
      const float debug_scale = max(fog_scene.m_fogParam[1].y * max(fog_post_exposure_scale, 1e-6), 1e-6);
      if (fog_debug_view == 1u) {
        result = float4(min(vis.x * 0.3 / debug_scale, 65504.0) * float3(1.0, 1.0, 1.0), 0.25);
      } else if (fog_debug_view == 2u) {
        result = float4(local_light / max(fog_scene.m_fogParam[1].y, 1e-6), 0.25);
      } else if (fog_debug_view == 3u) {
        result = float4(min(vis.y * 0.3 / debug_scale, 65504.0) * float3(1.0, 1.0, 1.0), 0.25);
      }
      volume[texel] = result;
    }
  }
}
