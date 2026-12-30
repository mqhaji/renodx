// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_RIVER_HLSLI_
#define SRC_GAMES_MGSV_WATER_RIVER_HLSLI_

// The game's river shader family: rivers, ponds and puddles (the model), the
// two-layer river, its overlay and a helicopter's downwash on water. One source
// with switches for the variants that read normal maps with x in alpha and y in
// green (Hnm). A wrapper sets RIVER_KIND, and RIVER_RIPPLE for the variants
// that bend the normal by the ripple image.
//
// Water on Enhanced takes the sun's or moon's light and the ambient light as
// surfaces get them, and the overlay is lit as the foam it draws. The rivers
// also refract the scene by Snell's law, fade the bed with depth and reflect by
// Fresnel's equations. A mirror ray looks for what it meets on screen and then
// in what the screen showed earlier (river_mirror.hlsli), and else takes the sky
// environment map where the game's cube shows sky and the cube relit elsewhere.
// Ripples too small for a pixel blur the reflections (ripple_loss). In rain,
// drops leave rings, but not under the game's rain shelters. The downwash keeps
// the game's look.

#include "../atmosphere/clouds/cloud_shadow.hlsli"
#include "../atmosphere/rain_cover.hlsli"
#include "../lighting/reflections/area_cube.hlsli"
#include "../lighting/shadows/terrain_shadows.hlsli"
#include "../rendering/motion.hlsli"
#include "../rendering/random.hlsli"
#include "../shared.h"
#include "../atmosphere/sky/atmosphere.hlsli"
#include "./panorama.hlsli"
#include "./river_native.hlsli"
#include "./water_common.hlsli"

#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER || RIVER_KIND == RIVER_OVERLAY
// RiverFrame in river.hpp: the count of scroll steps, 0 while no surface record
// is kept, the rain's strength and a clock in seconds; the rain cover map's
// place; then the engine's latest scroll steps, newest first, each its offsets
// and its change.
Buffer<float4> river_frame : register(t25);
// After the shader's two outputs (surface_record.hpp).
RWTexture2D<float4> surface_record : register(u2);

// How far the engine moved a draw's scroll offsets this frame: the change of
// the step that left them.
float4 ScrollChange(float4 offsets) {
  const uint step_count = uint(river_frame.Load(0).x);
  float4 change = 0.0;
  [loop]
  for (uint index = 0u; index < step_count; ++index) {
    if (all(river_frame.Load(2u + 2u * index) == offsets)) {
      change = river_frame.Load(3u + 2u * index);
      break;
    }
  }
  return change;
}
#endif

#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
#include "./river_mirror.hlsli"

// The specular light is the sun's or moon's reflection, so the drawn disc is left
// out: sky on screen within this angle of the light, in radians, and less so up
// to twice it, gives way to the sky environment map's, which has no disc, where
// it is this many times as bright. The angle covers the moon's disc, 2 degrees
// across, and the 1.8 degrees that the discs are off the light's direction.
static const float WATER_DISC_REACH = 0.07;
static const float WATER_DISC_LEVEL = 4.0;
static const float WATER_MIN_FOG_TRANSMITTANCE = 0.05;

// By the normal map's level, the variance of the slopes along a direction that
// the level has averaged away (river_ripple_loss.cs_5_0.hlsl).
Texture2D<float> ripple_loss : register(t26);
Texture2D<float4> rain_cover : register(t27);

// Rings of raindrops: each cell of a few turned grids takes one drop after
// another, whose ring widens to its reach and fades. The cells are half a meter
// wide, a game unit taken as one, and in every second grid half that, for
// smaller drops; the rings' lengths are shares of a cell's.
static const int RAIN_LAYERS = 4;
static const float RAIN_CELL = 0.5;
static const float RAIN_RING_REACH = 0.4;
static const float RAIN_WAVE_LENGTH = 0.09;
static const float RAIN_WAVE_SLOPE = 0.4;
static const float RAIN_RING_SECONDS = 0.8;
// The variance of the slopes in rain at full strength, most of it from drops too
// small to draw a ring for.
static const float RAIN_VARIANCE = 0.0015;

// The slope of the rings at a place on level water, where a pixel of this width
// resolves them.
float2 RainSlope(float2 place, float pixel_width, float strength, float seconds) {
  float2 slope = 0.0;
  [unroll]
  for (int layer = 0; layer < RAIN_LAYERS; ++layer) {
    const float cell_width = RAIN_CELL / float(1 + layer % 2);
    const float shown = saturate(2.0 - 2.0 * pixel_width / (RAIN_WAVE_LENGTH * cell_width));
    float2 turn;
    sincos(1.9 * float(layer), turn.x, turn.y);
    const float2x2 grid = float2x2(turn.y, turn.x, -turn.x, turn.y);
    const float2 at = mul(grid, place / cell_width);
    const float2 cell = floor(at);
    // The cells' drops fall at different times, each drop at another place.
    const float cycles = seconds / RAIN_RING_SECONDS + frac(dot(cell, float2(0.7549, 0.5698)) + 0.39 * float(layer));
    const float age = frac(cycles);
    const float3 drop = Random3(uint3(int2(cell), RAIN_LAYERS * int(cycles) + layer));
    const float2 from_drop = at - cell - 0.5 - (drop.xy - 0.5) * (1.0 - 2.0 * RAIN_RING_REACH);
    const float radius = length(from_drop);
    // Two waves behind the ring's front.
    const float behind = saturate((age * RAIN_RING_REACH - radius) / (2.0 * RAIN_WAVE_LENGTH));
    slope += mul(from_drop / max(radius, 1e-4), grid) * (step(drop.z, strength) * shown * RAIN_WAVE_SLOPE * sin(12.5664 * behind) * 4.0 * behind * (1.0 - behind) * (1.0 - age) * (1.0 - age));
  }
  return slope;
}

static const float WATER_INDEX = 1.333;
// The most a water column reflects of the light that enters it (Lee et al.
// 1998, deep water with backscattering up to 1.5 times the absorption).
static const float WATER_DEEP_ALBEDO = 0.2;
// A bed of albedo 0.2 under water against the same bed dry: the surface sends
// light back down (OpenPBR's coat darkening; water's internal reflectance is
// 0.475).
static const float WATER_SUBMERGED_BED = 0.58;
// Per meter, a game unit taken as one, at 680, 550 and 440 nm (Pope and Fry
// 1997).
static const float3 PURE_WATER_ABSORPTION = float3(0.465, 0.0565, 0.00635);
// Depth past which the bed's place and fade no longer change what shows.
static const float WATER_MAX_DEPTH = 8.0;
// Caustics: the steepest slope of the ripples (the 99th percentile of the
// Africa puddle's two taps), how far their reach spans the taps' spacing, and
// the least area the light's footprint narrows to.
static const float WATER_RIPPLE_SLOPE = 0.12;
static const float WATER_CAUSTIC_FOLD = 2.5;
static const float WATER_CAUSTIC_SOFTNESS = 0.3;
// The widest a reflected point's footprint spreads, in screen heights.
static const float WATER_MAX_FOOTPRINT = 0.03;

// The sun's light on a bed point over what a level surface would send there,
// approximately: how much the refracted light's footprint shrinks or grows on
// its way down (Wallace 2016), from four taps of the ripples' slope around
// the surface point a level surface would send the light from (README.md).
// In the surface's tangent frame: light is the direction to the sun, bed the
// bed point from the pixel's surface point, uv_per_unit the uv's change along
// the plane's axes.
float Caustic(float2 uv, float2x2 uv_per_unit, float4 offset_uv, float2 uv_scale, float3 light, float2 bed, float depth, float footprint) {
  const float refracted_cosine = sqrt(1.0 - (1.0 - light.z * light.z) / (WATER_INDEX * WATER_INDEX));
  // To first order a slope turns the refracted ray by 1 - cos i / (n cos t)
  // of itself. The ray's travel over the depth changes by that across the
  // sun's azimuth and by that over cos^2 t along it.
  const float turn = depth * (1.0 - light.z / (WATER_INDEX * refracted_cosine));
  const float2 travel = turn * float2(1.0 / (refracted_cosine * refracted_cosine), 1.0);
  uint width, height;
  normal_texture.GetDimensions(width, height);
  const float texel = 1.0 / (sqrt(abs(determinant(uv_per_unit))) * uv_scale.x * float(width));
  const float spacing = max(max(footprint, texel), WATER_RIPPLE_SLOPE * travel.x / WATER_CAUSTIC_FOLD);
  const float fold = WATER_RIPPLE_SLOPE * travel.x / spacing;
  // A reach well inside the spacing leaves no pattern.
  if (fold < 0.1) return 1.0;
  const float level = log2(spacing / texel);
  const float sun_side = length(light.xy);
  const float2 along = sun_side > 1e-4 ? light.xy / sun_side : float2(1.0, 0.0);
  const float2x2 axes = float2x2(along, float2(-along.y, along.x));
  const float2 middle_uv = uv + mul(uv_per_unit, bed + (depth / (WATER_INDEX * refracted_cosine)) * light.xy);
  // The slope's change along the sun's azimuth and across it: the sum of the
  // two taps' normals stands for twice the surface's slope.
  float2 changes[2];
  [unroll]
  for (int axis = 0; axis < 2; ++axis) {
    const float2 half_step_uv = mul(uv_per_unit, 0.5 * spacing * axes[axis]);
    changes[axis] = mul(axes, normal_texture.SampleLevel(g_samplerAnisotropic_Wrap, (middle_uv + half_step_uv) * uv_scale.x + offset_uv.xy, level).ag
                                  + normal_texture.SampleLevel(g_samplerAnisotropic_Wrap, (middle_uv + half_step_uv) * uv_scale.y * 0.97f + offset_uv.zw, level).ag
                                  - normal_texture.SampleLevel(g_samplerAnisotropic_Wrap, (middle_uv - half_step_uv) * uv_scale.x + offset_uv.xy, level).ag
                                  - normal_texture.SampleLevel(g_samplerAnisotropic_Wrap, (middle_uv - half_step_uv) * uv_scale.y * 0.97f + offset_uv.zw, level).ag)
                    * travel / spacing;
  }
  // The footprint's area after over before. Where it folds to nothing the
  // light is finite all the same: WATER_CAUSTIC_SOFTNESS stands for the
  // ripples under the spacing, and the last term for the mean that leaves
  // above 1 (fitted to the Africa puddle's map).
  const float area = (1.0 - changes[0].x) * (1.0 - changes[1].y) - changes[0].y * changes[1].x;
  return sqrt((1.0 + WATER_CAUSTIC_SOFTNESS * WATER_CAUSTIC_SOFTNESS) / (area * area + WATER_CAUSTIC_SOFTNESS * WATER_CAUSTIC_SOFTNESS)) / (1.0 + 0.05 * fold * fold);
}

#endif

#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER || RIVER_KIND == RIVER_OVERLAY
// A pixel shader that writes an unordered-access view runs before the depth
// test unless the test is forced first, and the record must hold only water
// that passed it.
[earlydepthstencil]
#endif
void main(
    float4 vertex_color: COLOR0,
    float4 position: SV_Position,
    float2 uv: TEXCOORD0,
    // z is the surface's view depth.
    float3 base_position: TEXCOORD1,
    float4 shadow_position: TEXCOORD2,
    float4 view_position: TEXCOORD3,
    float3 world_position: TEXCOORD4,
#if RIVER_KIND == RIVER_TWO_LAYER || RIVER_KIND == RIVER_OVERLAY
    float2 second_uv: TEXCOORD5,
    float3 tangent_to_world[3]: TEXCOORD6,
#else
    float3 tangent_to_world[3]: TEXCOORD5,
#endif
    out float4 output0: SV_Target0,
    out float4 output1: SV_Target1) {
  const float2 pixel = position.xy - 0.5;
  const float3 eye_direction = normalize(world_position.xyz - g_psScene.m_eyepos.xyz);
  const float4 normal_offset_uv = g_psMaterial.m_materials[0];

  // The normal.
#if RIVER_KIND == RIVER_TWO_LAYER || RIVER_KIND == RIVER_OVERLAY
  const float2 normal_uv_scale = g_psMaterial.m_materials[6].xy;
#else
  const float2 normal_uv_scale = g_psMaterial.m_materials[3].xy;
#endif
  const float3 local_normal = CalcLocalNormal(uv, normal_offset_uv, normal_uv_scale.x, normal_uv_scale.y);
  const float3 world_normal = tangent_to_world[0] * local_normal.x + tangent_to_world[1] * local_normal.y + tangent_to_world[2] * local_normal.z;
#if RIVER_RIPPLE
  float3 normal = AddRippleNormal(world_normal, pixel);
#else
  float3 normal = world_normal;
#endif
#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
  // The slopes and the mirror ray. The ray is followed before anything is lit:
  // its loops run faster the less the shader holds meanwhile.
  const float3 surface_normal = normalize(tangent_to_world[2]);
  const float view_rise = saturate(dot(-eye_direction, surface_normal));
  // The variance, along any direction, of the slopes that the pixel's normal
  // leaves out; the surface in view over the level area it covers.
  float unresolved = 0.0;
  float in_view = 0.0;
  float reflectance = 0.0;
  float3 mirror = 0.0;
  // The cube's sky, with no share without Sky on Enhanced.
  float4 cube_sky_mean = 0.0;
  MirrorMeeting meeting = (MirrorMeeting)0;
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    // Rain on level water, where the game's ground gets wet too.
    const float3 position_dx = ddx(world_position);
    const float3 position_dy = ddy(world_position);
    float rain = river_frame.Load(0).y * smoothstep(0.6, 0.8, surface_normal.y);
    [branch]
    if (rain > 0.0) {
      rain *= ReadRainOpenness(rain_cover, g_samplerLinear_Clamp, world_position, river_frame.Load(1), 0.04);
      const float pixel_width = sqrt(max(dot(position_dx, position_dx), dot(position_dy, position_dy)));
      [branch]
      if (pixel_width < RAIN_WAVE_LENGTH * RAIN_CELL) {
        normal.xz += RainSlope(world_position.xz, pixel_width, rain, river_frame.Load(0).z);
        normal = normalize(normal);
      }
    }

    // Left out are what the two taps' levels of the normal map have lost (half
    // their sum is the slope), the rain's slopes, and how far the normal turns
    // across the pixel (Tokuyoshi and Kaplanyan 2019).
    uint ripple_levels, one_row;
    ripple_loss.GetDimensions(ripple_levels, one_row);
    const float2 ripple_level = float2(normal_texture.CalculateLevelOfDetail(g_samplerLinear_Wrap, uv * normal_uv_scale.x), normal_texture.CalculateLevelOfDetail(g_samplerLinear_Wrap, uv * normal_uv_scale.y * 0.97f));
    const float2 loss_place = (ripple_level + 0.5) / float(max(ripple_levels, 1u));
    const float3 normal_dx = ddx(normal);
    const float3 normal_dy = ddy(normal);
    unresolved = 0.25 * (ripple_loss.SampleLevel(g_samplerLinear_Clamp, float2(loss_place.x, 0.5), 0.0) + ripple_loss.SampleLevel(g_samplerLinear_Clamp, float2(loss_place.y, 0.5), 0.0))
                 + RAIN_VARIANCE * rain + min(0.125 * (dot(normal_dx, normal_dx) + dot(normal_dy, normal_dy)), 0.045);
    // At a low angle the ripples hide their far sides: the slopes in view lean
    // toward the eye and vary less, as on the sea (ocean.hlsli). Two of them a
    // deviation apart to each side stand for the reflectance's mean.
    const float facing = dot(-eye_direction, normal);
    const float facing_variance = unresolved * (1.0 - facing * facing);
    const float facing_root = max(sqrt(facing * facing + TWO_OVER_PI * facing_variance), 1e-4);
    const float3 normal_in_view = normalize(normal - (eye_direction + facing * normal) * (unresolved / facing_root));
    in_view = 0.5 * (facing + facing_root);
    const float facing_in_view = facing + facing_variance / facing_root;
    const float facing_deviation = sqrt(facing_variance * (1.0 - (1.0 - TWO_OVER_PI) * facing_variance / (facing_root * facing_root)));
    reflectance = 0.5 * (WaterReflectance(saturate(facing_in_view - facing_deviation)) + WaterReflectance(saturate(facing_in_view + facing_deviation)));

    // Kept above the surface's plane: a ray the ripples turn below it would meet
    // the bed in the trace and the ground in the cube.
    mirror = reflect(eye_direction, normal_in_view);
    mirror = normalize(mirror + surface_normal * max(0.0, 0.02 - dot(mirror, surface_normal)));
    cube_sky_mean = GetCubeSkyMean();
    if (vertex_color.w > 0.0) {
      meeting = FollowMirror(view_position.xyz, world_position - g_psScene.m_eyepos.xyz, mirror, surface_normal, 2.0 * sqrt(unresolved), view_rise, int2(position.xy), cube_sky_mean.a > 0.0);
    }
  }
#endif

  // The material's values.
#if RIVER_KIND == RIVER_TWO_LAYER
  // NGetMaskRate: where the second layer shows, from the mask and the second
  // layer's coverage.
  const float2 second_uv_scale = g_psMaterial.m_materials[6].zw;
  const float4 second_offset_uv = g_psMaterial.m_materials[4];
  const float2 mask_uv = second_uv + world_normal.xz * 0.04f * g_psMaterial.m_materials[5].y;
  const float2 coverage_uv = uv + normal.xz * (4.0f * g_psMaterial.m_materials[3].w);
  const float4 coverage0 = second_base_texture.Sample(g_samplerLinear_Wrap, coverage_uv * second_uv_scale.x + second_offset_uv.xy);
  const float4 coverage1 = second_base_texture.Sample(g_samplerLinear_Wrap, coverage_uv * second_uv_scale.y + second_offset_uv.zw);
  const float second_layer = mask_texture.Sample(g_samplerLinear_Wrap, mask_uv).g * saturate(coverage0.a + coverage1.a);
  // NGetMaterialParams2: the two layers' values blended by it.
  const float transparency = g_psMaterial.m_materials[1].x * (1.0 - second_layer) + g_psMaterial.m_materials[3].x * second_layer;
  const float transparency_depth_scale = g_psMaterial.m_materials[1].y * (1.0 - second_layer) + g_psMaterial.m_materials[3].y * second_layer;
  const float reflection_rate = g_psMaterial.m_materials[1].z * (1.0 - second_layer) + g_psMaterial.m_materials[3].z * second_layer;
  const float distortion_power = g_psMaterial.m_materials[1].w * (1.0 - second_layer) + g_psMaterial.m_materials[3].w * second_layer;
  const float shadow_rate = g_psMaterial.m_materials[2].x * (1.0 - second_layer) + g_psMaterial.m_materials[5].x * second_layer;
  const float3 weather_color = g_psMaterial.m_materials[7].xyz;
  const float oil_intensity = g_psMaterial.m_materials[5].z;
#else
  const float transparency = g_psMaterial.m_materials[1].x;
  const float transparency_depth_scale = g_psMaterial.m_materials[1].y;
  const float reflection_rate = g_psMaterial.m_materials[1].z;
  const float distortion_power = g_psMaterial.m_materials[1].w;
  const float shadow_rate = g_psMaterial.m_materials[2].x;
#if RIVER_KIND == RIVER_OVERLAY
  const float3 weather_color = g_psMaterial.m_materials[7].xyz;
#else
  const float3 weather_color = g_psMaterial.m_materials[4].xyz;
#endif
#if RIVER_KIND == RIVER_MODEL
  const float oil_intensity = g_psMaterial.m_materials[3].w;
#endif
#endif

  float shadow = SunShadow(shadow_position, base_position.z, shadow_rate);
  // On Enhanced the sun's shadow stays, and the terrain's takes over past the
  // cascades, as on land.
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    shadow = CascadeShadow(shadow_atlas, shadow_position, base_position.z);
    const float past_cascades = PastCascades(base_position.z);
    const float terrain_share = TerrainShadowShare(base_position.xyz);
    [branch]
    if (past_cascades > 0.0 || terrain_share > 0.0) {
      const float terrain_visibility = TerrainSunVisibility(world_position, g_samplerLinear_Clamp);
      shadow = min(shadow * lerp(1.0, terrain_visibility, past_cascades), lerp(1.0, terrain_visibility, terrain_share));
    }
  }

  // The scene's depth at the pixel: the G-buffer depth in x and the depth the
  // soft edge reads in y.
  const float2 screen_uv = ScreenToTextureCoordinate(pixel);
  const float2 scene_depth = depth_texture.Sample(g_samplerPoint_Clamp, screen_uv).xy;
  const float scene_z = g_psScene.m_projectionParam.z / (scene_depth.x - g_psScene.m_projectionParam.w);
  const float scene_z_second = g_psScene.m_projectionParam.z / (scene_depth.y - g_psScene.m_projectionParam.w);

#if RIVER_KIND != RIVER_OVERLAY
  // How far the body lets the scene through: none at the edge, the material's
  // transparency beyond 1 / transparency_depth_scale.
  const float transparency_blend = saturate((scene_z - base_position.z) * transparency_depth_scale);
  float3 refraction = 0.0;
#if RIVER_KIND == RIVER_DOWNWASH
  refraction = Refraction(screen_uv + normal.xz * distortion_power);
#else
  if (!CUSTOM_MGSV_ENHANCED_WATER) {
    refraction = Refraction(screen_uv + normal.xz * distortion_power);
  }
#endif
#endif

  const float3 sun_direction = g_psObject.m_localParam[0].xyz;
  // The sun's or moon's light and the ambient light are what surfaces get, the
  // share of the beam that the sky leaves and the physical sky's light
  // (engine/sky_state.hpp); on Enhanced also under the clouds' shadow. The game
  // tints its cube with the whole light, as a stand-in for the sky's.
  float3 sun_light = g_psObject.m_localParam[1].xyz * g_psScene.m_exposure.z;
  const float3 sun_color = sun_light / CUSTOM_MGSV_SUN_BEAM_SHARE;
  bool ambient_follows_sky = false;
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    sun_light *= CloudShadowWorld(cloud_shadow_map, g_samplerLinear_Wrap, g_psScene.m_eyepos.xyz, world_position - g_psScene.m_eyepos.xyz, sun_direction);
    ambient_follows_sky = CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING && sky_level.Load(int3(0, 0, 0)).a > 0.5;
  }
  float fresnel = 0.0;
  float3 cube = 0.0;
  float3 diffuse = 0.0;
  float3 specular = 0.0;
#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
  if (!CUSTOM_MGSV_ENHANCED_WATER) {
    cube = CubeReflection(normal, eye_direction, sun_color, weather_color, fresnel);
    SunLight(normal, sun_direction, sun_light, eye_direction, shadow, diffuse, specular);
  }
#elif RIVER_KIND == RIVER_DOWNWASH
  cube = CubeReflection(normal, eye_direction, sun_color, weather_color, fresnel);
  SunLight(normal, sun_direction, sun_light, eye_direction, shadow, diffuse, specular);
#else
  if (!CUSTOM_MGSV_ENHANCED_WATER) {
    cube = CubeReflection(normal, eye_direction, sun_color, weather_color, fresnel);
    SunLight(normal, sun_direction, sun_light, eye_direction, shadow, diffuse, specular);
  }
#endif
  // The hemisphere ambient light.
  float3 ambient = (g_psLight.m_lightParams[0].xyz * dot(normal, float3(0, 1, 0)) + g_psLight.m_lightParams[1].xyz) * g_psScene.m_exposure.z;

  // The body's color.
#if RIVER_KIND == RIVER_MODEL
  const float4 base = base_texture.Sample(g_samplerLinear_Wrap, uv + normal.xz * (4.0 * distortion_power));
  float4 albedo;
  albedo.xyz = DecodeIshiyama(base.xyz);
  albedo.w = base.w;
  albedo *= vertex_color;
#elif RIVER_KIND == RIVER_TWO_LAYER
  // NGetBaseColor2: the second layer over the first where the mask shows it.
  const float2 base_uv = uv + normal.xz * (4.0 * distortion_power);
  float4 base = base_texture.Sample(g_samplerLinear_Wrap, base_uv);
  float4 second0 = second_base_texture.Sample(g_samplerLinear_Wrap, base_uv * second_uv_scale.x + second_offset_uv.xy);
  const float4 second1 = second_base_texture.Sample(g_samplerLinear_Wrap, base_uv * second_uv_scale.y + second_offset_uv.zw);
  second0 = second0 * (1.0 - second1.a) + second1 * second1.a;
  base.xyz = DecodeIshiyama(base.xyz);
  second0.xyz = DecodeIshiyama(second0.xyz);
  float4 albedo;
  albedo.rgb = base.rgb * (1.0 - second_layer) + second0.rgb * second_layer;
  albedo.a = base.a;
  albedo *= vertex_color;
#elif RIVER_KIND == RIVER_OVERLAY
  // The overlay has no body behind its layer: its alpha is where the mask and
  // the layer's two taps show it, and its ambient light is scaled by the
  // material. Its layer uses the normal map's scales and offsets.
  ambient *= g_psMaterial.m_materials[4].xyz;
  const float2 mask_uv = second_uv + local_normal.xz * (0.04f * g_psMaterial.m_materials[5].y);
  const float2 layer_uv = uv + local_normal.xz * (4.0f * g_psMaterial.m_materials[1].w);
  float4 layer0 = base_texture.Sample(g_samplerLinear_Wrap, layer_uv * normal_uv_scale.x + normal_offset_uv.xy);
  const float4 layer1 = base_texture.Sample(g_samplerLinear_Wrap, layer_uv * normal_uv_scale.y + normal_offset_uv.zw);
  const float layer_alpha = mask_texture.Sample(g_samplerLinear_Wrap, mask_uv).g * saturate(layer0.a + layer1.a);
  layer0 = layer0 * (1.0 - layer1.a) + layer1 * layer1.a;
  float4 albedo;
  albedo.rgb = DecodeIshiyama(layer0.xyz);
  albedo.a = layer_alpha;
  albedo *= vertex_color;
  const float3 refraction = float3(0, 0, 0);
  const float transparency_blend = 1.0;
#else
  // The downwash's color is the ripple image.
  float4 albedo = ripple_texture.Sample(g_samplerLinear_Wrap, pixel / g_psSystem.m_renderInfo.xy);
  albedo.xyz = saturate(albedo.xyz * 4.0);
  albedo.w = albedo.y;
#endif

  // A soft edge where the surface meets the scene.
  const float depth_blend_scale = g_psObject.m_localParam[2].x;
  float edge = saturate((scene_z - base_position.z) * depth_blend_scale);
  edge = 1.0 - (1.0 - edge) * (1.0 - edge) * (1.0 - edge);
  float edge_second = saturate((min(scene_z, scene_z_second * 1.05f) - base_position.z) * depth_blend_scale);
  edge_second = 1.0 - (1.0 - edge_second) * (1.0 - edge_second) * (1.0 - edge_second);

  // NCalcLightedExposuredColor: the lit body over the refracted scene by
  // transparency, then the sun's specular and the reflection.
  const float body_transparency = 1.0 - (1.0 - transparency) * transparency_blend;
  const float shadow_factor = saturate(shadow + (1.0 - fresnel));
  float3 body = 0.0;
#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
  const float3 oil = OilColor(normal);
  if (!CUSTOM_MGSV_ENHANCED_WATER) {
    body = lerp(albedo.xyz * (diffuse * shadow_factor + ambient), refraction, body_transparency);
    body += body * oil * oil_intensity * 0.2;
  }
#elif RIVER_KIND == RIVER_DOWNWASH
  body = lerp(albedo.xyz * (diffuse * shadow_factor + ambient), refraction, body_transparency);
#else
  if (!CUSTOM_MGSV_ENHANCED_WATER) {
    body = lerp(albedo.xyz * (diffuse * shadow_factor + ambient), refraction, body_transparency);
  }
#endif
  float4 color;
#if RIVER_KIND == RIVER_OVERLAY
  // Foam and falling water: they scatter the light and mirror nothing.
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    color = VolumeFog(float4(albedo.xyz * (1.0 - transparency) * (sun_light * (saturate(dot(normal, sun_direction)) * shadow) + ambient), albedo.w), FogAt(pixel, base_position.z, true));
    if (river_frame.Load(0).x != 0.0 && color.w * edge > 0.5) {
      const float2 uv_dx = ddx(uv);
      const float2 uv_dy = ddy(uv);
      const float det = uv_dx.x * uv_dy.y - uv_dy.x * uv_dx.y;
      if (abs(det) > 1e-12) {
        const float4 change = ScrollChange(normal_offset_uv);
        const float2 uv_motion = -0.5 * (change.xy / normal_uv_scale.x + change.zw / normal_uv_scale.y);
        const float2 motion = float2(uv_motion.x * uv_dy.y - uv_dy.x * uv_motion.y, uv_dx.x * uv_motion.y - uv_motion.x * uv_dx.y) / det;
        surface_record[uint2(position.xy)] = float4(BoundPreciseMotion(motion, g_psSystem.m_renderInfo.xy), position.z, 1.0);
      }
    }
  } else
#elif RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    // The reflection. A mirror ray turns twice as far as the slope does.
    const float lobe = 2.0 * sqrt(unresolved);
    const float mirror_width = max(max(length(ddx(mirror)), length(ddy(mirror))), lobe);
    // The misses: the sky environment map where the cube shows sky, and the
    // rest of the cube relit. Without Sky on Enhanced, or with a cube that shows
    // no sky, lazily fall back to the game's cube with its brightness rule.
    const float sky = GetCubeSkyShare(mirror, mirror_width);
    const float3 open_sky = ReadSky(mirror, mirror_width);
    const float3 upward_ambient = (g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz) * g_psScene.m_exposure.z;
    const float3 surroundings = RelightCube(DecodeIshiyama(cube_texture.Sample(g_samplerLinear_Wrap, mirror).xyz), cube_sky_mean, upward_ambient + sun_light * saturate(sun_direction.y), ambient_follows_sky);
    float3 miss = 0.0;
    if (meeting.open) {
      miss = open_sky;
    } else if (cube_sky_mean.a > 0.0) {
      miss = sky * open_sky + (1.0 - sky) * surroundings;
    } else {
      float fallback_fresnel = 0.0;
      const float3 fallback_cube = CubeReflection(normal, eye_direction, sun_color, weather_color, fallback_fresnel);
      miss = fallback_cube * saturate(shadow + (1.0 - fallback_fresnel)) * reflection_rate;
    }
    const float4 fog = FogAt(pixel, base_position.z, true);
    const float3 fog_horizon = (fog.a < 0.999) ? (fog.rgb / max(1.0 - fog.a, 1e-4)) : 0.0;
    float3 hit_light = 0.0;
    float hit_travel = 0.0;
    bool hit_is_geometry = false;
    if (meeting.screen_weight > 0.0) {
      // Unfog the screen hit once at its depth so screen reflections,
      // panorama hits, and sky/cube misses share identical fog space.
      const int3 hit_px = int3(clamp(int2(meeting.hit), 0, int2(g_psSystem.m_renderInfo.xy) - 1), 0);
      const float hit_raw_depth = depth_texture.Load(hit_px).x;
      hit_is_geometry = hit_raw_depth > 0.0;
      float hit_z = base_position.z;
      float4 hit_fog = fog;
      if (hit_is_geometry) {
        hit_z = g_psScene.m_projectionParam.z / (hit_raw_depth - g_psScene.m_projectionParam.w);
        hit_fog = FogAt(meeting.hit - 0.5, hit_z, true);
        hit_travel = max(hit_z - base_position.z, 0.0);
      }
      const float max_footprint = WATER_MAX_FOOTPRINT * g_psSystem.m_renderInfo.y;
      const float2 on_screen = meeting.hit - position.xy;
      const float side = 0.5 * FOOTPRINT_UNIT * lobe * length(on_screen);
      const float stand_in_side = meeting.stretched ? (1.0 - meeting.hit_weight) * max_footprint : 0.0;
      const float2 footprint = min(float2(side, side / max(view_rise, 0.01)) + stand_in_side, max_footprint);
      const float2 toward_hit = on_screen / max(length(on_screen), 1e-3);
      const float3 light_view = mul(float4(sun_direction, 0.0), g_psScene.m_view).xyz;
      const float3 sky_seen = max(open_sky + fog.rgb, 1e-6);
      [unroll]
      for (int tap = 0; tap < 4; ++tap) {
        const float2 place = footprint * FOOTPRINT_TAPS[tap];
        const int3 tap_pixel = int3(clamp(int2(meeting.hit + place.x * float2(-toward_hit.y, toward_hit.x) + place.y * toward_hit), 0, int2(g_psSystem.m_renderInfo.xy) - 1), 0);
        float3 tap_light = renodx::color::srgb::Decode(max(0.0, scene_copy.Load(tap_pixel).xyz));
        if (cube_sky_mean.a > 0.0 && !(depth_texture.Load(tap_pixel).x > 0.0)) {
          const float2 tap_clip = ScreenToClipCoordinate(float2(tap_pixel.xy) + 0.5);
          const float3 tap_view = normalize(float3(tap_clip / float2(g_psScene.m_projection[0][0], g_psScene.m_projection[1][1]), 1.0 / g_psScene.m_projection[2][3]));
          const float near_light = 1.0 - smoothstep(WATER_DISC_REACH, 2.0 * WATER_DISC_REACH, length(tap_view - light_view));
          tap_light = lerp(tap_light, sky_seen, near_light * saturate(tap_light / (WATER_DISC_LEVEL * sky_seen) - 1.0));
        }
        hit_light += 0.25 * tap_light;
      }
      if (hit_is_geometry) {
        hit_light = max(hit_light - hit_fog.rgb, 0.0) / max(hit_fog.a, WATER_MIN_FOG_TRANSMITTANCE);
        // Apply consistent reflection-path fog extinction matching VolumeFog(miss).
        const float path_trans = (base_position.z > 1.0 && fog.a > 1e-4 && fog.a < 0.999) ? pow(saturate(fog.a), hit_travel / base_position.z) : 1.0;
        hit_light = hit_light * path_trans + fog_horizon * (1.0 - path_trans);
      } else {
        // Sky hits already carry atmospheric fog; bring them into pre-VolumeFog
        // linear space so VolumeFog(hit_reflection, fog) does not double-fog them.
        hit_light = max(hit_light - fog.rgb, 0.0) / max(fog.a, WATER_MIN_FOG_TRANSMITTANCE);
      }
    }
    // The panorama already stores unfogged surface radiance (panorama.cs_5_0.hlsl).
    const float panorama_share = meeting.remembered ? 1.0 - meeting.screen_weight : 0.0;
    hit_light = lerp(hit_light, meeting.remembered_light, panorama_share);
    const float hit_weight = meeting.remembered ? 1.0 : meeting.screen_weight;
    const float3 oil_tint = 1.0 + oil * oil_intensity;
    const float3 miss_reflection = (reflectance * (1.0 - hit_weight)) * miss * oil_tint;
    const float3 hit_reflection = (reflectance * hit_weight) * hit_light * oil_tint;
    // The colors are in the setting's tooltip (settings.hpp).
    float3 debug_color = 0.0;
    if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 0.5) {
      const float stand_in = meeting.stretched ? 1.0 : panorama_share;
      const float3 met = (1.0 - 0.5 * stand_in) * hit_light + 0.5 * float3(panorama_share, stand_in, 0.0) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
      const float3 unmet = (meeting.blocked ? float3(1, 0, 0) : float3(0, 0, (cube_sky_mean.a > 0.0) ? 0.25 + 0.75 * sky : 0.25)) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
      debug_color = lerp(unmet, met, hit_weight);
      if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 1.5) debug_color = meeting.remembered ? meeting.remembered_light : float3(meeting.open ? 0.0 : 1.0, 0.0, meeting.open ? 1.0 : 0.0) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    }

    // The sun's or moon's reflection, in place of the game's, off the slopes
    // that others hide from neither the eye nor the light.
    const float3 half_vector = normalize(sun_direction - eye_direction);
    const float half_rise = max(dot(half_vector, surface_normal), 0.01);
    const float3 slope_offset = half_vector / half_rise - normal / max(dot(normal, surface_normal), 0.01);
    const float sun_cosine = saturate(dot(sun_direction, surface_normal));
    const float sun_facing = saturate(dot(normal, sun_direction));
    const float sun_masking = WaveMasking(sun_facing * rsqrt(max(1.0 - sun_facing * sun_facing, 1e-4)), unresolved);
    specular = sun_light * (shadow * step(1e-6, sun_cosine) * SunReflection(half_rise, dot(slope_offset, slope_offset), max(unresolved, WATER_LEAST_VARIANCE), max(in_view + saturate(dot(-eye_direction, normal)) * sun_masking, 1e-3), saturate(dot(half_vector, sun_direction)))) * oil_tint;

    // The bed by Snell's law at the ripples' normal: taken as level at the depth
    // under the pixel, then at the depth where the refracted ray first lands.
    // Where something in front of the water shows there, the scene behind the
    // pixel stands in.
    const float3 view_up = normalize(mul(float4(surface_normal, 0.0), g_psScene.m_view).xyz);
    const float3 refracted = refract(normalize(view_position.xyz), normalize(mul(float4(normal, 0.0), g_psScene.m_view).xyz), 1.0 / WATER_INDEX);
    const float refracted_cosine = max(-dot(refracted, view_up), 0.2);
    const float3 bed_behind_pixel = view_position.xyz * (scene_z / base_position.z);
    float3 bed = bed_behind_pixel;
    float2 bed_pixel = position.xy;
    float bed_z = scene_z;
    [unroll]
    for (int landing = 0; landing < 2; ++landing) {
      const float3 landing_point = view_position.xyz + refracted * (clamp(dot(view_position.xyz - bed, view_up), 0.0, WATER_MAX_DEPTH) / refracted_cosine);
      const float4 landing_clip = mul(float4(landing_point, 1.0), g_psScene.m_projection);
      bed_pixel = (landing_clip.xy / landing_clip.w * float2(0.5, -0.5) + 0.5) * g_psSystem.m_renderInfo.xy;
      if (all(bed_pixel >= 0.0) && all(bed_pixel < g_psSystem.m_renderInfo.xy)) {
        const float raw_bed_depth = depth_texture.Load(int3(int2(bed_pixel), 0)).x;
        bed_z = raw_bed_depth > 0.0 ? g_psScene.m_projectionParam.z / (raw_bed_depth - g_psScene.m_projectionParam.w) : landing_clip.w;
      } else {
        bed_z = landing_clip.w;
      }
      bed = landing_point * (bed_z / landing_clip.w);
    }
    float2 bed_uv = bed_pixel * g_psSystem.m_renderBuffer.zw;
    if (bed_z < base_position.z) {
      bed_uv = screen_uv;
      bed = bed_behind_pixel;
    }

    // The water body (Lee et al. 1998): the bed's share falls as
    // exp(-kappa x path) along the refracted ways down to it and back, and the
    // column reflects the authored base color, taken as deep water's, of the
    // light that enters. The two-layer river's second layer is foam on top.
#if RIVER_KIND == RIVER_TWO_LAYER
    const float3 water_color = base.rgb * vertex_color.rgb;
    const float3 foam_color = second0.rgb * vertex_color.rgb;
    const float foam = second_layer;
#else
    const float3 water_color = albedo.xyz;
    const float3 foam_color = 0.0;
    const float foam = 0.0;
#endif
    const float water_transparency = g_psMaterial.m_materials[1].x;
    const float water_depth_scale = g_psMaterial.m_materials[1].y;
    const float depth = clamp(dot(view_position.xyz - bed, view_up), 0.0, WATER_MAX_DEPTH);
    const float path = depth
                       * (rsqrt(1.0 - (1.0 - sun_cosine * sun_cosine) / (WATER_INDEX * WATER_INDEX)) + 1.0 / refracted_cosine);
    // The authored transparency is the bed's share where the game's ramp to it
    // ends, seen at a cosine of 0.4 under a sun 26 degrees high: 2.73 times that
    // depth of path. A ramp shorter than a centimeter is a constant veil, set
    // at 0.3 of depth.
    const float ramp_depth = 0.4 / water_depth_scale;
    const float reference_path = 2.73 * lerp(0.3, ramp_depth, smoothstep(0.01, 0.05, ramp_depth));
    const float3 deep_color = min(water_color, WATER_DEEP_ALBEDO);
    // The backscattering share behind deep water's color (Lee's model
    // inverted, up to a common factor). With the particles scattering alike in
    // every channel, their absorption goes as its inverse; pure water's adds.
    const float3 backscatter = deep_color / (1.0 + 11.8 * deep_color - 22.1 * deep_color * deep_color) + 1e-3;
    const float particles = max(-log(max(water_transparency, 0.01)) / reference_path - PURE_WATER_ABSORPTION.g, 0.0);
    const float3 kappa = particles * min(backscatter.g / backscatter, 8.0) + PURE_WATER_ABSORPTION;
    // Depth means nothing on steep water: the game's mix there.
    const float game_bed_share = 1.0 - (1.0 - water_transparency) * saturate((scene_z - base_position.z) * water_depth_scale);
    const float level_water = smoothstep(0.6, 0.8, surface_normal.y);
    const float3 bed_share = lerp(game_bed_share, exp(-kappa * path), level_water);
    // The light that enters: the sun's or moon's through water's Fresnel, the
    // sky's through its mean over the hemisphere, 0.066.
    const float3 entering = sun_light * (sun_facing * shadow * (1.0 - WaterReflectance(sun_facing))) + 0.934 * ambient;
    const float3 body_oil = 1.0 + oil * oil_intensity * 0.2;
    const float3 column = (1.0 - reflectance) * deep_color * entering * (1.0 - bed_share) * body_oil;
    // Caustics: the ripples focus the sun's share of the bed's light, taken
    // as an upward surface's under the sun's shadow at the pixel. The uv's change
    // along the tangent plane comes from the view position's derivatives, which
    // stay precise far from the world's origin.
    const float2 uv_dx = ddx(uv);
    const float2 uv_dy = ddy(uv);
    const float3 tangent = normalize(tangent_to_world[0]);
    const float3 bitangent = normalize(tangent_to_world[1]);
    const float2x3 plane = float2x3(mul(float4(tangent, 0.0), g_psScene.m_view).xyz, mul(float4(bitangent, 0.0), g_psScene.m_view).xyz);
    const float2 plane_dx = mul(plane, ddx(view_position.xyz));
    const float2 plane_dy = mul(plane, ddy(view_position.xyz));
    const float pixel_area = plane_dx.x * plane_dy.y - plane_dy.x * plane_dx.y;
    const float3 light = float3(dot(sun_direction, tangent), dot(sun_direction, bitangent), dot(sun_direction, surface_normal));
    const float3 bed_sun = sun_light * (saturate(sun_direction.y) * shadow);
    // Skipped where less than a hundredth of that shows through the surface, the
    // water and the foam.
    const float3 caustic_share = CUSTOM_MGSV_WATER_CAUSTICS * level_water * bed_sun / max(bed_sun + upward_ambient, 1e-6);
    const float3 caustic_seen = caustic_share * bed_share * ((1.0 - reflectance) * (1.0 - foam));
    float focus = 1.0;
    [branch]
    if ((max(caustic_seen.r, max(caustic_seen.g, caustic_seen.b)) > 0.01 || CUSTOM_MGSV_WATER_DEBUG_VIEW >= 2.5) && depth * light.z > 0.0 && abs(pixel_area) > 1e-12) {
      const float2x2 uv_per_unit = float2x2(uv_dx.x * plane_dy.y - uv_dy.x * plane_dx.y, uv_dy.x * plane_dx.x - uv_dx.x * plane_dy.x,
                                            uv_dx.y * plane_dy.y - uv_dy.y * plane_dx.y, uv_dy.y * plane_dx.x - uv_dx.y * plane_dy.x)
                                   / pixel_area;
      focus = Caustic(uv, uv_per_unit, normal_offset_uv, normal_uv_scale, light, mul(plane, bed - view_position.xyz), depth, sqrt(abs(pixel_area)));
    }
    const float3 caustic = 1.0 + caustic_share * (focus - 1.0);
    // Unfog the refracted bed at its own depth so underwater air-fog glow is
    // removed and VolumeFog applies camera-to-surface fog exactly once.
    const float4 bed_fog = FogAt(bed_pixel - 0.5, max(bed_z, 0.1), true);
    const float3 unfogged_bed = max(Refraction(bed_uv) - bed_fog.rgb, 0.0) / max(bed_fog.a, WATER_MIN_FOG_TRANSMITTANCE);
    const float3 seen_bed = (1.0 - reflectance) * WATER_SUBMERGED_BED * bed_share * caustic * unfogged_bed * body_oil;

    // Foam scatters the light that reaches it back out diffusely and hides the
    // water and its reflection where it covers them.
    color = VolumeFog(float4(column + specular + miss_reflection + hit_reflection + seen_bed, albedo.w), fog);
    color.xyz = lerp(color.xyz, VolumeFog(float4(foam_color * (sun_light * (sun_facing * shadow) + ambient), 1.0), fog).xyz, foam);
    if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 0.5) {
      color = float4((CUSTOM_MGSV_WATER_DEBUG_VIEW >= 2.5) ? (0.25 * focus / CUSTOM_POST_SCENE_EXPOSURE_SCALE) : debug_color, 1.0);
      edge = 1.0;
      edge_second = 1.0;
    }

    // The surface record, where the water covers most of the pixel. A tap reads
    // its texture at uv x scale + offset, so its pattern moved by -change / scale
    // in uv. One motion vector can follow only the mean of the two taps, or the
    // foam's; the uv's derivatives carry it to the screen.
    if (river_frame.Load(0).x != 0.0 && color.w * edge > 0.5) {
      const float4 change = ScrollChange(normal_offset_uv);
      float2 uv_motion = -0.5 * (change.xy / normal_uv_scale.x + change.zw / (normal_uv_scale.y * 0.97));
#if RIVER_KIND == RIVER_TWO_LAYER
      const float4 foam_change = ScrollChange(second_offset_uv);
      uv_motion = lerp(uv_motion, -0.5 * (foam_change.xy / second_uv_scale.x + foam_change.zw / second_uv_scale.y), foam);
#endif
      const float2 motion = float2(uv_motion.x * uv_dy.y - uv_dy.x * uv_motion.y, uv_dx.x * uv_motion.y - uv_motion.x * uv_dx.y) / (uv_dx.x * uv_dy.y - uv_dy.x * uv_dx.y);
      surface_record[uint2(position.xy)] = float4(BoundPreciseMotion(motion, g_psSystem.m_renderInfo.xy), position.z, 1.0);
    }
  } else
#endif
  {
    float3 highlights = specular + cube * fresnel * shadow_factor * reflection_rate;
#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
    highlights += highlights * oil * oil_intensity;
#endif
    color = VolumeFog(float4(body + highlights, albedo.w), FogAt(pixel, base_position.z, CUSTOM_MGSV_ENHANCED_WATER));
  }

  const float3 encoded = EncodeSrgb(color.xyz);

  output0 = float4(encoded * (color.w * edge), color.w * edge);
#if RIVER_KIND == RIVER_DOWNWASH
  output1 = output0;
#else
  output1 = float4(encoded * (color.w * edge_second), color.w * edge_second);
#endif
}

#endif  // SRC_GAMES_MGSV_WATER_RIVER_HLSLI_
