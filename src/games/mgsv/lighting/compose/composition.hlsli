// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_COMPOSE_COMPOSITION_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_COMPOSE_COMPOSITION_HLSLI_

// The game's deferred composition: albedo times the diffuse light plus the
// specular light, times AO, then fog and the game's tone curve. One source for
// its six shaders, after the source embedded in them. Each shader's file
// defines its variant:
//   COMPOSE_FILMIC_CURVE   the engine's filmic curve in place of TPP's
//   COMPOSE_DISTANCE_FOG   fog by distance in place of the fog volume
//   COMPOSE_DITHER         an 8 x 8 dither
//   COMPOSE_WET_CUBE       a cube reflection on surfaces wet with rain
//   COMPOSE_RAIN_COVER     no rain under the shelters on the game's map of them
//
// Mod edits are marked below. Enhanced indirect lighting composes the light
// itself, and SV_Target1 exports the environment light that enhanced reflections
// replace (specular_composition.hlsli).

#include "../../atmosphere/fog/fog_read.hlsli"
#include "../../rendering/game_shader_common.hlsli"
#include "../../tonemap/tonemap.hlsli"
#include "./specular_composition.hlsli"
#ifdef COMPOSE_RAIN_COVER
#include "../../atmosphere/rain_cover.hlsli"
#endif

Texture2D<float4> albedo_map : register(t8);
Texture2D<float4> light_diffuse : register(t9);
Texture2D<float4> light_specular : register(t10);
Texture2D<float4> scene_depth : register(t11);
Texture2D<float4> fog_volume : register(t12);
Texture2D<float4> occlusion_map : register(t13);
Texture2D<float4> dither_pattern : register(t15);

#ifdef COMPOSE_WET_CUBE
Texture2D<float4> floor_pattern : register(t0);
TextureCube<float4> wet_cube : register(t1);
Texture2D<float4> rain_cover : register(t2);
Texture2D<float4> specular_map : register(t3);
Texture2D<float4> normal_map : register(t4);

// NCalculateRainColor: what the game adds to every wet surface, one fixed cube
// map's reflection. The material's vectors:
//   [1]   the reflection's two scales (x, z) and floor (y), the pattern's scale (w)
//   [2]   the view depths where the rain fades in (x to y) and out (z to w)
//   [3]   the place of the map of shelters
//   [4]   one over the lengths of both fades (x, y) and over that map's height (z)
//   [7]   the floor pattern's offset (xy) and scale (zw)
float3 CalculateRainColor(float2 uv, float3 view_position, float occlusion) {
  const float4 cube_scale = g_psMaterial.m_materials[1];
  const float4 fade_range = g_psMaterial.m_materials[2];
  const float3 world_position = mul(float4(view_position, 1.0), g_psScene.m_view).xyz;
  const float3 view_normal = DecodeViewSpaceNormal(normal_map.SampleLevel(g_samplerPoint_Clamp, uv, 0.0));
  const float3 normal = mul(float4(view_normal, 0.0), g_psScene.m_view).xyz;

  float amount = 1.0;
#ifdef COMPOSE_RAIN_COVER
  amount = ReadRainOpenness(rain_cover, g_samplerLinear_Clamp, world_position, g_psMaterial.m_materials[3], 0.0001,
                            -0.5 * g_psSystem.m_renderBuffer.zw, g_psMaterial.m_materials[4].z);
#endif
  const float2 fade = (clamp(view_position.zz, fade_range.xz, fade_range.yw) - fade_range.xz) * g_psMaterial.m_materials[4].xy;
  // Full on surfaces that face up or sideways, and none on those that face more
  // than 25 degrees downward, where this falls below zero.
  float facing = clamp(normal.y + 1.0, 0.25, 1.0);
  facing -= (1.0 - step(1.0, facing)) * (1.0 - (facing - 0.25) * 1.3333);
  amount *= (view_position.z >= fade_range.z ? 1.0 - fade.y : fade.x) * facing * specular_map.Sample(g_samplerLinear_Clamp, uv).y;

  const float3 eye = normalize(world_position - g_psScene.m_eyepos.xyz);
  const float4 cube = wet_cube.SampleBias(g_samplerLinear_Clamp, reflect(eye, normal), -2.0);
  // On ground, a pattern laid over the world blends the cube's color to its alpha.
  const float pattern = floor_pattern.Sample(g_samplerLinear_Wrap, world_position.xz * g_psMaterial.m_materials[7].zw * cube_scale.w + g_psMaterial.m_materials[7].xy).y;
  float3 reflection = lerp(cube.rgb, cube.aaa, pattern * saturate(normal.y));
  reflection = saturate(reflection * reflection * cube_scale.x * cube_scale.z + cube_scale.y);
  const float grazing = 1.0 - abs(dot(eye, normal));
  return saturate(reflection * (grazing * grazing + 0.25) * (amount * occlusion)) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
}
#endif

void main(float4 position : SV_Position0,
#ifdef COMPOSE_WET_CUBE
          float4 clip_position : TEXCOORD0,
#else
          float2 clip_position : TEXCOORD0,
#endif
          out float4 color : SV_Target0, out float4 reflection_environment : SV_Target1) {
  const float2 pixel = position.xy - 0.5;
  const float2 uv = ScreenToTextureCoordinate(pixel);
  const float3 view_position = ReconstructViewPos2(clip_position.xy - g_psScene.m_cameraCenterOffset.xy,
                                                   scene_depth.SampleLevel(g_samplerPoint_Clamp, uv, 0.0).x, g_psScene.m_projectionParam);
  const float3 specular = light_specular.Sample(g_samplerPoint_Wrap, uv).xyz;
  const float3 diffuse = light_diffuse.Sample(g_samplerPoint_Wrap, uv).xyz;
  const float3 albedo = albedo_map.Sample(g_samplerLinear_Wrap, uv).xyz;
  const float occlusion = occlusion_map.Sample(g_samplerLinear_Wrap, uv).x;
#ifdef COMPOSE_WET_CUBE
  const float3 rain_color = CalculateRainColor(uv, view_position, occlusion);
#else
  const float3 rain_color = 0.0;
#endif
  float3 light = (albedo * diffuse + specular) * occlusion + rain_color;

  // Mod edit: enhanced indirect lighting composes the light itself.
  float3 enhanced_light;
  if (ComposeEnhancedLighting(uv, scene_depth, occlusion, specular, albedo, diffuse, rain_color, enhanced_light, reflection_environment)) {
    light = enhanced_light;
  }

#ifdef COMPOSE_DISTANCE_FOG
  const float4 fog_param = g_psScene.m_fogParam[0];
  const float fog = clamp(view_position.z * fog_param.x + fog_param.y, fog_param.z, fog_param.w);
  const float transmission = 1.0 - saturate(fog);
  light = (g_psScene.m_fogColor.xyz - light) * fog + light;
#else
  // Mod edit: stitch crisp near-field volumetric shafts [0, z_max] seamlessly
  // to the Tier A froxel volume [z_max, view_z] when active; otherwise cubic read.
  uint near_w = 0u, near_h = 0u;
  near_fog_resolved.GetDimensions(near_w, near_h);
  float4 fog;
  if (near_w > 0u && near_h > 0u && CUSTOM_FOG_NEAR_FIELD_ACTIVE) {
    const float z_max = FogNearFieldMaxDepthRead(g_psScene.m_fogParam[1].x);
    const float4 near_f = SampleNearFieldFog(near_fog_resolved, near_fog_depth, g_samplerLinear_Clamp, uv, view_position.z, false, z_max);
    if (CUSTOM_ATMOSPHERE_DEBUG_VIEW == 4.0) {
      fog = float4(near_f.rgb, 0.25);
    } else if (view_position.z <= z_max) {
      fog = near_f;
    } else {
      const float4 vol_z = ReadVolumetricFog(fog_volume, g_samplerLinear_Clamp, clip_position.xy, view_position.z, g_psScene.m_fogParam[1].xy, true);
      const float4 vol_z0 = ReadVolumetricFog(fog_volume, g_samplerLinear_Clamp, clip_position.xy, z_max, g_psScene.m_fogParam[1].xy, true);
      fog = StitchNearAndFarFog(near_f, vol_z, vol_z0, 1.0);
    }
  } else {
    fog = ReadVolumetricFog(fog_volume, g_samplerLinear_Clamp, clip_position.xy, view_position.z, g_psScene.m_fogParam[1].xy, true);
  }
  const float transmission = saturate(fog.w);
  light = light * fog.w + fog.xyz;
#endif
  // Mod edit: the exported environment passes through the same fog, and its
  // alpha becomes the fog's transmission.
  if (reflection_environment.a >= 0.0) reflection_environment *= transmission;

  // Alpha holds the square root of the luminance over 32.
  color.a = dot(light, float3(0.2125, 0.7154, 0.0721)) * CUSTOM_POST_SCENE_EXPOSURE_SCALE * (1.0 / 32.0);
  color.a *= rsqrt(max(color.a, 0.5 / 256.0));

  // Mod edit: under the RenoDX tone mapper, which runs later, the light stays
  // linear, without the game's curve.
#ifdef COMPOSE_FILMIC_CURVE
  const float4 curve = g_psObject.m_localParam[1];
  const float4 curve_end = g_psObject.m_localParam[2];
  color.rgb = RENODX_TONE_MAP_TYPE != 0.0 ? light : ApplyUnchartedFilmicTonemap(light, curve.x, curve.y, curve.z, curve.w, curve_end.x, curve_end.y, curve_end.z);
#else
  color.rgb = ApplyTppTonemap(light, g_psMaterial.m_materials[0].xyz);
#endif

#ifdef COMPOSE_DITHER
  // Mod edit: only without temporal reconstruction, which would take the fixed
  // pattern for detail. The target is float, so nothing bands without it.
  if (CUSTOM_RECONSTRUCTION_MODE == 0.0) {
    color.rgb += (dither_pattern.Sample(g_samplerPoint_Wrap, frac(pixel / 8.0)).x - 0.5) / 128.0;
  }
#endif

#if FIX_UNORM_SRGB
  // Mod edit: the FP16 scene target has no sRGB view, so encode here as the
  // game's sRGB view did.
  color.rgb = renodx::color::srgb::Encode(max(0, color.rgb));
#endif
}

#endif  // SRC_GAMES_MGSV_LIGHTING_COMPOSE_COMPOSITION_HLSLI_
