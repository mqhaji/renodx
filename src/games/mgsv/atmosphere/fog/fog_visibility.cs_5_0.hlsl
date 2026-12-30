// SPDX-License-Identifier: MIT

// How much of each fog cell the sun or moon reaches this frame: 1 where its
// light arrives, 0 in shadow. A cell covers its column between its slice and
// the one before.
//
// Each cell takes a few points spread through it, at places that change every
// frame, and asks two things of each: the light's cascade shadow maps, as the
// game shadows a surface there, and the terrain shadow image, which covers
// the whole map. The result is one frame's estimate; the history pass blends
// it over time.
//
// Beside it goes the cell's optical thickness on the game's curve, which the
// local lights pass and the volume pass read. The game's fog is as thick on a
// mountain top as in the valley below it. Here its density falls off with
// height, as haze does: the game's density holds at the map's lowest ground
// (sea level on a map without terrain) and thins by a fixed share per unit of
// height above it. And where the game's fog is dense (its range under a few
// thousand units) the density is varied by a drifting noise, around the
// game's value as the mean; clear-weather haze stays even.

#define TERRAIN_SHADOW_SWEEP
#include "../../lighting/shadows/terrain_shadows.hlsli"
#include "../clouds/cloud_shadow.hlsli"
#include "./fog_volume.hlsli"

// The shadowed sun or moon draw's object constants: the cloud shadow's
// projection ([0] and [1]), threshold and strength ([3].z and [3].w).
cbuffer SunDrawObject : register(b7) {
  FogObject sun_object;
}

Texture2D<float> shadow_map : register(t0);
Texture2D<float4> cloud_shadow : register(t1);
// The clouds' shadow (cloud_shadow.hlsli), when Sky is Enhanced.
Texture2D<float> cloud_shadow_map : register(t2);
Texture2D<float4> rain_cover : register(t4);
Texture2D<float4> world_shadow_mask : register(t5);
Texture2D<float2> terrain_shadow_near : register(t6);
Texture2D<float> terrain_heights : register(t7);
Texture2D<float2> terrain_shadow_far : register(t8);
StructuredBuffer<float4> terrain_shadow_record : register(t9);
Texture3D<float> noise : register(t11);
SamplerState linear_clamp : register(s0);
SamplerComparisonState less_linear_clamp : register(s1);
SamplerState linear_wrap : register(s2);
// x: sun visibility, y: cell slab thickness, z: sky visibility.
RWTexture2D<float4> estimate : register(u0);

static const uint TAPS = 4u;
// A terrain shadow fades in over at least this many world units of height
// below its top: the height image's points are far apart and the ground
// between them is a guess. At and above the top a point is fully lit, so
// fog over open ground stays the game's.
static const float TERRAIN_EDGE = 8.0;
// The sun's and the moon's width in the sky, in radians. The fade widens by
// this much of the distance to the ground that casts the shadow.
static const float LIGHT_WIDTH = 0.0093;

// Uneven fog. The fog's range (where the game's fog turns opaque) at which
// the unevenness starts and at which it is full: clear and rainy days have
// ranges over 6,000 units, fog under 800, a sandstorm under 100.
static const float UNEVEN_FROM_RANGE = 5000.0;
static const float UNEVEN_FULL_RANGE = 1000.0;
// The noise is read at two sizes: banks (one texel of the noise per this
// many units) and wisps. Each drifts along the wind at its own pace, the
// wisps faster, so the pattern changes as it moves.
static const float2 UNEVEN_TEXEL = float2(6.0, 1.5);
static const float3 UNEVEN_WIND = float3(0.94, 0.05, 0.34);
static const float2 UNEVEN_SPEED = float2(1.5, 2.5);

// The thickness of a column's slab between two view depths
// (FogMediumThickness), ray being the column's view ray at a view depth of 1.
// The height's reference is the map's lowest ground.
float FogSlabThickness(float3 ray, float near_depth, float far_depth) {
  const float ray_length = length(ray);
  float thickness = FogMediumThickness(fog_materials, near_depth * ray_length, far_depth * ray_length,
                                       fog_object.m_localParam[0].y - ((fog_flags & FOG_FLAG_TERRAIN_MAP) != 0u ? terrain_object.m_localParam[2].y : 0.0),
                                       mul(float4(ray, 0.0), fog_scene.m_view).y / ray_length, fog_height_falloff);
  // How uneven the fog is: none in clear weather, full in thick fog.
  const float uneven = fog_unevenness * saturate(log2(UNEVEN_FROM_RANGE / exp2(1.0 / fog_scene.m_fogParam[1].x)) / log2(UNEVEN_FROM_RANGE / UNEVEN_FULL_RANGE));
  if (uneven > 0.0) {
    // The noise at the slab's middle, blurred to the slab's length so a long
    // slab takes its mean. The noise's mean is a half, so at full unevenness
    // the density runs from almost none to twice the game's with the game's
    // value as its mean. The floor keeps a slab from emptying; it rarely acts.
    const float3 drift = UNEVEN_WIND * fog_time;
    const float3 middle = mul(float4(ray * (0.5 * (near_depth + far_depth)), 1.0), fog_scene.m_view).xyz;
    const float2 blur = log2(max((far_depth - near_depth) * ray_length / UNEVEN_TEXEL, 1.0));
    const float banks = noise.SampleLevel(linear_wrap, (middle - drift * UNEVEN_SPEED.x) / (UNEVEN_TEXEL.x * 64.0), blur.x);
    const float wisps = noise.SampleLevel(linear_wrap, (middle - drift * UNEVEN_SPEED.y) / (UNEVEN_TEXEL.y * 64.0), blur.y);
    thickness *= max(1.0 + uneven * (1.3 * (banks - 0.5) + 0.7 * (wisps - 0.5)), 0.05);
  }
  return thickness;
}

// The share of the sun's or moon's light reaching a view-space point, as the
// game's shadowed sun shaders (SunLight_DL_CS, SunLight_DL_CS_ES and
// SSLighting2_Sun_LargestCascade) shadow a surface there. They take the first
// cascade whose square holds the point and whose depth range does not lie
// toward the light from it; the last cascade is their region's edge, beyond
// which the game lights surfaces without shadow maps. The shadow is faded out
// toward the sphere the shadows end at: to lit, or for LargestCascade to its
// world shadow mask. Then the cloud shadow. The cascade lookup is one
// comparison where those shaders take four. The terms those shaders add that
// do not shadow (a visibility offset, a fade with view depth, a least
// visibility for specular light) are left out, so fog in open sun stays the
// game's.
float SunVisibility(float3 view_position) {
  const float3 projected = mul(float4(view_position, 1.0), sun_scene.m_shadowProjection).xyz;
  uint width, height;
  shadow_map.GetDimensions(width, height);
  for (uint cascade = 0u; cascade < 4u; ++cascade) {
    const float4 transform = cascade == 0u ? float4(0.0, 0.0, 0.0, 1.0) : sun_scene.m_shadowProjection2[max(cascade, 1u) - 1u];
    const float3 clip = projected * transform.w + transform.xyz;
    // Stored depth grows toward the light, so a larger stored depth blocks.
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
  const float thickness = FogSlabThickness(FogViewPosition(FogClip((cell + 0.5) / cells), 1.0), near_depth, far_depth);

  // 1. Whose shadows these are (FogLightsMatch). The terrain's shadows and
  // sky visibility follow the fog's light and geometry.
  const float from_maps = fog_shadow_strength * FogLightsMatch(fog_object.m_localParam[1].xyz, normalize(mul(float4(sun_light_params[0].xyz, 0.0), sun_scene.m_view).xyz));
  const float from_terrain = (fog_flags & FOG_FLAG_TERRAIN) != 0u ? fog_shadow_strength : 0.0;
  if (fog_shadow_strength <= 0.0) {
    estimate[id.xy] = float4(1.0, thickness, 1.0, 0.0);
    return;
  }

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

  // 2. The points, which move every frame.
  const float3 offset = CellPoints(id.xy);
  float lit = 0.0;
  float sky_lit = 0.0;
  for (uint tap = 0u; tap < TAPS; ++tap) {
    // A second sequence spreads the taps across the cell while the first
    // coordinate strides its depth.
    const float2 across = frac(offset.xy + float(tap) * float2(0.7548776662, 0.5698402910));
    const float3 view_position = FogViewPosition(FogClip((cell + across) / cells), lerp(near_depth, far_depth, (float(tap) + offset.z) / float(TAPS)));
    const float3 world_position = mul(float4(view_position, 1.0), fog_scene.m_view).xyz;
    float reached = 1.0;
    if (from_maps > 0.0) {
      const float clouds = CloudShadow(cloud_shadow_map, linear_wrap, view_position, sun_scene.m_view, sun_light_params[0].xyz);
      reached = lerp(1.0, SunVisibility(view_position) * clouds, from_maps);
    }
    const float phi = 6.2831853 * frac(offset.z + (float(tap) + 0.5) * 0.25);
    const float2 dir_xz = float2(cos(phi), sin(phi));
    const float cone_radius = lerp(1.5, 4.0, frac(offset.x + float(tap) * 0.37));
    const float open_up = ReadRainOpenness(rain_cover, linear_clamp, world_position, fog_materials[4], 0.01);
    const float open_cone = ReadRainOpenness(rain_cover, linear_clamp, world_position + float3(cone_radius * dir_xz.x, cone_radius * 0.2, cone_radius * dir_xz.y), fog_materials[4], 0.01);
    const float v_sky_shelter = 0.5 * (open_up + open_cone);
    float v_sky_terrain = 1.0;
    if (from_terrain > 0.0) {
      // Shared terrain shadow sweep: world height of shadow top in x, horizontal
      // distance to casting ground in y. Far level runs when Shadows is Vanilla.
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
              const float edge = TERRAIN_EDGE + top.y * LIGHT_WIDTH;
              terrain_vis = smoothstep(-edge, 0.0, world_position.y - top.x);
            }
          }
        }
        if (near_weight > 0.0) {
          const float2 top = SampleTerrainShadow(terrain_shadow_near, linear_clamp, near_texel, near_level.w);
          if (top.x > 0.5 * TERRAIN_SHADOW_NONE) {
            const float edge = TERRAIN_EDGE + top.y * LIGHT_WIDTH;
            terrain_vis = lerp(terrain_vis, smoothstep(-edge, 0.0, world_position.y - top.x), near_weight);
          } else {
            terrain_vis = lerp(terrain_vis, 1.0, near_weight);
          }
        }
        reached *= lerp(1.0, terrain_vis, from_terrain);
      }
      // Terrain horizon sky visibility along the tap's jittered azimuth.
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
    sky_lit += lerp(1.0, v_sky_shelter * v_sky_terrain, fog_shadow_strength);
  }
  estimate[id.xy] = float4(lit / float(TAPS), thickness, sky_lit / float(TAPS), 0.0);
}
