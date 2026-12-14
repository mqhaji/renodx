// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_
#define SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_

// The game's Fourier ocean shader family, the sea at Mother Base and the ACC.
// One source with switches, as the game builds its three variants; a wrapper
// sets OCEAN_KIND. The math is the game's, step for step.
// - High quality: the near rings. They take the sun's shadow, a detail normal,
//   foam on the crests and around what stands in the sea, and a soft edge
//   where the scene is within 2 units behind the surface.
// - Low quality: the rings past about 100 units, which fade in from 100 to 200.
// - Fill: the far sea. Low quality without the scene's depth.
//
// Two things differ from the game. The fog volume is read as the mod's other
// ports read it (fog_read.hlsli), and the game's tone curve is ApplyTppTonemap,
// which leaves the color alone while the RenoDX tone mapper is on.
//
// Water on Enhanced, in the presented main view with Sky on Enhanced: the sea
// takes the sun's or moon's light and the sky's as surfaces get them, in place
// of the game's fixed colors, and reflects the sky environment map with
// Fresnel's equations for water. Elsewhere the sea is the game's.

#include "../atmosphere/clouds/cloud_shadow.hlsli"
#include "../shared.h"
#include "../sky/atmosphere.hlsli"
#include "../tonemap/tonemap.hlsli"
#include "./water_common.hlsli"

#define OCEAN_HIGH_QUALITY 0
#define OCEAN_LOW_QUALITY  1
#define OCEAN_FILL         2

// The game's rounded 1 / pi and 1 / (2 pi).
#define ONE_OVER_PI     0.31831f
#define ONE_OVER_TWO_PI 0.159155f

// The sea's color over the light on it is the game's two blues times this,
// fitted to the game's sea at Mother Base at 12:30 in clear weather, away from
// the sun. The second is foam's, which covers the water: set for foam to show
// about as much as the game's by day.
static const float3 OCEAN_BODY_COLOR = float3(0.24, 0.5, 0.95) * 0.21;
static const float OCEAN_FOAM_COLOR = 0.6;
// The deviation of the slopes a pixel does not resolve, along the view: the
// ripples on the patch's waves up close, and all of a wind sea's where the
// patch's gradient has faded out (Cox and Munk 1954, wind near 6 m/s).
static const float OCEAN_NEAR_SLOPE = 0.05;
static const float OCEAN_FAR_SLOPE = 0.14;

// t0 is the wave patch's displacement map, which the vertex shader reads.

// The patch's gradient: the slope in xy, z for crest foam and scattered light,
// the foam mask in w.
Texture2D<float4> gradient_texture : register(t1);
Texture2D<float4> whitecap_texture : register(t2);
// The game's first foam texture, read as noise.
Texture2D<float4> noise_texture : register(t3);
Texture2D<float4> normal_detail_texture : register(t4);
Texture2D<float4> foam_texture : register(t5);

// ReconstructViewZFromPrimitiveDepthTexture: the scene's view depth at a uv.
float SceneViewZ(float2 uv) {
  return g_psScene.m_projectionParam.z / (depth_texture.Sample(g_samplerPoint_Clamp, uv).x - g_psScene.m_projectionParam.w);
}

// NCalculate and the nodes that feed it.
void main(
    float4 position: SV_Position,
    // The patch's uv, and in z the surface's view depth.
    float3 uv_depth: TEXCOORD0,
    // w is 0 looking along the wind and 1 looking across it; the fill's is 1.
    float4 world_position: TEXCOORD1,
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    float4 shadow_position: TEXCOORD2,
#endif
    out float4 output0: SV_Target0,
    out float4 output1: SV_Target1) {
  const float2 pixel = position.xy - 0.5;
  const float2 uv = uv_depth.xy;
  const float view_z = uv_depth.z;

  // The material's values, under the game's names. [2].z scales the far
  // gradient for the specular light.
  const float2 perlin_movement = g_psMaterial.m_materials[0].xy;
  const float screen = g_psMaterial.m_materials[0].w;
  const float foam_velocity = g_psMaterial.m_materials[1].z;
  const float2 far_projection_scale = float2(0.62f, 0.89f) * g_psMaterial.m_materials[2].y;
  const float3 atmosphere_sun_direction = g_psMaterial.m_materials[3].xyz;
  const float3 tonemap_param = g_psMaterial.m_materials[4].xyz;
  const float foam_amount = g_psMaterial.m_materials[4].w;
  const float patch_blend_begin = g_psMaterial.m_materials[5].x;
  const float patch_blend_end = g_psMaterial.m_materials[5].y;
  const float reflection_power = g_psMaterial.m_materials[5].z;
  const float specular_intensity_modifier = g_psMaterial.m_materials[5].w;
  const float sunset_sunrise_strength = g_psMaterial.m_materials[6].x;
  const float2 normalization_factors = g_psMaterial.m_materials[6].yz;
  const float camera_velocity = g_psMaterial.m_materials[6].w;
  // The sun's color is the material's; its direction is the draw's.
  float3 sun_color = g_psMaterial.m_materials[7].xyz * g_psScene.m_exposure.z;
  const float3 sun_direction = g_psObject.m_localParam[0].xyz;
  const float3 eye_direction = normalize(world_position.xyz - g_psScene.m_eyepos.xyz);
  // On Enhanced the sea follows the sky where the draw has the sky environment
  // map (water.hpp). The sun's or moon's light is then what surfaces get: the
  // share of its beam that the sky leaves (engine/sky_state.hpp), under the
  // clouds' shadow.
  uint sky_width;
  uint sky_height;
  sky_environment.GetDimensions(sky_width, sky_height);
  const bool follows_sky = CUSTOM_MGSV_ENHANCED_WATER && sky_width != 0u;
  if (follows_sky) sun_color *= CUSTOM_MGSV_SUN_BEAM_SHARE * CloudShadowWorld(cloud_shadow_map, g_samplerLinear_Wrap, g_psScene.m_eyepos.xyz, world_position.xyz - g_psScene.m_eyepos.xyz, sun_direction);

#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  const float shadow_rate = CascadeShadow(shadow_position, view_z);
#else
  const float shadow_rate = 1.0f;
#endif
#if OCEAN_KIND != OCEAN_FILL
  const float2 screen_uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psSystem.m_renderBuffer.zw;
#endif

  // How much of the patch's gradient shows: all of it up close looking across
  // the wind, a third looking along it, none past the material's blend range.
  const float patch_blend = saturate(1 - (view_z - patch_blend_begin) / patch_blend_end) * (0.35 + 0.65 * world_position.w);
  // 1 at the camera, 0 at 5000 units.
  const float nearness = 1 - view_z / 5000;
  // 0 up to 100 units, 1 from 200.
  const float far_rate = saturate((view_z - 100) / 100);
  // 1 at the camera, 0 from 2500 units.
  const float within_2500 = saturate(1 - view_z / 2500);

  // The gradient. Far away it is two larger copies of the patch, one of them
  // turned, which flatten with distance.
  const float2 far_uv = uv * far_projection_scale.x;
  const float2 far_gradient = gradient_texture.Sample(g_samplerLinear_Wrap, far_uv).xy * 0.65f + gradient_texture.Sample(g_samplerLinear_Wrap, uv.yx * far_projection_scale.y).xy * 0.35f;
  float4 gradient = gradient_texture.Sample(g_samplerLinear_Wrap, uv);
  const float2 specular_gradient = lerp(far_gradient * g_psMaterial.m_materials[2].z, gradient.xy, patch_blend);
  gradient.xyz = lerp(float3(far_gradient * 0.1 * nearness, 0), gradient.xyz, patch_blend);
  const float gradient_z2 = gradient.z * gradient.z;
  const float gradient_z4 = gradient_z2 * gradient_z2;

  // The normals. The patch is 2500 units across and its maps 64 texels, so a
  // gradient spans two texels of 2500 / 64 units.
  const float map_size = 64;
  const float two_texels = (2500 / map_size) * 2;
  const float3 wave_normal = normalize(float3(gradient.xy, two_texels)).xzy;
  float3 normal = wave_normal;
  float3 specular_normal = normalize(float3(specular_gradient, two_texels)).xzy;
  // The specular normal gives way to the detail normal map with distance.
  specular_normal = lerp(DecodeHnmNormal(normal_detail_texture.Sample(g_samplerAnisotropic_Wrap, (far_uv + perlin_movement) * 0.4)).yzx, specular_normal, saturate(0.65 * nearness));
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  normal = 0.98 * normal + 0.02 * DecodeHnmNormal(normal_detail_texture.Sample(g_samplerLinear_Wrap, (uv + perlin_movement) * 4)).yzx;
#endif
  const float3 noise = noise_texture.Sample(g_samplerAnisotropic_Wrap, uv * 0.2 + perlin_movement).xyz;

  // Schlick's Fresnel from a base of 0.05; its power falls with distance.
  const float fresnel_bias = 0.05;
  const float fresnel = saturate(fresnel_bias + (1 - fresnel_bias) * pow(1.0001 - abs(dot(normal, -eye_direction)) * nearness, 8 * nearness));

  // The sun's glitter: two lobes around the mirror direction, from 100 units
  // on, cut by up to half by the material's camera velocity.
  float3 mirror = reflect(eye_direction, specular_normal);
  float l_dot_r = saturate(dot(sun_direction, mirror));
  float specular_intensity = dot(normalization_factors, float2(pow(l_dot_r, reflection_power), pow(l_dot_r, reflection_power * 2)));
  specular_intensity *= 0.5 * noise.z * saturate((view_z - 100) / 500) * max(1 - abs(camera_velocity) * 1000, 0.5);

  // The sun's path to the horizon: a wide and a narrow lobe on a flatter
  // normal, around the atmosphere's sun direction turned a little to the
  // draw's.
  mirror = reflect(eye_direction, normalize(lerp(float3(0, 1, 0), specular_normal, 0.025 + 0.15 * nearness)));
  l_dot_r = saturate(dot(normalize(lerp(atmosphere_sun_direction, sun_direction, 0.2 * within_2500)), mirror));
  const float wide_power = 6;
  specular_intensity += (wide_power * ONE_OVER_TWO_PI + ONE_OVER_PI) * pow(l_dot_r, wide_power) * sunset_sunrise_strength;
  const float narrow_power = 5000;
  specular_intensity += (narrow_power * ONE_OVER_TWO_PI + ONE_OVER_PI) * pow(l_dot_r, narrow_power) * sunset_sunrise_strength * 0.25;

  float3 specular = sun_color * specular_intensity;
  const float specular_mean = dot(specular, 0.333);
  specular *= saturate(specular_mean * specular_mean);
  specular *= fresnel;
  specular *= specular_intensity_modifier;
  specular *= (shadow_rate + 0.05);
  // Out while the atmosphere's sun is just under the horizon, and back at a
  // quarter once it is well under.
  const float day_and_night = saturate(1 + (atmosphere_sun_direction.y - 0.04) * 14) + saturate(1 - (atmosphere_sun_direction.y + 0.24) * 14) * 0.5;
  specular *= day_and_night * day_and_night;

  // The water's color: two fixed blues mixed by the noise, scaled between
  // 0.35 and 1 by the exposure, and tinted by the sun's color toward the sun's
  // side (the eye direction takes the sun's height for that).
  const float3 light_blue = float3(0.45f, 0.65f, 0.85f) * 0.3f;
  const float3 dark_blue = float3(0.2f, 0.35f, 0.65f) * 0.3f;
  const float exposure_adaptation = max(0.35f, saturate(0.0001f / g_psScene.m_exposure.z));
  const float3 sun_factor = lerp(0.35f, normalize(sun_color), saturate(dot(normalize(float3(eye_direction.x, sun_direction.y, eye_direction.z)), sun_direction)));
  const float3 water_blue = lerp(light_blue, dark_blue, saturate(noise.x * 0.5));
  float3 ambient_color = water_blue;
  ambient_color *= exposure_adaptation;
  ambient_color *= sun_factor;
  ambient_color = (float3(0.24, 0.5, 0.95) * 0.4) * ambient_color;

  // The sky's reflection is a color too: the dark blue, lighter where the
  // whitecap texture shows through within 2500 units, and stronger the
  // steeper the view.
  const float whitecap = whitecap_texture.Sample(g_samplerLinear_Wrap, uv / 10 + normal.xz * view_z / 75).z * within_2500;
  float3 sky_color = lerp(dark_blue, lerp(light_blue, float3(0.15f, 0.55f, 0.7f) * 0.4f, far_rate), saturate(whitecap * whitecap * 400.0f));
  sky_color *= exposure_adaptation;
  sky_color *= sun_factor;
  sky_color *= 3 + dot(float3(0, 1, 0), -eye_direction) * 5;

  // The game's reflection of the scene: its depth a little up the screen,
  // shifted by the gradient. The water darkens by up to half where something
  // stands there, from 25 units in front of the surface to a few hundred
  // behind it (silhouette).
  float silhouette = 0;
#if OCEAN_KIND != OCEAN_FILL
  const float bend_rate = (1.0f - saturate(view_z * 2 / screen / 600.0f)) * 0.95f + 0.05f;
  const float bent_z = SceneViewZ(saturate(screen_uv - bend_rate * (float2(0.0f, 0.04f) + gradient.xy * (0.0005f + 0.04f - 0.04f * within_2500))));
  silhouette = (bent_z < view_z) ? 1.0f - saturate((view_z - bent_z) / 50.0f) : 1.0f - saturate((bent_z - view_z) / (700.0f - 650.0f * eye_direction.y));
  silhouette *= saturate(view_z / 250);
#endif
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  // Where it is within 10 units of the surface's depth, past 50 units: foam
  // and scattered light around what stands in the sea.
  const float contact = saturate(1 - abs(view_z - bent_z) / 10) * saturate((view_z - 50) / 50);
#endif

  // The foam. A lower foam amount in the material means more of it, and with
  // distance the noise thins it out.
  const float3 foam = foam_texture.Sample(g_samplerLinear_Wrap, uv + perlin_movement * foam_velocity * 2).xyz;
  const float past_100 = saturate((view_z - 100) / 1500);
  const float foam_cover = lerp(1, noise.y, saturate(foam_amount + past_100 + 0.1));
  float far_foam = foam_cover * noise.x * foam.y * gradient.w * 2;
  far_foam = far_foam - far_foam * past_100;
  float foam_intensity = 1 + 10 * saturate(1 - foam_amount);
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  // Up close each channel of the foam texture shows through a power of the
  // foam mask, with crest foam that is stronger looking along the wind.
  const float mask2 = gradient.w * gradient.w;
  float near_foam = (foam.z * (mask2 * mask2) + foam.y * mask2 + foam.x * gradient.w) * noise.y * foam_cover;
  near_foam += gradient_z4 * foam.z * noise.y * (0.125 + 0.5 * saturate(1 - world_position.w));
  near_foam = (near_foam < 0.005) ? pow(near_foam, 1.5) : near_foam;
  foam_intensity *= lerp(near_foam, far_foam, far_rate);
  foam_intensity += contact * foam.y;
#else
  foam_intensity *= far_foam;
#endif
  foam_intensity = foam_intensity * 0.5;

  // The sun's light scattered through the waves.
  float scatter = abs(dot(normal, sun_direction));
  scatter += abs(dot(sun_direction.xz, mirror.xz));
  scatter *= 0.5;
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  scatter += 2 * contact;
  // The gradient's z averaged with its neighbor a texel away.
  scatter *= gradient_z4 * 0.25 + (gradient.z + gradient_texture.Sample(g_samplerLinear_Wrap, uv + (1.0f / map_size)).z) / 2 * patch_blend;
#else
  scatter *= gradient_z4 * 0.25;
#endif

  // The water's body under the foam, the scattered light and the specular
  // light, which the foam hides. The shadow takes a quarter of all but the
  // specular light.
  const float3 body = lerp(lerp(ambient_color * 1.85, sky_color, fresnel), 0, saturate(silhouette - 0.5));
  float3 lit = ((scatter * sun_color) * (float3(0.25, 0.9, 0.45) * 0.035) + body + (sun_color * 0.15 + ambient_color + 0.05) * foam_intensity) * (shadow_rate * 0.25 + 0.75);
  if (follows_sky) {
    // The light on the level sea: the sun's under its shadow, and the sky's
    // over pi from the level texels' three matrices
    // (sky/sky_environment.cs_5_0.hlsl).
    float3 sea_light;
    [unroll]
    for (int channel = 0; channel < 3; ++channel) {
      sea_light[channel] = dot(sky_level.Load(int3(3 + 4 * channel, 0, 0)).zw + sky_level.Load(int3(4 + 4 * channel, 0, 0)).zw, 1.0);
    }
    sea_light = max(sea_light, 0.0) * g_psScene.m_exposure.z + sun_color * saturate(sun_direction.y) * shadow_rate;
    // Fresnel's equations for water averaged over the slopes a pixel does not
    // resolve (Bruneton et al. 2010). They also lift what the sea reflects
    // above the horizon and blur it; the map has about 72 texels per radian.
    // The waves' normal without the detail map, whose tiling shows as a weave
    // in a reflection.
    const float slope = lerp(OCEAN_FAR_SLOPE, OCEAN_NEAR_SLOPE, patch_blend);
    const float sea_fresnel = 0.02 + 0.98 * pow(1.0 - saturate(dot(wave_normal, -eye_direction)), 5.0 * exp(-2.69 * slope)) / (1.0 + 22.7 * pow(slope, 1.5));
    float3 sky_mirror = reflect(eye_direction, wave_normal);
    sky_mirror = normalize(sky_mirror + float3(0.0, 1.0, 0.0) * max(0.0, slope - sky_mirror.y));
    const float3 sky = sky_environment.SampleLevel(g_samplerLinear_Clamp, SkyEnvironmentUv(sky_mirror), log2(slope * 72.0)).rgb;
    // The game's silhouette stands in for what the scene would reflect.
    lit = (scatter * sun_color * shadow_rate) * (float3(0.25, 0.9, 0.45) * 0.035)
          + lerp(water_blue * OCEAN_BODY_COLOR * sea_light, sky * (1.0 - saturate(silhouette - 0.5)), sea_fresnel);
    lit = lerp(lit, OCEAN_FOAM_COLOR * sea_light, saturate(foam_intensity));
  }
  float3 color = specular * saturate(1 - 12 * foam_intensity) + lit;
  const float4 fog = FogAt(pixel, view_z, true);
  color = color * fog.w + fog.xyz;
  color = EncodeSrgb(ApplyTppTonemap(color, tonemap_param));

#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  const float alpha = saturate((SceneViewZ(screen_uv) - view_z) / 2.0f);
#else
  const float alpha = far_rate;
#endif
  output0 = float4(color * alpha, alpha);
  output1 = output0;
}

#endif  // SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_
