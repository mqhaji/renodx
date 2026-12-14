// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_RIVER_HLSLI_
#define SRC_GAMES_MGSV_WATER_RIVER_HLSLI_

// The game's river shader family: rivers, ponds and puddles (the model), the
// two-layer river, its overlay and a helicopter's downwash on water. One source
// with switches, as the game builds the variants that read normal maps with x in
// alpha and y in green (Hnm). The math is the game's, step for step; each
// function is one node of the game's shader. A wrapper sets RIVER_KIND, and
// RIVER_RIPPLE for the variants that bend the normal by the ripple image.
//
// The scene copy (t3) holds what the game encoded for display; the cubic decode
// below is the game's, written for 8-bit values.
//
// Water on Enhanced decodes the scene copy exactly, reads the fog volume as the
// other ports do, and takes the sun's or moon's light and the ambient light as
// surfaces get them. The rivers also refract the scene by Snell's law, fade the
// bed with depth as water does, and reflect the scene with Fresnel's equations
// for water: they trace mirror rays through the frame's depth pyramid. The
// screen supplies less of a reflection toward its edges, and a ray it cannot
// answer asks the panorama, which keeps what the screen showed earlier
// (panorama.hlsli). Failing that, the ray takes the sky environment map where
// the game's cube shows sky and the cube relit elsewhere. The overlay and the
// downwash keep the game's body and reflection.

#include "../atmosphere/clouds/cloud_shadow.hlsli"
#include "../rendering/motion.hlsli"
#include "../shared.h"
#include "../sky/atmosphere.hlsli"
#include "./panorama.hlsli"
#include "./water_common.hlsli"

#define RIVER_MODEL     0
#define RIVER_TWO_LAYER 1
#define RIVER_OVERLAY   2
#define RIVER_DOWNWASH  3

#ifndef RIVER_RIPPLE
#define RIVER_RIPPLE 0
#endif

// The overlay takes its second layer's color from t0.
Texture2D<float4> base_texture : register(t0);
Texture2D<float4> normal_texture : register(t1);
TextureCube<float4> cube_texture : register(t2);
Texture2D<float4> scene_copy : register(t3);
#if RIVER_KIND == RIVER_MODEL
Texture2D<float4> ripple_texture : register(t4);
#else
Texture2D<float4> second_base_texture : register(t4);
Texture2D<float4> mask_texture : register(t5);
// The ripple image; the downwash's color.
Texture2D<float4> ripple_texture : register(t6);
#endif

// The game's cubic fit of the sRGB decode (GammaDecodeIshiyama).
float3 DecodeIshiyama(float3 srgb) {
  return 0.0159964 * srgb + 0.668276 * srgb * srgb + 0.317465 * srgb * srgb * srgb;
}

// An iridescent tint from the normal, for oil on the water. The game's
// fractional part is x - floor(x).
float3 OilColor(float3 normal) {
  const float3 phase = abs(float3(normal.x * 31.0f + normal.z * 7.0f, normal.x * 22.0f + normal.z * 19.0f, normal.x * 10.0f + normal.z * 24.0f));
  return phase - floor(phase);
}

// NCalcLocalNormal: two scrolling taps of the normal map, the second at 0.97 of
// its scale.
float3 CalcLocalNormal(float2 uv, float4 offset_uv, float scale0, float scale1) {
  const float3 normal0 = DecodeHnmNormal(normal_texture.Sample(g_samplerLinear_Wrap, uv * scale0 + offset_uv.xy));
  const float3 normal1 = DecodeHnmNormal(normal_texture.Sample(g_samplerLinear_Wrap, uv * scale1 * 0.97f + offset_uv.zw));
  return normalize(normal0 + normal1);
}

#if RIVER_RIPPLE
// NAddRippleNormal: the slope of the screen-space ripple image, turned to the
// camera's heading and added to the normal's xz.
float3 AddRippleNormal(float3 normal, float2 pixel) {
  const float2 one_dot_shift = g_psMaterial.m_materials[2].zw;
  const float ripple_power = g_psMaterial.m_materials[2].y;
  const float2 screen_uv = pixel / g_psSystem.m_renderInfo.xy;
  const float center = ripple_texture.Sample(g_samplerLinear_Wrap, screen_uv).x;
  const float right = ripple_texture.Sample(g_samplerLinear_Wrap, screen_uv + float2(one_dot_shift.x, 0.0f)).x;
  const float bottom = ripple_texture.Sample(g_samplerLinear_Wrap, screen_uv + float2(0.0f, one_dot_shift.y)).x;
  float3 ripple_local;
  ripple_local.x = center - right;
  ripple_local.z = center - bottom;
  ripple_local.y = 2.0 - max(abs(ripple_local.x), abs(ripple_local.z));
  ripple_local = normalize(ripple_local);

  float3 camera_x = g_psScene.m_view[0].xyz;
  const float3 camera_y = float3(0, 1, 0);
  const float3 camera_z = normalize(cross(camera_y, camera_x));
  camera_x = cross(camera_z, camera_y);
  const float2 ripple_xz = float2(dot(camera_x, ripple_local), dot(camera_z, ripple_local));

  normal.xz += ripple_power * ripple_xz;
  return normalize(normal);
}
#endif

// NDistanceShadowCorrection: the sun's shadow faded out from 30 units and by the
// material's shadow rate.
float SunShadow(float4 shadow_position, float view_z, float shadow_rate) {
  const float shadow = CascadeShadow(shadow_position, view_z);
  const float correction = saturate((view_z - 30.0f) / 40.0f + (1.0 - shadow_rate));
  return shadow * (1.0 - correction) + correction;
}

// NCalcDistortion: the scene copy behind the surface, mirrored at the screen's
// edges. The game shifts the position by the normal.
float3 Refraction(float2 screen_uv) {
  const float2 uv_scale = float2(g_psSystem.m_renderInfo.x / g_psSystem.m_renderBuffer.x, g_psSystem.m_renderInfo.y / g_psSystem.m_renderBuffer.y);
  const float repeat_start_u = 0.995 * uv_scale.x;
  const float repeat_start_v = 0.995 * uv_scale.y;
  screen_uv.x = (screen_uv.x >= repeat_start_u) ? (repeat_start_u - fmod(screen_uv.x, repeat_start_u)) : screen_uv.x;
  screen_uv.y = (screen_uv.y >= repeat_start_v) ? (repeat_start_v - fmod(screen_uv.y, repeat_start_v)) : screen_uv.y;
  screen_uv.x = (screen_uv.x <= 0.0) ? abs(screen_uv.x) : screen_uv.x;
  screen_uv.y = (screen_uv.y <= 0.0) ? abs(screen_uv.y) : screen_uv.y;
  const float3 scene = scene_copy.Sample(g_samplerLinear_Wrap, screen_uv).xyz;
  // The copy is float under the mod, and the cubic reads it too bright above 1.
  return CUSTOM_MGSV_ENHANCED_WATER ? renodx::color::srgb::Decode(max(0.0, scene)) : DecodeIshiyama(scene);
}

// NCalcCubeMap: the authored cube along the mirror direction, with Schlick's
// Fresnel from a base of 0.05.
float3 CubeReflection(float3 normal, float3 eye_direction, float3 sun_color, float3 weather_color, out float fresnel) {
  const float n_dot_v = saturate(dot(-eye_direction, normal));
  fresnel = 0.05 + 0.95 * pow(1.0 - n_dot_v, 5.0);
  float3 color = DecodeIshiyama(cube_texture.Sample(g_samplerLinear_Wrap, reflect(eye_direction, normal)).xyz);
#if RIVER_KIND == RIVER_MODEL
  // Above 1.1 the material's cube intensity replaces the exposure and sun tint.
  const float cube_intensity = g_psMaterial.m_materials[3].z;
  if (1.1 < cube_intensity) {
    color *= cube_intensity;
  } else
#endif
  {
    color *= max(0.45f, saturate(1.0f / (g_psScene.m_exposure.z * 10000.0f)));
    // The exposed sun color pulled toward its blue channel.
    sun_color.r += (sun_color.b - sun_color.r) * 0.6;
    sun_color.g += (sun_color.b - sun_color.g) * 0.8;
    sun_color = max(sun_color, float3(0.2, 0.2, 0.3));
    color *= saturate(sun_color);
    color *= weather_color;
#if RIVER_KIND == RIVER_MODEL
    color += color * OilColor(normal) * g_psMaterial.m_materials[3].w;
#endif
  }
  return color;
}

// NCalcLighting: the sun's diffuse and specular light. The specular term uses
// the normal with its slope made four times steeper.
void SunLight(float3 normal, float3 light_direction, float3 light_color, float3 eye_direction, float shadow, out float3 diffuse, out float3 specular) {
  float n_dot_l = saturate(dot(normal, light_direction));
  float fresnel = 0.3 + 0.7 * pow(1.0 - n_dot_l, 5.0);
  diffuse = light_color * n_dot_l * shadow * (1.0 - fresnel);

  normal = normalize(float3(normal.x * 4.0, normal.y, normal.z * 4.0));
  n_dot_l = saturate(dot(normal, light_direction));
  fresnel = 0.3 + 0.7 * pow(1.0 - n_dot_l, 5.0);
  const float3 half_vector = normalize(-eye_direction + light_direction);
  const float n_dot_h = max(0.0, dot(normal, half_vector));
  specular = light_color * pow(n_dot_h, 512.0) * shadow * fresnel;
}

// CalculateVolumeFog: the fog over the surface's color.
float4 VolumeFog(float4 color, float4 fog) {
  // A negative base color y marks an additive draw, which the fog only fades.
  const float additive = (g_psObject.m_localParam[3].y < 0.0f) ? (1.0f) : (0.0f);
  const float fog_alpha = 1.0 - additive * (1.0 - fog.a);
  color.rgb = lerp(color.rgb * fog.a + fog.xyz, color.rgb, additive);
  color.a = color.a * fog_alpha;
  return color;
}

#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
// Water's depth pyramid (water.hpp): each cell's nearest raw depth in red and
// farthest in green, its first mip one level above the scene depth. Without
// it the trace steps from pixel to pixel.
Texture2D<float2> depth_pyramid : register(t16);

float2 DepthTraceCell(int2 cell, int level) {
  if (level == 0) return depth_texture.Load(int3(cell, 0)).xx;
  return depth_pyramid.Load(int3(cell, level - 1));
}

#include "../rendering/depth_trace.hlsli"

// The step budget and surface slab of the mod's other reflections
// (lighting/reflections).
static const uint WATER_TRACE_STEPS = 96u;
static const float WATER_SURFACE_THICKNESS = 0.05;
// How far from a covered far end, in screen heights, the scene beside the
// cover stands in for it, and the steps a ray takes over the screen when it
// looks for what it met out of sight.
static const float WATER_STRETCH_REACH = 0.5;
static const uint WATER_STRETCH_STEPS = 16u;
// The screen supplies less of a reflection the nearer its hit is to the
// screen's edge, over this share of the screen's height. What comes on
// screen so fades into the reflections, and nothing is guessed past the edge:
// a guess there changes with every turn of the camera.
static const float WATER_EDGE_FADE = 0.1;
// The drawn sun and moon are not reflected: the sun's specular light is their
// reflection, with the disc on screen or off. Sky on screen within this angle
// of the light, in radians, and less so up to twice it, gives way to the sky
// environment map's sky, which has no disc, by how far it is past this many
// times the map's. The sky draws the discs at the atmosphere's sun, 1.5 to
// 1.8 degrees above the light where measured, and the moon's is 2 across.
static const float WATER_DISC_REACH = 0.07;
static const float WATER_DISC_LEVEL = 4.0;

// The pixel nearest to one whose surface covers a ray's far end that shows
// the scene behind that cover: a surface at least a tenth and half a meter
// farther, or the sky. Up the pyramid until a cell holds one, then down to
// the nearest such pixel in it. inverse_cover: the cover's reciprocal depth.
bool SceneBehindCover(int2 pixel, float inverse_cover, DepthTraceRay ray, out int2 found) {
  found = pixel;
  const float limit = ray.depth_offset + ray.depth_scale * inverse_cover / (1.1 + 0.5 * inverse_cover);
  int level = 0;
  int2 cell = pixel;
  bool open = false;
  [loop]
  while (!open && level < ray.maximum_level) {
    ++level;
    cell = min(pixel >> level, max(ray.grid >> level, 1) - 1);
    open = DepthTraceCell(cell, level).y < limit;
  }
  if (!open) return false;
  [loop]
  while (level > 0) {
    --level;
    // A cell's children, with the trailing one of an odd size.
    const int2 size = max(ray.grid >> level, 1);
    const int2 parent_size = max(ray.grid >> (level + 1), 1);
    int2 best = cell << 1;
    float best_distance = 1e30;
    [unroll]
    for (int index = 0; index < 9; ++index) {
      const int2 child = (cell << 1) + int2(index % 3, index / 3);
      const float2 offset = (float2(child) + 0.5) * float(1 << level) - (float2(pixel) + 0.5);
      if (all(child < size) && all(min(child >> 1, parent_size - 1) == cell) && DepthTraceCell(child, level).y < limit && dot(offset, offset) < best_distance) {
        best = child;
        best_distance = dot(offset, offset);
      }
    }
    cell = best;
  }
  found = cell;
  return true;
}

// Where the cube shows sky (river_cube_sky.cs_5_0.hlsl): the share in alpha,
// the cube's color there times that share. Its last level holds each face's
// mean. Bound with the sky environment map.
TextureCube<float4> cube_sky : register(t20);
static const float CUBE_SKY_LAST_LEVEL = 6.0;

// While temporal reconstruction runs (water.hpp): the engine's latest scroll
// steps (their count, then each step's offsets and change, newest first) and
// the surface record (water/surface_record.hpp), which comes after the
// shader's two outputs.
Buffer<float4> flow_steps : register(t21);
RWTexture2D<float4> surface_record : register(u2);

// How far the engine moved a draw's scroll offsets this frame: the change of
// the step that left them.
float4 ScrollChange(float4 offsets) {
  const uint step_count = uint(flow_steps.Load(0).x);
  float4 change = 0.0;
  [loop]
  for (uint index = 0u; index < step_count; ++index) {
    if (all(flow_steps.Load(1u + 2u * index) == offsets)) {
      change = flow_steps.Load(2u + 2u * index);
      break;
    }
  }
  return change;
}
// The panorama (panorama.hlsli), and the steps a ray takes through it, from
// this far off the surface.
Texture2D<float4> panorama : register(t22);
static const uint PANORAMA_STEPS = 24u;
static const float PANORAMA_FIRST = 0.25;
static const float3 CUBE_FACES[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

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
// The river cubes are captures of clear days with a high sun. The game's sun
// times its height over its ambient light on an upward surface then, and the
// physical sky's change of that ambient light (measured at 12:00 clear in
// Afghanistan, the sun 49 degrees high).
static const float3 CAPTURE_SUN_OVER_AMBIENT = float3(6.37, 3.28, 1.41);
static const float3 CAPTURE_SKY_CHANGE = float3(0.569, 0.641, 0.770);
// The widest a reflected point's footprint spreads, in screen heights, and four
// taps across a footprint of radius 1 on a rotated grid.
static const float WATER_MAX_FOOTPRINT = 0.03;
static const float2 FOOTPRINT_TAPS[4] = { float2(0.25, 0.75), float2(-0.75, 0.25), float2(-0.25, -0.75), float2(0.75, -0.25) };

// Fresnel's equations for water in Schlick's form.
float WaterFresnel(float cosine) {
  return 0.02 + 0.98 * pow(1.0 - cosine, 5.0);
}

// The sun's light on a bed point over what a level surface would send there,
// approximately: how much the refracted light's footprint shrinks or grows on
// its way down (Wallace 2016), from four taps of the ripples' slope around
// the surface point a level surface would send the light from. The taps are
// the ripples' reach over WATER_CAUSTIC_FOLD apart and read the normals at
// the level of that spacing, so the pattern widens with depth and fades where
// a pixel covers it. In the surface's tangent frame: light is the direction
// to the sun, bed the bed point from the pixel's surface point, uv_per_unit
// the uv's change along the plane's axes.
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
    changes[axis] = mul(axes, normal_texture.SampleLevel(g_samplerLinear_Wrap, (middle_uv + half_step_uv) * uv_scale.x + offset_uv.xy, level).ag
                                  + normal_texture.SampleLevel(g_samplerLinear_Wrap, (middle_uv + half_step_uv) * uv_scale.y * 0.97f + offset_uv.zw, level).ag
                                  - normal_texture.SampleLevel(g_samplerLinear_Wrap, (middle_uv - half_step_uv) * uv_scale.x + offset_uv.xy, level).ag
                                  - normal_texture.SampleLevel(g_samplerLinear_Wrap, (middle_uv - half_step_uv) * uv_scale.y * 0.97f + offset_uv.zw, level).ag)
                    * travel / spacing;
  }
  // The footprint's area after over before. Where it folds to nothing the
  // light is finite all the same: WATER_CAUSTIC_SOFTNESS stands for the
  // ripples under the spacing, and the last term for the mean that leaves
  // above 1 (fitted to the Africa puddle's map).
  const float area = (1.0 - changes[0].x) * (1.0 - changes[1].y) - changes[0].y * changes[1].x;
  return sqrt((1.0 + WATER_CAUSTIC_SOFTNESS * WATER_CAUSTIC_SOFTNESS) / (area * area + WATER_CAUSTIC_SOFTNESS * WATER_CAUSTIC_SOFTNESS)) / (1.0 + 0.05 * fold * fold);
}

// At a fraction of a ray's segment, over the screen's nearest pixel: how far
// the ray is in front of that pixel's surface, in reciprocal depth, and
// whether it has entered the surface. A ray behind a surface entered it if
// the surface is no nearer than the ray was when last in front of one (seen);
// a nearer one only hides the ray. The sky is no surface.
bool EntersSurface(DepthTraceRay ray, float fraction, float seen, out float gap) {
  const float2 pixel = clamp(lerp(ray.start, ray.end, fraction), 0.5, ray.size - 0.5);
  const float raw_depth = depth_texture.Load(int3(int2(pixel), 0)).x;
  const float surface_inverse_z = (raw_depth - ray.depth_offset) / ray.depth_scale;
  gap = lerp(ray.inverse_start, ray.inverse_end, fraction) - surface_inverse_z;
  return !(gap > 0.0) && raw_depth > 0.0 && surface_inverse_z <= seen;
}

// Marches a ray in equal steps from its start to a fraction of its segment
// and returns whether it enters a surface, and at which fraction. A step that
// finds the ray out of sight is halved back to where the ray went out of
// sight, so that seen is its depth there and not a step earlier, where what
// now hides it would pass for a surface it entered. A surface entered out of
// sight is halved back to where it first shows. in_sight: whether the ray
// ends in sight.
bool MarchToSurface(DepthTraceRay ray, float to, uint steps, out bool in_sight, out float entry) {
  entry = 0.0;
  in_sight = false;
  float seen = ray.inverse_start;
  const float step_length = to / float(steps);
  [loop]
  for (uint step = 0u; step <= steps; ++step) {
    entry = float(step) * step_length;
    float gap;
    bool entered = EntersSurface(ray, entry, seen, gap);
    const bool in_sight_here = gap > 0.0;
    if (!in_sight_here && step > 0u) {
      float low = entry - step_length;
      float high = entry;
      if (in_sight) {
        [unroll]
        for (uint halving = 0u; halving < 4u; ++halving) {
          const float middle = 0.5 * (low + high);
          EntersSurface(ray, middle, seen, gap);
          if (gap > 0.0) {
            low = middle;
          } else {
            high = middle;
          }
        }
        seen = lerp(ray.inverse_start, ray.inverse_end, low);
        if (EntersSurface(ray, high, seen, gap)) {
          entry = high;
          return true;
        }
        low = high;
        high = entry;
        entered = EntersSurface(ray, entry, seen, gap);
      }
      if (entered) {
        [unroll]
        for (uint halving = 0u; halving < 4u; ++halving) {
          const float middle = 0.5 * (low + high);
          if (EntersSurface(ray, middle, seen, gap)) {
            high = middle;
          } else {
            low = middle;
          }
        }
        entry = high;
        return true;
      }
    } else if (entered) {
      return true;
    }
    if (in_sight_here) seen = lerp(ray.inverse_start, ray.inverse_end, entry);
    in_sight = in_sight_here;
  }
  return false;
}

// Where a mirror ray from the surface, in view space, meets the scene on
// screen, from this frame's depth, and the share of the reflection the screen
// supplies there. blocked: the ray ends behind a surface it did not meet.
// stretched: hit is a stand-in, for a surface the ray entered out of sight or
// for the scene behind what covers the ray's far end.
float TraceMirror(float3 origin, float3 direction, int2 receiver, out float2 hit, out bool blocked, out bool stretched) {
  hit = 0.0;
  blocked = false;
  stretched = false;
  const float4 start_clip = mul(float4(origin, 1.0), g_psScene.m_projection);
  const float4 direction_clip = mul(float4(direction, 0.0), g_psScene.m_projection);
  // A ray toward the camera stops short of the near plane.
  const float near_depth = g_psScene.m_projectionParam.z / (1.0 - g_psScene.m_projectionParam.w);
  float ray_length = 1e5;
  if (direction_clip.w < 0.0) ray_length = min(ray_length, (start_clip.w - near_depth * 1.01) / -direction_clip.w);
  if (!(ray_length > 0.0)) return 0.0;
  const float4 end_clip = start_clip + direction_clip * ray_length;
  uint2 grid;
  depth_texture.GetDimensions(grid.x, grid.y);
  uint2 pyramid_size;
  uint pyramid_levels;
  depth_pyramid.GetDimensions(0u, pyramid_size.x, pyramid_size.y, pyramid_levels);
  DepthTraceRay ray;
  ray.size = g_psSystem.m_renderInfo.xy;
  ray.start = (start_clip.xy / start_clip.w * float2(0.5, -0.5) + 0.5) * ray.size;
  ray.end = (end_clip.xy / end_clip.w * float2(0.5, -0.5) + 0.5) * ray.size;
  ray.inverse_start = 1.0 / start_clip.w;
  ray.inverse_end = 1.0 / end_clip.w;
  ray.grid = int2(grid);
  ray.maximum_level = all(pyramid_size == max(grid >> 1u, 1u)) ? int(pyramid_levels) : 0;
  ray.maximum_steps = WATER_TRACE_STEPS;
  ray.depth_scale = g_psScene.m_projectionParam.z;
  ray.depth_offset = g_psScene.m_projectionParam.w;
  ray.thickness = WATER_SURFACE_THICKNESS;
  ray.footprint = 1.0 + 2.0 / (ray.size.y * abs(g_psScene.m_projection[1][1]));
  ray.receiver = receiver;
  DepthTraceResult result;
  if (TraceDepth(ray, result)) {
    hit = result.position;
    return 1.0;
  }
  blocked = result.behind;
  // A ray that comes toward the camera cannot enter a surface from in front.
  if (!(result.last > 0.0) || ray.inverse_end >= ray.inverse_start) return 0.0;
  // A ray that ended behind a surface, or whose march ran out of steps, which
  // happens along the outline of something it runs behind: the screen does
  // not show what such a ray meets. It marches again in coarse steps, and a
  // surface it got behind while out of sight stands in where it first shows.
  if (blocked || (result.last - result.current) * length(ray.end - ray.start) >= 1.0) {
    bool in_sight;
    float entry;
    if (MarchToSurface(ray, result.last, WATER_STRETCH_STEPS, in_sight, entry)) {
      hit = clamp(lerp(ray.start, ray.end, entry), 0.5, ray.size - 0.5);
      blocked = false;
      stretched = true;
      return 1.0;
    }
    blocked = !in_sight;
  }
  if (result.last >= 1.0) {
    // A ray that stays on screen to its end, far past the scene, sees the
    // drawn sky.
    const int2 end_pixel = min(int2(ray.end), int2(ray.size) - 1);
    const float end_depth = depth_texture.Load(int3(end_pixel, 0)).x;
    if (!(end_depth > 0.0)) {
      hit = ray.end;
      blocked = false;
      return 1.0;
    }
    // Something nearer covers the far end. So far out the ray runs along the
    // camera's line through that pixel, so it sees what the cover hides
    // there: the scene around the cover is taken to go on behind it, trusted
    // less the farther away its nearest pixel is.
    int2 behind_cover;
    if (!SceneBehindCover(end_pixel, (end_depth - ray.depth_offset) / ray.depth_scale, ray, behind_cover)) return 0.0;
    hit = float2(behind_cover) + 0.5;
    blocked = false;
    stretched = true;
    return 1.0 - smoothstep(0.0, WATER_STRETCH_REACH * ray.size.y, length(hit - ray.end));
  }
  // A ray that leaves the screen: the screen holds nothing past its edges.
  return 0.0;
}
#endif

#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
// A pixel shader that writes an unordered-access view runs before the depth
// test unless the test is forced first; the record must hold only water that
// passed it. The rivers write no depth and discard nothing.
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
  const float3 normal = AddRippleNormal(world_normal, pixel);
#else
  const float3 normal = world_normal;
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

  const float shadow = SunShadow(shadow_position, base_position.z, shadow_rate);

  // The scene's depth at the pixel: the G-buffer depth in x and the depth the
  // soft edge reads in y.
  const float2 screen_uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psSystem.m_renderBuffer.zw;
  const float2 scene_depth = depth_texture.Sample(g_samplerPoint_Clamp, screen_uv).xy;
  const float scene_z = g_psScene.m_projectionParam.z / (scene_depth.x - g_psScene.m_projectionParam.w);
  const float scene_z_second = g_psScene.m_projectionParam.z / (scene_depth.y - g_psScene.m_projectionParam.w);

#if RIVER_KIND != RIVER_OVERLAY
  // How far the body lets the scene through: none at the edge, the material's
  // transparency beyond 1 / transparency_depth_scale.
  const float transparency_blend = saturate((scene_z - base_position.z) * transparency_depth_scale);
  const float3 refraction = Refraction(screen_uv + normal.xz * distortion_power);
#endif

  const float3 sun_direction = g_psObject.m_localParam[0].xyz;
  const float3 sun_color = g_psObject.m_localParam[1].xyz * g_psScene.m_exposure.z;
  const float3 eye_direction = normalize(world_position.xyz - g_psScene.m_eyepos.xyz);
  // On Enhanced the sun's or moon's light is what surfaces get: the share of
  // its beam that the sky leaves (engine/sky_state.hpp), under the clouds'
  // shadow. With Global Illumination on Enhanced the ambient light follows the
  // physical sky as on surfaces; the first level texel is the game's sky light
  // over the map's.
  float3 sun_light = sun_color;
  float3 sky_change = 1.0;
  bool ambient_follows_sky = false;
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    sun_light *= CUSTOM_MGSV_SUN_BEAM_SHARE * CloudShadowWorld(cloud_shadow_map, g_samplerLinear_Wrap, g_psScene.m_eyepos.xyz, world_position - g_psScene.m_eyepos.xyz, sun_direction);
    const float4 game_over_map = sky_level.Load(int3(0, 0, 0));
    ambient_follows_sky = CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING && game_over_map.a > 0.5;
    // At most 16 times, for a channel the game's sky leaves dark.
    if (ambient_follows_sky) sky_change = 1.0 / max(game_over_map.rgb, 1.0 / 16.0);
  }
  float fresnel;
  const float3 cube = CubeReflection(normal, eye_direction, sun_color, weather_color, fresnel);
  float3 diffuse;
  float3 specular;
  SunLight(normal, sun_direction, sun_light, eye_direction, shadow, diffuse, specular);
  // The hemisphere ambient light.
  float3 ambient = (g_psLight.m_lightParams[0].xyz * dot(normal, float3(0, 1, 0)) + g_psLight.m_lightParams[1].xyz) * g_psScene.m_exposure.z * sky_change;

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
  float3 body = lerp(albedo.xyz * (diffuse * shadow_factor + ambient), refraction, body_transparency);
#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
  const float3 oil = OilColor(normal);
  body += body * oil * oil_intensity * 0.2;
#endif
  float4 color;
#if RIVER_KIND == RIVER_MODEL || RIVER_KIND == RIVER_TWO_LAYER
  if (CUSTOM_MGSV_ENHANCED_WATER) {
    const float reflectance = WaterFresnel(saturate(dot(-eye_direction, normal)));
    const float3 surface_normal = normalize(tangent_to_world[2]);

    // The bed by Snell's law at the ripples' normal: the bed taken as level at
    // the depth under the pixel, then at the depth where the refracted ray
    // first lands, or at the depth already found where it lands off the
    // screen. Something there in front of the surface stands in the water, and
    // the scene behind the pixel stands in for the bed.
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
      bed_z = all(bed_pixel >= 0.0) && all(bed_pixel < g_psSystem.m_renderInfo.xy)
                  ? g_psScene.m_projectionParam.z / (depth_texture.Load(int3(int2(bed_pixel), 0)).x - g_psScene.m_projectionParam.w)
                  : landing_clip.w;
      bed = landing_point * (bed_z / landing_clip.w);
    }
    float2 bed_uv = bed_pixel * g_psSystem.m_renderBuffer.zw;
    if (bed_z < base_position.z) {
      bed_uv = screen_uv;
      bed = bed_behind_pixel;
    }

    // The water body (Lee, Carder, Mobley, Steward and Patch 1998): the bed's
    // share falls as exp(-kappa x path) along the refracted ways down to it and
    // back, and the column reflects the authored base color, taken as deep
    // water's, of the light that enters. The two-layer river's second layer is
    // foam, a coat on the surface (below), over the first layer's water.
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
    const float sun_cosine = saturate(dot(sun_direction, surface_normal));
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
    const float sun_entering = saturate(dot(normal, sun_direction));
    const float3 entering = sun_light * (sun_entering * shadow * (1.0 - WaterFresnel(sun_entering))) + 0.934 * ambient;
    const float3 body_oil = 1.0 + oil * oil_intensity * 0.2;
    const float3 column = (1.0 - reflectance) * deep_color * entering * (1.0 - bed_share) * body_oil;
    // The scene copy holds the bed under the fog in front of it. Without the
    // fog's in-scattering it keeps the fog's loss, and the surface's fog adds
    // the in-scattering once.
    const float4 fog = FogAt(pixel, base_position.z, CUSTOM_MGSV_ENHANCED_WATER);
    // Caustics: the ripples focus the sun's share of the bed's light, taken
    // as an upward surface's under the sun's shadow at the pixel. The bed
    // point and the uv's change along the tangent plane come from the screen's
    // derivatives of the view position, which stay precise far from the
    // world's origin.
    const float2 uv_dx = ddx(uv);
    const float2 uv_dy = ddy(uv);
    const float3 upward_ambient = (g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz) * g_psScene.m_exposure.z * sky_change;
    const float3 tangent = normalize(tangent_to_world[0]);
    const float3 bitangent = normalize(tangent_to_world[1]);
    const float2x3 plane = float2x3(mul(float4(tangent, 0.0), g_psScene.m_view).xyz, mul(float4(bitangent, 0.0), g_psScene.m_view).xyz);
    const float2 plane_dx = mul(plane, ddx(view_position.xyz));
    const float2 plane_dy = mul(plane, ddy(view_position.xyz));
    const float pixel_area = plane_dx.x * plane_dy.y - plane_dy.x * plane_dx.y;
    const float bed_shadow = CascadeShadow(shadow_position, base_position.z);
    const float3 light = float3(dot(sun_direction, tangent), dot(sun_direction, bitangent), dot(sun_direction, surface_normal));
    const float3 bed_sun = sun_light * (saturate(sun_direction.y) * bed_shadow);
    // The share of the bed's light the caustics change, skipped where what
    // shows of it through the surface, the water and the foam is under a
    // hundredth.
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
    const float3 seen_bed = (1.0 - reflectance) * WATER_SUBMERGED_BED * bed_share * caustic * max(Refraction(bed_uv) - fog.rgb, 0.0) * body_oil;

    // Specular antialiasing (Tokuyoshi and Kaplanyan 2019): how far the
    // ripples' normal turns across the pixel widens the reflection's lobe, in
    // radians.
    const float3 normal_dx = ddx(normal);
    const float3 normal_dy = ddy(normal);
    const float lobe = sqrt(min(0.5 * (dot(normal_dx, normal_dx) + dot(normal_dy, normal_dy)), 0.18));

    // The mirror ray, kept above the surface's plane: a ray the ripples turn
    // below it would meet the bed in the trace and the ground in the cube.
    float3 mirror = reflect(eye_direction, normal);
    mirror = normalize(mirror + surface_normal * max(0.0, 0.02 - dot(mirror, surface_normal)));

    // Rays that miss the scene: the sky environment map where the cube shows
    // sky, and the rest of the cube relit. Without Sky on Enhanced, or with a
    // cube that shows no sky, the game's cube with its brightness rule.
    float4 cube_sky_mean = 0.0;
    [unroll]
    for (int face = 0; face < 6; ++face) {
      cube_sky_mean += cube_sky.SampleLevel(g_samplerLinear_Wrap, CUBE_FACES[face], CUBE_SKY_LAST_LEVEL) / 6.0;
    }
    const float sky = cube_sky.Sample(g_samplerLinear_Wrap, mirror).a;
    // The map has about 72 texels per radian.
    const float sky_level_of_detail = log2(max(max(length(ddx(mirror)), length(ddy(mirror))), lobe) * 72.0);
    const float3 open_sky = sky_environment.SampleLevel(g_samplerLinear_Clamp, SkyEnvironmentUv(mirror), clamp(sky_level_of_detail, 0.0, 8.0)).rgb;
    // The cube's surroundings were lit by the capture's sun and sky, and its
    // own sky gives the sky's part: they take the live light on an upward
    // surface over the capture's.
    const float3 capture_light = 1.0 + CAPTURE_SUN_OVER_AMBIENT / (ambient_follows_sky ? CAPTURE_SKY_CHANGE : float3(1.0, 1.0, 1.0));
    const float3 surroundings = DecodeIshiyama(cube_texture.Sample(g_samplerLinear_Wrap, mirror).xyz) * (upward_ambient + sun_light * saturate(sun_direction.y))
                                * cube_sky_mean.a / (max(cube_sky_mean.rgb, 1e-4) * capture_light);
    const float3 miss = (cube_sky_mean.a > 0.0) ? sky * open_sky + (1.0 - sky) * surroundings : cube * shadow_factor * reflection_rate;

    float hit_weight = 0.0;
    float3 hit_light = 0.0;
    bool blocked = false;
    bool stretched = false;
    float2 hit = 0.0;
    if (albedo.w * edge > 0.0) {
      hit_weight = TraceMirror(view_position.xyz, mul(float4(mirror, 0.0), g_psScene.m_view).xyz, int2(position.xy), hit, blocked, stretched);
    }
    const float2 from_edge = min(hit, g_psSystem.m_renderInfo.xy - hit);
    float screen_weight = hit_weight * smoothstep(0.0, WATER_EDGE_FADE * g_psSystem.m_renderInfo.y, min(from_edge.x, from_edge.y));
    // Where the screen has no answer, or only a part of one or a stand-in,
    // the panorama may hold what the ray meets, from when the screen showed
    // it.
    bool remembered = false;
    bool open = false;
    float3 panorama_light = 0.0;
    if (albedo.w * edge > 0.0 && (stretched || screen_weight < 1.0 || CUSTOM_MGSV_WATER_DEBUG_VIEW >= 1.5)) {
      const float3 origin = world_position - g_psScene.m_eyepos.xyz;
      int2 met;
      float travel;
      const int found = MarchPanorama(panorama, origin, mirror, PANORAMA_FIRST, PANORAMA_STEPS, met, travel);
      remembered = found == PANORAMA_SURFACE;
      // Only the sky environment map can stand for the open sky.
      open = found == PANORAMA_OPEN && cube_sky_mean.a > 0.0;
      if (remembered || open) {
        // A stand-in gives way to it.
        if (stretched) screen_weight = 0.0;
        blocked = false;
        stretched = false;
      }
      if (remembered) {
        uint size, height;
        panorama.GetDimensions(size, height);
        const float3 meeting = origin + travel * mirror;
        const float met_distance = panorama.Load(int3(met, 0)).a;
        // The lobe's footprint as the camera sees it, in texels, of which a
        // radian holds size / 3.54; at least most of a texel, so that the taps
        // smooth the texels' steps. Taps on another surface do not count.
        const float footprint = clamp(lobe * travel / length(meeting) * float(size) / 3.54, 0.75, 8.0);
        float4 sum = 0.0;
        [unroll]
        for (int tap = 0; tap < 4; ++tap) {
          const float4 held = panorama.Load(int3(clamp(int2(SkyEnvironmentUv(meeting) * float(size) + footprint * FOOTPRINT_TAPS[tap]), 0, int(size) - 1), 0));
          if (abs(held.a - met_distance) <= 0.2 * met_distance + 0.5) sum += float4(held.rgb, 1.0);
        }
        panorama_light = (sum.a > 0.0 ? sum.rgb / sum.a : panorama.Load(int3(met, 0)).rgb) * PanoramaLight();
      }
    }
    if (screen_weight > 0.0) {
      // The lobe's footprint: its spread over the ray's length on screen, read
      // as whole pixels, since a filtered read would mix in the background
      // across a silhouette. A stand-in's footprint widens as it is trusted
      // less, so its detail does not streak.
      const float max_footprint = WATER_MAX_FOOTPRINT * g_psSystem.m_renderInfo.y;
      const float footprint = min(lobe * length(hit - position.xy) + (stretched ? (1.0 - hit_weight) * max_footprint : 0.0), max_footprint);
      const float3 light_view = mul(float4(sun_direction, 0.0), g_psScene.m_view).xyz;
      // The map's sky as the scene copy would show it, under the fog.
      const float3 sky_seen = max(open_sky + fog.rgb, 1e-6);
      [unroll]
      for (int tap = 0; tap < 4; ++tap) {
        const int3 tap_pixel = int3(clamp(int2(hit + footprint * FOOTPRINT_TAPS[tap]), 0, int2(g_psSystem.m_renderInfo.xy) - 1), 0);
        float3 tap_light = renodx::color::srgb::Decode(max(0.0, scene_copy.Load(tap_pixel).xyz));
        if (cube_sky_mean.a > 0.0 && !(depth_texture.Load(tap_pixel).x > 0.0)) {
          // The disc (WATER_DISC_REACH), by the tap's direction in view space.
          const float2 tap_clip = (float2(tap_pixel.xy) + 0.5) / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
          const float3 tap_view = normalize(float3(tap_clip / float2(g_psScene.m_projection[0][0], g_psScene.m_projection[1][1]), 1.0 / g_psScene.m_projection[2][3]));
          const float near_light = 1.0 - smoothstep(WATER_DISC_REACH, 2.0 * WATER_DISC_REACH, length(tap_view - light_view));
          tap_light = lerp(tap_light, sky_seen, near_light * saturate(tap_light / (WATER_DISC_LEVEL * sky_seen) - 1.0));
        }
        hit_light += 0.25 * tap_light;
      }
    }
    // The panorama fills what the screen does not supply.
    const float panorama_share = remembered ? 1.0 - screen_weight : 0.0;
    hit_light = lerp(hit_light, panorama_light, panorama_share);
    hit_weight = remembered ? 1.0 : screen_weight;
    // The misses stand in where no ray met the scene, also for a ray that
    // ended behind a surface: what it met there is unknown, and no light at
    // all would leave a dark patch. Where the panorama shows the ray ends in
    // the sky, the sky environment map alone.
    float3 reflection = specular + reflectance * (open ? open_sky : miss) * (1.0 - hit_weight);
    float3 hit_reflection = reflectance * hit_weight * max(hit_light - fog.rgb, 0.0);
    reflection += reflection * oil * oil_intensity;
    hit_reflection += hit_reflection * oil * oil_intensity;
    color = VolumeFog(float4(column + reflection, albedo.w), fog);
    // The scene copy is under fog already: at a hit, the fog along the
    // camera's ray to it stands in for the fog along the mirror ray's path,
    // without the in-scattering in front of the surface, as for the bed.
    color.xyz += seen_bed + hit_reflection;
    // Foam scatters the light that reaches it back out diffusely and hides the
    // water and its reflection where it covers them.
    color.xyz = lerp(color.xyz, VolumeFog(float4(foam_color * (sun_light * (sun_entering * shadow) + ambient), 1.0), fog).xyz, foam);
    if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 0.5) {
      // Reflections: the scene where rays met it, tinted yellow where the
      // panorama holds it, green where a stand-in is taken, red where they
      // ended behind a surface, blue where they missed and the sky stands in,
      // dark blue where the cube does. Panorama: what the panorama alone
      // holds for every ray, red where it holds no answer, blue for the sky.
      // Caustics: a quarter of the ripples' focusing of the sun on the bed,
      // in shade too.
      const float stand_in = stretched ? 1.0 : panorama_share;
      const float3 met = (1.0 - 0.5 * stand_in) * hit_light + 0.5 * float3(panorama_share, stand_in, 0.0);
      const float3 unmet = blocked ? float3(1, 0, 0) : float3(0, 0, (cube_sky_mean.a > 0.0) ? 0.25 + 0.75 * sky : 0.25);
      color = float4(hit_weight * met + (1.0 - hit_weight) * unmet, 1.0);
      if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 1.5) color.rgb = remembered ? panorama_light : float3(open ? 0.0 : 1.0, 0.0, open ? 1.0 : 0.0);
      if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 2.5) color.rgb = 0.25 * focus;
      edge = 1.0;
      edge_second = 1.0;
    }

    // The surface record, where the water covers most of the pixel. A tap
    // reads its texture at uv x scale + offset, so its pattern moved by
    // -change / scale in uv over the frame. The two taps of the normal map
    // move at different rates and one motion vector can follow only their
    // mean; foam moves with the second layer's taps. The uv's derivatives
    // carry the motion to the screen.
    if (flow_steps.Load(0).x != 0.0 && color.w * edge > 0.5) {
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
