// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_RIVER_NATIVE_HLSLI_
#define SRC_GAMES_MGSV_WATER_RIVER_NATIVE_HLSLI_

// The game's river shaders, one function per node, their math kept step for step
// (river.hlsli).

#include "../shared.h"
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
  const float3 normal0 = DecodeNormalTexture(normal_texture.Sample(g_samplerLinear_Wrap, uv * scale0 + offset_uv.xy));
  const float3 normal1 = DecodeNormalTexture(normal_texture.Sample(g_samplerLinear_Wrap, uv * scale1 * 0.97f + offset_uv.zw));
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
  const float shadow = CascadeShadow(shadow_atlas, shadow_position, view_z);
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
  return (CUSTOM_MGSV_ENHANCED_WATER || CUSTOM_POST_SCENE_EXPOSURE_SCALE != 1.0) ? renodx::color::srgb::Decode(max(0.0, scene)) : DecodeIshiyama(scene);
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
    color *= max(0.45f, saturate(1.0f / (CUSTOM_TRUE_EXPOSURE(g_psScene.m_exposure.z) * 10000.0f)));
    // The exposed sun color pulled toward its blue channel.
    sun_color *= CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    sun_color.r += (sun_color.b - sun_color.r) * 0.6;
    sun_color.g += (sun_color.b - sun_color.g) * 0.8;
    sun_color = max(sun_color, float3(0.2, 0.2, 0.3));
    color *= saturate(sun_color);
    color *= weather_color;
#if RIVER_KIND == RIVER_MODEL
    color += color * OilColor(normal) * g_psMaterial.m_materials[3].w;
#endif
  }
  return color / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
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

#endif  // SRC_GAMES_MGSV_WATER_RIVER_NATIVE_HLSLI_
