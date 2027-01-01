// SPDX-License-Identifier: MIT

// How much of each fog cell the sun or moon reaches this frame: 1 where its
// light arrives, 0 in shadow. Also writes the cell's optical thickness (global
// haze plus ground/valley/sea/canopy mist modulated by 128^3 Perlin-Worley 3D
// noise), sky visibility, and 3-tap sun-direction self-shadowing transmittance.

#define TERRAIN_SHADOW_SWEEP
#include "../../lighting/shadows/terrain_shadows.hlsli"
#include "../clouds/cloud_shadow.hlsli"
#include "./fog_density.hlsli"

cbuffer SunDrawObject : register(b7) {
  FogObject sun_object;
}

cbuffer PreviousFogDrawScene : register(b9) {
  FogScene previous_scene;
}

Texture2D<float> shadow_map : register(t0);
Texture2D<float4> cloud_shadow : register(t1);
Texture2D<float> cloud_shadow_map : register(t2);
Texture2D<float> scene_depth : register(t3);
Texture2D<float4> prev_sky_openness : register(t4);
Texture2D<float4> world_shadow_mask : register(t5);
Texture2D<float2> terrain_shadow_near : register(t6);
Texture2D<float> terrain_heights : register(t7);
Texture2D<float2> terrain_shadow_far : register(t8);
StructuredBuffer<float4> terrain_shadow_record : register(t9);
Texture2DArray<float2> fast_noise : register(t10);
Texture3D<float2> noise : register(t11);
SamplerState linear_clamp : register(s0);
SamplerComparisonState less_linear_clamp : register(s1);
SamplerState linear_wrap : register(s2);
// x: sun visibility, y: cell optical depth (physical) or optical thickness (legacy), z: sky visibility, w: packed (self-shadow transmittance, mist optical-depth fraction).
RWTexture2D<float4> estimate : register(u0);

static const uint TAPS = 4u;
static const float LIGHT_WIDTH = 0.0093;

float FogSlabThickness(float3 ray, float near_depth, float far_depth, float3 toward_sun, out float3 mid_world, out float2 mid_ground, out float mid_sigma, out float mist_frac) {
  const float ray_length = length(ray);
  const float d_near = near_depth * ray_length;
  const float d_far = far_depth * ray_length;
  const float ds = max(d_far - d_near, 1.0e-4);
  const float climb = mul(float4(ray, 0.0), fog_scene.m_view).y / ray_length;
  const float terrain_base = ((fog_flags & FOG_FLAG_TERRAIN_MAP) != 0u) ? terrain_object.m_localParam[2].y : 0.0;
  float thickness = FogMediumThickness(fog_materials, d_near, d_far,
                                       fog_object.m_localParam[0].y - terrain_base,
                                       climb, fog_height_falloff);
  mid_world = mul(float4(ray * (0.5 * (near_depth + far_depth)), 1.0), fog_scene.m_view).xyz;
  const float uneven = GlobalFogUnevenWeight();
  const float3 mist_state = EvaluateMistState(toward_sun);
  const bool mist_active = (mist_state.z > 0.5);
  const bool need_noise = (uneven > 0.0) || (mist_active && fog_unevenness > 0.0);
  mid_ground = mist_active ? SampleTerrainGroundAndConcavity(terrain_heights, linear_clamp, mid_world) : float2(0.0, 0.0);
  const float2 noise_bw = need_noise ? SampleFogNoise3D(noise, linear_wrap, mid_world, ds) : float2(0.5, 0.5);
  if (uneven > 0.0) {
    thickness *= max(1.0 + uneven * (1.25 * (noise_bw.x - 0.5) + 0.70 * (noise_bw.y - 0.5)), 0.08);
  }
  const float y_near = fog_object.m_localParam[0].y + climb * d_near;
  const float y_far = fog_object.m_localParam[0].y + climb * d_far;
  const float sigma_mist = mist_active ? EvaluateMistExtinction(y_near - mid_ground.x, y_far - mid_ground.x, mid_ground.y, noise_bw, mist_state) : 0.0;
  if ((fog_flags & FOG_FLAG_PHYSICAL_MEDIUM) != 0u) {
    const float tau_haze = thickness * fog_materials[0].x;
    const float tau_mist = sigma_mist * ds;
    const float tau_step = tau_haze + tau_mist;
    mist_frac = (tau_step > 1.0e-7) ? saturate(tau_mist / tau_step) : 0.0;
    mid_sigma = tau_step / ds;
    return tau_step;
  }
  mist_frac = 0.0;
  thickness += (sigma_mist * ds) / max(fog_materials[0].x, 1.0e-6);
  mid_sigma = (thickness * fog_materials[0].x) / ds;
  return thickness;
}

float SunVisibility(float3 view_position) {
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

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  estimate.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;

  const float2 cells = float2(width, height) / FOG_TILES;
  const float2 tile = floor(float2(id.xy) / cells);
  const float2 cell = float2(id.xy) - tile * cells;
  const float slice = tile.y * FOG_TILES.x + tile.x;
  const float far_depth = FogSliceDepth(slice);
  const float near_depth = slice == 0.0 ? 0.0 : FogSliceDepth(slice - 1.0);
  const float3 toward_fog_light = fog_object.m_localParam[1].xyz;
  float3 mid_world = 0.0;
  float2 mid_ground = 0.0;
  float mid_sigma = 0.0;
  float mist_frac = 0.0;
  const float thickness = FogSlabThickness(FogViewPosition(FogClip((cell + 0.5) / cells), 1.0), near_depth, far_depth, toward_fog_light, mid_world, mid_ground, mid_sigma, mist_frac);

  if (fog_shadow_strength <= 0.0) {
    estimate[id.xy] = float4(1.0, thickness, 1.0, PackSelfAndMist(1.0, mist_frac));
    return;
  }

  const float3 toward_map_light = normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz);
  const float from_maps = fog_shadow_strength * FogLightsMatch(toward_fog_light, toward_map_light);
  const float from_terrain = (fog_flags & FOG_FLAG_TERRAIN) != 0u ? fog_shadow_strength : 0.0;
  const float cloud_mean = CloudShadowMean(cloud_shadow_map);
  const bool raw_cloud_gaps = (fog_cloudiness > 0.01 && cloud_mean > 0.001 && cloud_mean < 0.995);

  const float t_self = lerp(1.0, EvaluateSelfShadow(terrain_heights, noise, linear_clamp, linear_wrap, mid_world, toward_fog_light, mid_sigma, mid_ground), fog_shadow_strength);

  uint terrain_width, terrain_height;
  terrain_heights.GetDimensions(terrain_width, terrain_height);
  const float2 terrain_texels = float2(terrain_width, terrain_height);
  float4 terrain_light = 0.0;
  float4 far_level = 0.0;
  float4 near_level = 0.0;
  if (from_terrain > 0.0) {
    terrain_light = terrain_shadow_record[0];
    far_level = terrain_shadow_record[1];
    near_level = terrain_shadow_record[2];
  }

  // IS-FAST spatiotemporal blue-noise cell jitter (zero new textures/VRAM).
  const uint layer = (fog_frame + uint(slice)) & 31u;
  const float2 bn = fast_noise.Load(int4(int2(id.xy & 127u), int(layer), 0));
  const float3 offset = float3(bn, frac(bn.x * 1.6180339 + bn.y * 0.7548777));

  // Clamp visibility taps to the farthest opaque depth in the cell footprint
  // so deep froxel slices cannot sample sunny air behind a solid mountain ridge.
  // Keep each sample's own pixel-matched ray and depth so sky_openness never
  // mixes a corner's depth with the center ray across silhouettes.
  float max_cell_z = 1.0e9;
  float cell_z[5] = {1.0e9, 1.0e9, 1.0e9, 1.0e9, 1.0e9};
  float2 cell_clip[5] = {float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0)};
  uint depth_w = 0u, depth_h = 0u;
  scene_depth.GetDimensions(depth_w, depth_h);
  if (depth_w > 0u && depth_h > 0u) {
    static const float2 CELL_OFFSETS[5] = {
        float2(0.5, 0.5),
        float2(0.0, 0.0),
        float2(1.0, 0.0),
        float2(0.0, 1.0),
        float2(1.0, 1.0),
    };
    const float2 inv_depth_size = 1.0 / float2(depth_w, depth_h);
    float min_raw_z = 1.0;
    [unroll]
    for (uint s = 0u; s < 5u; ++s) {
      const float2 c = FogClip((cell + CELL_OFFSETS[s]) / cells) + fog_scene.m_cameraCenterOffset.xy;
      const float2 screen_uv = saturate(float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5));
      const int2 px = min(int2(screen_uv * float2(depth_w, depth_h)), int2(depth_w, depth_h) - 1);
      const float raw_z = scene_depth.Load(int3(px, 0));
      min_raw_z = min(min_raw_z, raw_z);
      const float2 px_uv = (float2(px) + 0.5) * inv_depth_size;
      cell_clip[s] = float2(px_uv.x * 2.0 - 1.0, 1.0 - px_uv.y * 2.0) - fog_scene.m_cameraCenterOffset.xy;
      if (raw_z > 0.0) {
        cell_z[s] = max(fog_scene.m_projectionParam.z / max(raw_z - fog_scene.m_projectionParam.w, 1.0e-7), 0.25);
      }
    }
    if (min_raw_z > 0.0) {
      max_cell_z = max(fog_scene.m_projectionParam.z / max(min_raw_z - fog_scene.m_projectionParam.w, 1.0e-7), 0.25);
    }
  }

  float cell_sky_openness = 1.0;
  if (cell_z[0] < 100.0 && (fog_flags & FOG_FLAG_SKY_OPENNESS) != 0u) {
    bool matched = false;
    const float3 center_surf_world = mul(float4(FogViewPosition(cell_clip[0], cell_z[0]), 1.0), fog_scene.m_view).xyz;
    cell_sky_openness = SamplePrevSkyOpenness(prev_sky_openness, previous_scene, center_surf_world, cell_z[0], matched);
    if (!matched) {
      const float surface_tol = max(0.15 * cell_z[0], 0.75);
      float corner_sum = 0.0;
      float corner_count = 0.0;
      [unroll]
      for (uint s = 1u; s < 5u; ++s) {
        if (cell_z[s] < 100.0 && abs(cell_z[s] - cell_z[0]) <= surface_tol) {
          bool corner_matched = false;
          const float3 corner_world = mul(float4(FogViewPosition(cell_clip[s], cell_z[s]), 1.0), fog_scene.m_view).xyz;
          const float corner_open = SamplePrevSkyOpenness(prev_sky_openness, previous_scene, corner_world, cell_z[s], corner_matched);
          if (corner_matched) {
            corner_sum += corner_open;
            corner_count += 1.0;
          }
        }
      }
      if (corner_count > 0.0) {
        cell_sky_openness = corner_sum / corner_count;
      }
    }
  }

  float lit = 0.0;
  float sky_lit = 0.0;
  for (uint tap = 0u; tap < TAPS; ++tap) {
    const float2 across = frac(offset.xy + float(tap) * float2(0.7548776662, 0.5698402910));
    const float tap_depth = min(lerp(near_depth, far_depth, (float(tap) + offset.z) / float(TAPS)), max_cell_z);
    const float3 view_position = FogViewPosition(FogClip((cell + across) / cells), tap_depth);
    const float3 world_position = mul(float4(view_position, 1.0), fog_scene.m_view).xyz;
    float reached = 1.0;
    if (from_maps > 0.0) {
      const float clouds = raw_cloud_gaps
                               ? smoothstep(0.42, 0.92, CloudShadowRaw(cloud_shadow_map, linear_wrap, view_position, sun_scene.m_view, sun_light_params[0].xyz))
                               : CloudShadow(cloud_shadow_map, linear_wrap, view_position, sun_scene.m_view, sun_light_params[0].xyz);
      reached = lerp(1.0, SunVisibility(view_position) * clouds, from_maps);
    }
    float v_sky_terrain = 1.0;
    if (from_terrain > 0.0) {
      if (terrain_light.w >= 0.5) {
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
        reached *= lerp(1.0, terrain_vis, from_terrain);
      }
      const float phi = 6.2831853 * frac(offset.z + (float(tap) + 0.5) * 0.25);
      const float2 dir_xz = float2(cos(phi), sin(phi));
      float max_sin = 0.0;
      static const float HORIZON_DISTANCES[3] = {40.0, 120.0, 320.0};
      [unroll] for (uint sample_index = 0u; sample_index < 3u; ++sample_index) {
        const float sample_distance = HORIZON_DISTANCES[sample_index];
        const float2 sample_fraction = (world_position.xz + dir_xz * sample_distance - terrain_object.m_localParam[2].xz) / terrain_object.m_localParam[1].xz;
        if (all(sample_fraction >= 0.0) && all(sample_fraction <= 1.0)) {
          const float sample_height = terrain_heights.SampleLevel(linear_clamp, sample_fraction + 0.5 / terrain_texels, 0.0) * terrain_object.m_localParam[1].y + terrain_object.m_localParam[2].y;
          const float rise = max(sample_height - world_position.y, 0.0);
          max_sin = max(max_sin, rise * rsqrt(rise * rise + sample_distance * sample_distance));
        }
      }
      v_sky_terrain = 1.0 - max_sin * max_sin;
    }
    lit += reached;
    const float open_vis = lerp(cell_sky_openness, 1.0, smoothstep(25.0, 100.0, tap_depth));
    sky_lit += lerp(1.0, v_sky_terrain * open_vis, fog_shadow_strength);
  }
  float lit_avg = lit / float(TAPS);
  const float3 toward_ss_light = (from_maps > 0.0) ? toward_map_light : toward_fog_light;
  const float3 toward_sun_view = normalize(mul((float3x3)fog_scene.m_view, toward_ss_light));
  if (lit_avg > 0.001 && depth_w > 0u && depth_h > 0u && toward_sun_view.z > 0.05) {
    const float2 ss_clip = FogClip((cell + offset.xy) / cells);
    const float2 ss_uv = float2((ss_clip.x + fog_scene.m_cameraCenterOffset.x) * 0.5 + 0.5,
                                0.5 - (ss_clip.y + fog_scene.m_cameraCenterOffset.y) * 0.5);
    float ss_z = lerp(near_depth, far_depth, offset.z);
    const int2 px0 = min(int2(saturate(ss_uv) * float2(depth_w, depth_h)), int2(depth_w, depth_h) - 1);
    const float raw_z0 = scene_depth.Load(int3(px0, 0));
    if (raw_z0 > 0.0) {
      const float z0_surf = max(fog_scene.m_projectionParam.z / max(raw_z0 - fog_scene.m_projectionParam.w, 1.0e-7), 0.25);
      ss_z = min(ss_z, z0_surf * 0.995);
    }
    const float ss_vis = ScreenSpaceSunVisibility(scene_depth, FogViewPosition(ss_clip, ss_z), toward_sun_view, frac(offset.z + 0.5), depth_w, depth_h);
    lit_avg *= lerp(1.0, ss_vis, fog_shadow_strength);
  }
  estimate[id.xy] = float4(lit_avg, thickness, sky_lit / float(TAPS), PackSelfAndMist(t_self, mist_frac));
}
