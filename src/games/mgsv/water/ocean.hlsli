// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_
#define SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_

// The game's Fourier ocean shader family, the sea at Mother Base and the ACC.
// One source with switches, as the game builds its three variants; a wrapper
// sets OCEAN_KIND. Vanilla math is preserved step for step behind !follows_sky.
// - High quality: the near rings. They take the sun's shadow, a detail normal,
//   foam on the crests and around what stands in the sea, and a soft edge
//   where the scene is within 2 units behind the surface.
// - Low quality: the rings past about 100 units, which fade in from 100 to 200.
// - Fill: the far sea. Low quality without the scene's depth.
//
// Water on Enhanced, in the presented main view with Sky on Enhanced: real
// water's color and foam under the sun's or moon's light and the sky's, with
// weather-scaled slope variance, camera-invariant under-deck sky occlusion,
// near-field pillar contact foam, and macro-plane Hi-Z screen reflections
// sampled from a confidence-weighted prefiltered HDR pyramid.

#include "../atmosphere/clouds/cloud_shadow.hlsli"
#include "../atmosphere/sky/atmosphere.hlsli"
#include "../shared.h"
#include "../tonemap/tonemap.hlsli"
#include "./panorama.hlsli"
#include "./water_common.hlsli"

#define OCEAN_HIGH_QUALITY 0
#define OCEAN_LOW_QUALITY  1
#define OCEAN_FILL         2

// The game's rounded 1 / pi and 1 / (2 pi).
#define ONE_OVER_PI     0.31831f
#define ONE_OVER_TWO_PI 0.159155f

// The sea's color over the light on it: clear tropical water with 0.3 mg of
// chlorophyll per cubic meter (Morel and Maritorena 2001). The second is the
// same water's for sunlight that crosses the waves toward the eye, whose short
// path takes out little but red.
static const float3 OCEAN_BODY_COLOR = float3(0.0004, 0.0053, 0.0121);
static const float3 OCEAN_THROUGH_COLOR = float3(0.0018, 0.008, 0.012);
// What the bubbles under breaking waves add: the same water where they
// scatter 0.01 per meter back, as measured in bubble clouds (Terrill, Melville
// and Stramski 2001).
static const float3 OCEAN_BUBBLE_COLOR = float3(0.0019, 0.0259, 0.0365);
// Dense fresh foam's (Koepke 1984).
static const float OCEAN_FOAM_COLOR = 0.55;
// At the material's foam amounts of 0, which is rain, and 1: how far the foam
// mask has to rise for foam, and the share of the sea that foam then covers, as
// in the game.
static const float2 OCEAN_FOAM_THRESHOLDS = float2(0.02, 0.37);
static const float2 OCEAN_FOAM_COVERS = float2(0.04, 0.007);
// Baseline slope variances in clear weather (m_materials[2].x == 0.0181).
static const float OCEAN_BASE_DISPLACEMENT = 0.0181;
static const float OCEAN_WAVE_VARIANCE = 0.16 * 0.16;
static const float OCEAN_RIPPLE_VARIANCE = 0.057 * 0.057;
static const float OCEAN_RAIN_VARIANCE = 0.0012;
// Camera-invariant wave amplitude multiplier so waves do not swell/flatten as
// the player rotates horizontally relative to the wind direction.
static const float OCEAN_BASE_WAVE_STRENGTH = 0.72;
// What a wave shows that stands in the way of another's reflection, as a share
// of what that would reflect.
static const float WAVE_SECOND_BOUNCE = 0.3;
// The mean of the patch's crest mask and of its foam mask.
static const float OCEAN_CREST_MEAN = 0.31;
// Copies of the patch that do not repeat: cosine/sine of turn, scale, weight.
static const int OCEAN_COPIES = 3;
static const float4 OCEAN_WAVE_COPIES[OCEAN_COPIES] = {
  float4(1.0, 0.0, 1.0, 1.0),
  float4(0.857, 0.515, 0.37, 0.25),
  float4(0.766, -0.643, 0.17, 0.11),
};
// Share of unresolved slope variance allocated to the two ripple copies for
// crisp Cox-Munk sun/moon glitter instead of a broad flat smear.
static const float GLITTER_SHARE = 0.92;
static const int OCEAN_DECK_MAP_TEXELS = 512;
static const float OCEAN_DECK_CELL_METERS = 2.0;
static const float2 OCEAN_FOOTPRINT_TAPS[4] = {
  float2(0.25, 0.75),
  float2(-0.75, 0.25),
  float2(-0.25, -0.75),
  float2(0.75, -0.25),
};

// t0 is the wave patch's displacement map, which the vertex shader reads.
Texture2D<float4> gradient_texture : register(t1);
Texture2D<float4> whitecap_texture : register(t2);
Texture2D<float4> noise_texture : register(t3);
Texture2D<float4> normal_detail_texture : register(t4);
Texture2D<float4> foam_texture : register(t5);
// Bound on Enhanced only (state.hpp).
Texture2D<float2> depth_pyramid : register(t16);
Texture2D<float> sea_shadow : register(t21);
Texture2D<float4> ocean_reflection_pyramid : register(t22);
Texture2D<float> ocean_deck_map : register(t23);
// After the shader's two outputs (surface_record.hpp): records ocean reverse-Z
// depth whenever temporal reconstruction is enabled.
RWTexture2D<float4> surface_record : register(u2);

#if OCEAN_KIND != OCEAN_FILL
float2 DepthTraceCell(int2 cell, int level) {
  if (level == 0) return depth_texture.Load(int3(cell, 0)).xx;
  return depth_pyramid.Load(int3(cell, level - 1));
}
#include "../rendering/depth_trace.hlsli"
#endif

// ReconstructViewZFromPrimitiveDepthTexture: the scene's view depth at a uv.
float SceneViewZ(float2 uv) {
  return g_psScene.m_projectionParam.z / (depth_texture.Sample(g_samplerPoint_Clamp, uv).x - g_psScene.m_projectionParam.w);
}

// Camera-invariant overhead deck sky visibility from the world-space XZ deck
// height map (ocean_deck_map.cs_5_0.hlsl).
float OceanDeckSkyVisibility(float2 world_xz) {
  uint width, height;
  ocean_deck_map.GetDimensions(width, height);
  if (width == 0u) return 1.0;
  const float2 snapped_origin = floor(g_psScene.m_eyepos.xz / OCEAN_DECK_CELL_METERS) * OCEAN_DECK_CELL_METERS;
  const float2 texel_pos = (world_xz - snapped_origin) / OCEAN_DECK_CELL_METERS + 0.5 * float(OCEAN_DECK_MAP_TEXELS) - 0.5;
  if (any(texel_pos < 1.0) || any(texel_pos >= float(OCEAN_DECK_MAP_TEXELS - 2))) return 1.0;
  const int2 base = int2(floor(texel_pos));
  const float2 frac_uv = texel_pos - float2(base);
  const float h00 = ocean_deck_map.Load(int3(base, 0));
  const float h10 = ocean_deck_map.Load(int3(base + int2(1, 0), 0));
  const float h01 = ocean_deck_map.Load(int3(base + int2(0, 1), 0));
  const float h11 = ocean_deck_map.Load(int3(base + int2(1, 1), 0));
  const float o00 = smoothstep(2.0, 12.0, h00);
  const float o10 = smoothstep(2.0, 12.0, h10);
  const float o01 = smoothstep(2.0, 12.0, h01);
  const float o11 = smoothstep(2.0, 12.0, h11);
  const float occlusion = lerp(lerp(o00, o10, frac_uv.x), lerp(o01, o11, frac_uv.x), frac_uv.y);
  return lerp(1.0, 0.42, occlusion);
}

// Early depth testing guarantees occluded ocean pixels never overwrite
// surface_record behind foreground geometry.
[earlydepthstencil]
void main(
    float4 position : SV_Position,
    float3 uv_depth : TEXCOORD0,
    float4 world_position : TEXCOORD1,
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    float4 shadow_position : TEXCOORD2,
#endif
    out float4 output0 : SV_Target0,
    out float4 output1 : SV_Target1) {
  const float2 pixel = position.xy - 0.5;
  const float2 uv = uv_depth.xy;
  const float view_z = uv_depth.z;
  const float2 uv_ddx = ddx(uv);
  const float2 uv_ddy = ddy(uv);
  const float3 eye_direction = normalize(world_position.xyz - g_psScene.m_eyepos.xyz);
  const float eye_mirror_footprint = max(length(ddx(eye_direction)), length(ddy(eye_direction)));

  const float2 perlin_movement = g_psMaterial.m_materials[0].xy;
  const float foam_velocity = g_psMaterial.m_materials[1].z;
  const float3 atmosphere_sun_direction = g_psMaterial.m_materials[3].xyz;
  const float3 tonemap_param = g_psMaterial.m_materials[4].xyz;
  const float foam_amount = g_psMaterial.m_materials[4].w;
  const float patch_blend_begin = g_psMaterial.m_materials[5].x;
  const float patch_blend_end = g_psMaterial.m_materials[5].y;
  float3 sun_color = g_psMaterial.m_materials[7].xyz * g_psScene.m_exposure.z;
  const float3 sun_direction = g_psObject.m_localParam[0].xyz;

  uint sky_width, sky_height;
  sky_environment.GetDimensions(sky_width, sky_height);
  const bool follows_sky = CUSTOM_MGSV_ENHANCED_WATER && sky_width != 0u;
  if (follows_sky) {
    sun_color *= CUSTOM_MGSV_SUN_BEAM_SHARE * CloudShadowWorld(cloud_shadow_map, g_samplerLinear_Wrap, g_psScene.m_eyepos.xyz, world_position.xyz - g_psScene.m_eyepos.xyz, sun_direction);
  }

#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  const float shadow_rate = CascadeShadow(shadow_atlas, shadow_position, view_z);
#else
  const float shadow_rate = 1.0f;
#endif
#if OCEAN_KIND != OCEAN_FILL
  const float2 screen_uv = ScreenToTextureCoordinate(pixel);
  const float raw_depth_here = depth_texture.Sample(g_samplerPoint_Clamp, screen_uv).x;
  const float scene_z_here = g_psScene.m_projectionParam.z / (raw_depth_here - g_psScene.m_projectionParam.w);
#endif

  // 0 up to 100 units, 1 from 200.
  const float far_rate = saturate((view_z - 100) / 100);
  // Out while the atmosphere's sun is just under the horizon, and back at a
  // quarter once it is well under (moonlight).
  const float day_and_night = saturate(1 + (atmosphere_sun_direction.y - 0.04) * 14) + saturate(1 - (atmosphere_sun_direction.y + 0.24) * 14) * 0.5;
  const float3 noise = noise_texture.Sample(g_samplerAnisotropic_Wrap, uv * 0.2 + perlin_movement).xyz;
  const float4 fog = FogAt(pixel, view_z, true);
  // The patch is 2500 units across and its maps 64 texels, so a gradient
  // spans two texels of 2500 / 64 units.
  const float map_size = 64.0;
  const float two_texels = (2500.0 / map_size) * 2.0;

  float3 lit = 0.0;
  [branch]
  if (!follows_sky) {
    // Vanilla Fourier ocean shading (step for step).
    const float screen = g_psMaterial.m_materials[0].w;
    const float2 far_projection_scale = float2(0.62f, 0.89f) * g_psMaterial.m_materials[2].y;
    const float reflection_power = g_psMaterial.m_materials[5].z;
    const float specular_intensity_modifier = g_psMaterial.m_materials[5].w;
    const float sunset_sunrise_strength = g_psMaterial.m_materials[6].x;
    const float2 normalization_factors = g_psMaterial.m_materials[6].yz;
    const float camera_velocity = g_psMaterial.m_materials[6].w;
    const float patch_blend = saturate(1 - (view_z - patch_blend_begin) / patch_blend_end) * (0.35 + 0.65 * world_position.w);
    const float nearness = 1 - view_z / 5000;
    const float within_2500 = saturate(1 - view_z / 2500);

    const float2 far_uv = uv * far_projection_scale.x;
    const float2 far_gradient = gradient_texture.Sample(g_samplerLinear_Wrap, far_uv).xy * 0.65f + gradient_texture.Sample(g_samplerLinear_Wrap, uv.yx * far_projection_scale.y).xy * 0.35f;
    float4 gradient = gradient_texture.Sample(g_samplerLinear_Wrap, uv);
    const float2 specular_gradient = lerp(far_gradient * g_psMaterial.m_materials[2].z, gradient.xy, patch_blend);
    gradient.xyz = lerp(float3(far_gradient * 0.1 * nearness, 0), gradient.xyz, patch_blend);
    const float gradient_z2 = gradient.z * gradient.z;
    const float gradient_z4 = gradient_z2 * gradient_z2;

    float3 normal = normalize(float3(gradient.xy, two_texels)).xzy;
    float3 specular_normal = normalize(float3(specular_gradient, two_texels)).xzy;
    specular_normal = lerp(DecodeNormalTexture(normal_detail_texture.Sample(g_samplerAnisotropic_Wrap, (far_uv + perlin_movement) * 0.4)).yzx, specular_normal, saturate(0.65 * nearness));
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    normal = 0.98 * normal + 0.02 * DecodeNormalTexture(normal_detail_texture.Sample(g_samplerLinear_Wrap, (uv + perlin_movement) * 4)).yzx;
#endif

    const float fresnel_bias = 0.05;
    const float fresnel = saturate(fresnel_bias + (1 - fresnel_bias) * pow(1.0001 - abs(dot(normal, -eye_direction)) * nearness, 8 * nearness));

    float3 mirror = reflect(eye_direction, specular_normal);
    float l_dot_r = saturate(dot(sun_direction, mirror));
    float specular_intensity = dot(normalization_factors, float2(pow(l_dot_r, reflection_power), pow(l_dot_r, reflection_power * 2)));
    specular_intensity *= 0.5 * noise.z * saturate((view_z - 100) / 500) * max(1 - abs(camera_velocity) * 1000, 0.5);

    mirror = reflect(eye_direction, normalize(lerp(float3(0, 1, 0), specular_normal, 0.025 + 0.15 * nearness)));
    l_dot_r = saturate(dot(normalize(lerp(atmosphere_sun_direction, sun_direction, 0.2 * within_2500)), mirror));
    const float wide_power = 6;
    specular_intensity += (wide_power * ONE_OVER_TWO_PI + ONE_OVER_PI) * pow(l_dot_r, wide_power) * sunset_sunrise_strength;
    const float narrow_power = 5000;
    specular_intensity += (narrow_power * ONE_OVER_TWO_PI + ONE_OVER_PI) * pow(l_dot_r, narrow_power) * sunset_sunrise_strength * 0.25;

    float3 specular = sun_color * specular_intensity;
    const float specular_mean = dot(specular, 0.333) * CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    specular *= saturate(specular_mean * specular_mean);
    specular *= fresnel;
    specular *= specular_intensity_modifier;
    specular *= (shadow_rate + 0.05);
    specular *= day_and_night * day_and_night;

    const float3 light_blue = float3(0.45f, 0.65f, 0.85f) * 0.3f;
    const float3 dark_blue = float3(0.2f, 0.35f, 0.65f) * 0.3f;
    const float exposure_adaptation = max(0.35f, saturate(0.0001f / CUSTOM_TRUE_EXPOSURE(g_psScene.m_exposure.z)));
    const float3 sun_factor = lerp(0.35f, normalize(sun_color), saturate(dot(normalize(float3(eye_direction.x, sun_direction.y, eye_direction.z)), sun_direction)));
    const float3 water_blue = lerp(light_blue, dark_blue, saturate(noise.x * 0.5));
    float3 ambient_color = water_blue * exposure_adaptation * sun_factor;
    ambient_color = (float3(0.24, 0.5, 0.95) * 0.4) * ambient_color / CUSTOM_POST_SCENE_EXPOSURE_SCALE;

    const float whitecap = whitecap_texture.Sample(g_samplerLinear_Wrap, uv / 10 + normal.xz * view_z / 75).z * within_2500;
    float3 sky_color = lerp(dark_blue, lerp(light_blue, float3(0.15f, 0.55f, 0.7f) * 0.4f, far_rate), saturate(whitecap * whitecap * 400.0f));
    sky_color *= exposure_adaptation * sun_factor;
    sky_color *= 3 + dot(float3(0, 1, 0), -eye_direction) * 5;
    sky_color /= CUSTOM_POST_SCENE_EXPOSURE_SCALE;

    float silhouette = 0;
#if OCEAN_KIND != OCEAN_FILL
    const float bend_rate = (1.0f - saturate(view_z * 2 / screen / 600.0f)) * 0.95f + 0.05f;
    const float bent_z = SceneViewZ(saturate(screen_uv - bend_rate * (float2(0.0f, 0.04f) + gradient.xy * (0.0005f + 0.04f - 0.04f * within_2500))));
    silhouette = (bent_z < view_z) ? 1.0f - saturate((view_z - bent_z) / 50.0f) : 1.0f - saturate((bent_z - view_z) / (700.0f - 650.0f * eye_direction.y));
    silhouette *= saturate(view_z / 250);
#endif
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    const float contact = saturate(1 - abs(view_z - bent_z) / 10) * saturate((view_z - 50) / 50);
#endif

    const float3 foam = foam_texture.Sample(g_samplerLinear_Wrap, uv + perlin_movement * foam_velocity * 2).xyz;
    const float past_100 = saturate((view_z - 100) / 1500);
    const float foam_cover = lerp(1, noise.y, saturate(foam_amount + past_100 + 0.1));
    float far_foam = foam_cover * noise.x * foam.y * gradient.w * 2;
    far_foam = far_foam - far_foam * past_100;
    float foam_intensity = 1 + 10 * saturate(1 - foam_amount);
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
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

    float scatter = abs(dot(normal, sun_direction));
    scatter += abs(dot(sun_direction.xz, mirror.xz));
    scatter *= 0.5;
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    scatter += 2 * contact;
    scatter *= gradient_z4 * 0.25 + (gradient.z + gradient_texture.Sample(g_samplerLinear_Wrap, uv + (1.0f / map_size)).z) / 2 * patch_blend;
#else
    scatter *= gradient_z4 * 0.25;
#endif

    const float3 body = lerp(lerp(ambient_color * 1.85, sky_color, fresnel), 0, saturate(silhouette - 0.5));
    lit = ((scatter * sun_color) * (float3(0.25, 0.9, 0.45) * 0.035) + body + (sun_color * 0.15 + ambient_color + 0.05 / CUSTOM_POST_SCENE_EXPOSURE_SCALE) * foam_intensity) * (shadow_rate * 0.25 + 0.75);
    lit = specular * saturate(1 - 12 * foam_intensity) + lit;
  } else {
    // Enhanced ocean shading.
    const float level_length = max(length(eye_direction.xz), 0.0001);
    const float2 toward_eye = -eye_direction.xz / level_length;
    const float rise = eye_direction.y / level_length;
    // Weather-driven slope variance from CPU FFT displacement amplitude + rain micro-ripples.
    const float weather_wave_scale = clamp(g_psMaterial.m_materials[2].x / OCEAN_BASE_DISPLACEMENT, 0.75, 1.85);
    const float rain_factor = saturate(1.0 - foam_amount / 0.35);
    const float wave_variance = OCEAN_WAVE_VARIANCE * weather_wave_scale * weather_wave_scale;
    const float total_variance = wave_variance + OCEAN_RIPPLE_VARIANCE + OCEAN_RAIN_VARIANCE * rain_factor;
    const float wave_strength = OCEAN_BASE_WAVE_STRENGTH;
    const float patch_share = saturate(1.0 - (view_z - patch_blend_begin) / patch_blend_end);
    const float patch_amount = wave_strength * patch_share;
    const float footprint = sqrt(max(dot(uv_ddx, uv_ddx), dot(uv_ddy, uv_ddy)));
    const float unshown = max(total_variance - wave_variance * patch_amount * patch_amount, WATER_LEAST_VARIANCE);
    float hidden = unshown;
    float2 copies_slope = 0.0;
    float glint_hidden = unshown;
    float2 glint_slope = 0.0;
    float glitter = 0.0;
    float2 crests = 0.0;
    [unroll]
    for (int index = 0; index < OCEAN_COPIES; ++index) {
      const float4 waves = OCEAN_WAVE_COPIES[index];
      const float copy_footprint = footprint / waves.z;
      if (index == 1) glitter = sqrt(0.5 * GLITTER_SHARE * max(hidden, 0.0) / wave_variance);
      const float shown = saturate(2.0 - 2.0 * copy_footprint);
      const float amount = shown * waves.w * (index == 0 ? wave_strength * sqrt(1.0 - patch_share * patch_share) : 1.0);
      const float glint_amount = (index == 0) ? amount : (shown * glitter);
      const bool needs_crests = (index == 0 && patch_share < 1.0 && shown > 0.0);
      [branch]
      if (amount > 0.0 || glint_amount > 0.0 || needs_crests) {
        const float2x2 turn = float2x2(waves.x, -waves.y, waves.y, waves.x);
        const float2 copy_uv = mul(turn, uv) / waves.z;
        const float2 grid = mul(float2x2(1.0, -0.57735, 0.0, 1.1547), copy_uv / 0.75);
        const float2 cell = floor(grid);
        const float2 within = grid - cell;
        const float upper = step(1.0, within.x + within.y);
        const float3 corner_weights = (upper == 0.0) ? float3(1.0 - within.x - within.y, within) : float3(within.x + within.y - 1.0, 1.0 - within.yx);
        const float2 corners[3] = { cell + upper, cell + float2(1.0, 0.0), cell + float2(0.0, 1.0) };
        const float2 grad_dx = mul(turn, uv_ddx) / waves.z;
        const float2 grad_dy = mul(turn, uv_ddy) / waves.z;
        float2 slope = 0.0;
        [unroll]
        for (int corner = 0; corner < 3; ++corner) {
          const float2 offset = frac(sin(mul(float2x2(127.1, 311.7, 269.5, 183.3), corners[corner])) * 43758.5453);
          const float4 corner_gradient = gradient_texture.SampleGrad(g_samplerAnisotropic_Wrap, copy_uv + offset, grad_dx, grad_dy);
          slope += corner_gradient.xy * corner_weights[corner];
          if (index == 0) crests += (corner_gradient.zw - OCEAN_CREST_MEAN) * corner_weights[corner];
        }
        const float norm_weight = length(corner_weights);
        if (index == 0) crests = OCEAN_CREST_MEAN + crests / norm_weight;
        slope = mul(slope, turn) / (two_texels * norm_weight);
        const float variance = wave_variance / (1.0 + pow(copy_footprint / 0.14, 1.35));
        copies_slope += slope * amount;
        hidden -= variance * amount * amount;
        glint_slope += slope * glint_amount;
        glint_hidden -= variance * glint_amount * glint_amount;
      }
    }
    const float hidden_slope = sqrt(max(hidden, WATER_LEAST_VARIANCE));
    // At low grazing angles waves hide their far sides, biasing visible slopes toward the eye.
    const float lean_root = rise * rise + TWO_OVER_PI * unshown;
    const float lean = unshown / sqrt(lean_root);
    const float narrowing = sqrt(1.0 - (1.0 - TWO_OVER_PI) * unshown / lean_root);
    const float4 patch_gradient = gradient_texture.Sample(g_samplerLinear_Wrap, uv);
    const float2 patch_slope = patch_gradient.xy / two_texels * patch_amount;
    crests = lerp(lerp(OCEAN_CREST_MEAN, crests, saturate(2.0 - 2.0 * footprint)), patch_gradient.zw, patch_share);
    const float2 lean_bias = toward_eye * lean;
    const float2 sea_slope = patch_slope + copies_slope + lean_bias + toward_eye * (dot(copies_slope, toward_eye) * (narrowing - 1.0));

    // Sun shadow past the cascades from the panorama shadow map.
    const float3 shadow_place = SeaShadowPosition(world_position.xyz, sun_direction);
    const float2 shadow_corner = floor(shadow_place.xy - 0.5);
    const float2 shadow_blend = shadow_place.xy - 0.5 - shadow_corner;
    const float4 stored_shadow = sea_shadow.GatherRed(g_samplerPoint_Clamp, (shadow_corner + 1.0) / float(SEA_SHADOW_TEXELS));
    const float4 in_sun = float4(stored_shadow <= 0.0 || stored_shadow < shadow_place.z + 2.0);
    float sunlit = lerp(lerp(in_sun.w, in_sun.z, shadow_blend.x), lerp(in_sun.x, in_sun.y, shadow_blend.x), shadow_blend.y);
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    sunlit = shadow_rate * lerp(1.0, sunlit, PastCascades(view_z));
#endif
    // Camera-invariant under-deck sky visibility combined gently with sun occlusion.
    const float deck_sky_vis = OceanDeckSkyVisibility(world_position.xz);
    const float sky_share = deck_sky_vis * (0.85 + 0.15 * sunlit);

    // Sky reflection over 4 unresolved-slope facets with exact 2x mirror lobe width.
    float3 reflected = 0.0;
    float reflectance = 0.0;
    const float eye_masking = 1.0 + WaveMasking(rise, total_variance);
    const float4 facet_offsets = float4(-1.271, -0.325, 0.325, 1.271);
    const float sky_mip = clamp(log2(max(2.0 * hidden_slope, eye_mirror_footprint) * SKY_TEXELS_PER_RADIAN), 0.0, 8.0);
    [unroll]
    for (int side = 0; side < 4; ++side) {
      const float2 facet_slope = sea_slope + toward_eye * (hidden_slope * narrowing * facet_offsets[side]);
      const float3 facet = normalize(float3(facet_slope.x, 1.0, facet_slope.y));
      const float share = 0.25 * WaterReflectance(saturate(dot(facet, -eye_direction)));
      float3 facet_mirror = reflect(eye_direction, facet);
      facet_mirror.y = max(facet_mirror.y, 1e-3);
      const float passed = eye_masking / (eye_masking + WaveMasking(facet_mirror.y / max(length(facet_mirror.xz), 1e-3), total_variance));
      const float3 sky = sky_environment.SampleLevel(g_samplerAnisotropic_Clamp, SkyEnvironmentUv(normalize(facet_mirror)), sky_mip).rgb;
      reflected += sky * share * lerp(WAVE_SECOND_BOUNCE, 1.0, passed);
      reflectance += share;
    }

#if OCEAN_KIND != OCEAN_FILL
    // Macro-plane Hi-Z screen reflection sampled from the confidence-weighted
    // prefiltered HDR pyramid, with gentle wave-slope vertical distortion.
    float debug_hit_confidence = 0.0;
    uint refl_width, refl_height;
    ocean_reflection_pyramid.GetDimensions(refl_width, refl_height);
    if (refl_width > 0u) {
      uint2 grid;
      depth_texture.GetDimensions(grid.x, grid.y);
      uint2 pyramid_size;
      uint pyramid_levels;
      depth_pyramid.GetDimensions(0u, pyramid_size.x, pyramid_size.y, pyramid_levels);
      const float3 macro_normal = normalize(float3(sea_slope.x * 0.06, 1.0, sea_slope.y * 0.06));
      float3 macro_mirror = reflect(eye_direction, macro_normal);
      macro_mirror.y = max(macro_mirror.y, 0.01);
      const float3 origin_view = mul(float4(world_position.xyz - g_psScene.m_eyepos.xyz, 0.0), g_psScene.m_view).xyz;
      const float3 dir_view = mul(float4(macro_mirror, 0.0), g_psScene.m_view).xyz;
      const float4 start_clip = mul(float4(origin_view, 1.0), g_psScene.m_projection);
      const float4 dir_clip = mul(float4(dir_view, 0.0), g_psScene.m_projection);
      const float ray_dir_fade = smoothstep(-0.05, 0.35, dir_clip.w);
      const float near_depth = g_psScene.m_projectionParam.z / (1.0 - g_psScene.m_projectionParam.w);
      float ray_length = 2500.0;
      if (dir_clip.w < 0.0) ray_length = min(ray_length, (start_clip.w - near_depth * 1.01) / -dir_clip.w);
      if (ray_dir_fade > 1e-4 && ray_length > 0.0 && start_clip.w > 0.0) {
        const float4 end_clip = start_clip + dir_clip * ray_length;
        DepthTraceRay ray;
        ray.size = g_psSystem.m_renderInfo.xy;
        ray.start = (start_clip.xy / start_clip.w * float2(0.5, -0.5) + 0.5) * ray.size;
        ray.end = (end_clip.xy / end_clip.w * float2(0.5, -0.5) + 0.5) * ray.size;
        ray.inverse_start = 1.0 / start_clip.w;
        ray.inverse_end = 1.0 / end_clip.w;
        ray.grid = int2(grid);
        ray.maximum_level = all(pyramid_size == max(grid >> 1u, 1u)) ? int(pyramid_levels) : 0;
        ray.maximum_steps = 80u;
        ray.depth_scale = g_psScene.m_projectionParam.z;
        ray.depth_offset = g_psScene.m_projectionParam.w;
        ray.thickness = 0.45;
        ray.footprint = 1.0 + 2.0 / (ray.size.y * abs(g_psScene.m_projection[1][1]));
        ray.receiver = int2(position.xy);
        DepthTraceResult trace_result;
        if (TraceDepth(ray, trace_result)) {
          const float hit_view_z = g_psScene.m_projectionParam.z / (trace_result.raw_depth - g_psScene.m_projectionParam.w);
          const float2 hit_clip = ScreenToClipCoordinate(trace_result.position - 0.5) - g_psScene.m_cameraCenterOffset.xy;
          const float3 hit_view_pos = ReconstructViewPos2(hit_clip, trace_result.raw_depth, g_psScene.m_projectionParam);
          const float3 hit_world_pos = g_psScene.m_eyepos.xyz + RotateToWorld(hit_view_pos);
          const float depth_order_fade = smoothstep(view_z - 1.0, view_z + 1.5, hit_view_z);
          const float near_railing_fade = max(smoothstep(8.0, 15.0, hit_view_z), 1.0 - smoothstep(2.0, 4.5, hit_world_pos.y - world_position.y));
          const float hit_validity = depth_order_fade * near_railing_fade;
          if (hit_validity > 1e-4) {
            const float hit_distance = length(hit_world_pos - world_position.xyz);
            const float2 slope_delta = sea_slope - macro_normal.xz;
            const float perturb_scale = saturate(hit_distance / max(view_z, 10.0));
            const float2 perturb_px = clamp(slope_delta * (0.04 * ray.size.y * perturb_scale), -0.06 * ray.size.y, 0.06 * ray.size.y);
            const float2 sample_px = clamp(trace_result.position + float2(perturb_px.x * 0.35, perturb_px.y), 0.5, ray.size - 0.5);
            const float stretch = 1.0 / max(-eye_direction.y, 0.08);
            const float cone_px = clamp(hidden_slope * 2.0 * ray.size.y * saturate(hit_distance / max(hit_view_z, 1.0)), 1.0, 24.0);
            const float mip_level = clamp(log2(max(cone_px * 0.5, 1.0)), 0.0, 5.0);
            const float2 tap_spread = float2(cone_px * 0.35, min(cone_px * 0.25 * stretch, 0.04 * ray.size.y));
            float3 sum_rgb = 0.0;
            float sum_a = 0.0;
            [unroll]
            for (int tap = 0; tap < 4; ++tap) {
              const float2 tap_px = clamp(sample_px + OCEAN_FOOTPRINT_TAPS[tap] * tap_spread, 0.5, ray.size - 0.5);
              const float4 held = ocean_reflection_pyramid.SampleLevel(g_samplerLinear_Clamp, ViewToTextureCoordinate(tap_px / ray.size), mip_level);
              sum_rgb += held.rgb * held.a;
              sum_a += held.a;
            }
            const float sampled_alpha = sum_a * 0.25;
            if (sampled_alpha > 1e-4) {
              float3 hit_radiance = sum_rgb / sum_a;
              // Fade distant reflected geometry smoothly toward the sky reflection in fog/sandstorms.
              const float fog_ext = (view_z > 1.0 && fog.a > 1e-4 && fog.a < 0.999) ? pow(saturate(fog.a), hit_distance / view_z) : 1.0;
              const float3 sky_avg = reflected / max(reflectance, 1e-4);
              hit_radiance = lerp(sky_avg, hit_radiance, fog_ext);
              const float top_y = min(trace_result.position.y, sample_px.y);
              const float bottom_y = min(ray.size.y - trace_result.position.y, ray.size.y - sample_px.y);
              const float side_x = min(min(trace_result.position.x, ray.size.x - trace_result.position.x),
                                       min(sample_px.x, ray.size.x - sample_px.x));
              const float edge_top = smoothstep(0.0, 0.24 * ray.size.y, top_y);
              const float edge_bottom = smoothstep(0.0, 0.10 * ray.size.y, bottom_y);
              const float edge_x = smoothstep(0.0, 0.12 * ray.size.x, side_x);
              const float edge_fade = edge_top * edge_bottom * edge_x;
              const float silhouette_alpha = sampled_alpha * smoothstep(0.05, 0.55, sampled_alpha);
              const float hit_confidence = edge_fade * ray_dir_fade * hit_validity * silhouette_alpha;
              debug_hit_confidence = hit_confidence;
              reflected = lerp(reflected, hit_radiance * reflectance, hit_confidence);
            }
          }
        }
      }
    }
#endif

    // Unbiased Cox-Munk sun/moon glitter with Tokuyoshi-Kaplanyan pixel-footprint
    // slope variance so near-field ripples sparkle sharply without far-field aliasing.
    const float3 glint_facet = normalize(sun_direction - eye_direction);
    const float glint_rise = max(glint_facet.y, 0.01);
    const float2 resolved_glint_slope = patch_slope + glint_slope;
    const float2 glint_offset = glint_facet.xz / glint_rise - resolved_glint_slope;
    const float2 glint_slope_dx = ddx(resolved_glint_slope);
    const float2 glint_slope_dy = ddy(resolved_glint_slope);
    const float glint_pixel_variance = min(0.125 * (dot(glint_slope_dx, glint_slope_dx) + dot(glint_slope_dy, glint_slope_dy)), 0.045);
    const float glint_variance = max(glint_hidden + glint_pixel_variance, WATER_LEAST_VARIANCE);
    const float facing = dot(patch_slope, toward_eye) - rise;
    const float in_view = 0.5 * (facing + sqrt(facing * facing + TWO_OVER_PI * unshown)) * level_length;
    const float sun_level = max(length(sun_direction.xz), 1e-3);
    const float sun_masking = WaveMasking(max(sun_direction.y, 1e-3) / sun_level, total_variance);
    const float glint_passed = eye_masking / (eye_masking + sun_masking);
    const float3 specular = sun_color * (sunlit * saturate(4.0 * day_and_night * day_and_night) * glint_passed * SunReflection(glint_rise, dot(glint_offset, glint_offset), glint_variance, max(in_view, 1.0e-3), saturate(dot(glint_facet, sun_direction))));

    // Sunlight in the water, gated smoothly near the horizon.
    const float sun_above = smoothstep(-0.02, 0.02, sun_direction.y);
    const float3 sun_in_water = sun_color * (sunlit * sun_above / (1.0 + sun_masking));
    const float face_rise = sun_direction.y - dot(sea_slope, sun_direction.xz);
    const float face_light = 0.5 * (face_rise + sqrt(face_rise * face_rise + TWO_OVER_PI * hidden * sun_level * sun_level));
    const float toward_sun = 0.5 + 0.5 * dot(eye_direction, sun_direction);
    const float through = toward_sun * toward_sun * sqrt(saturate(sun_direction.y));
    const float3 sky_light = SkyLevelLight(sky_level) * sky_share;

    float breaking = (crests.y + 0.15 * saturate(crests.x - 1.0)) * smoothstep(0.2, 0.8, noise.z) - lerp(OCEAN_FOAM_THRESHOLDS.x, OCEAN_FOAM_THRESHOLDS.y, foam_amount);
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    // True waterline contact foam around pillars at all distances (including < 50 m).
    float water_contact = (raw_depth_here > 0.0) ? saturate(1.0 - max(scene_z_here - view_z, 0.0) / 3.5) : 0.0;
    const float up_raw_depth = depth_texture.Load(int3(clamp(int2(pixel) + int2(0, -2), 0, int2(g_psSystem.m_renderInfo.xy) - 1), 0)).x;
    if (up_raw_depth > 0.0) {
      const float up_z = g_psScene.m_projectionParam.z / (up_raw_depth - g_psScene.m_projectionParam.w);
      water_contact = max(water_contact, 0.65 * saturate(1.0 - abs(up_z - view_z) / 2.5));
    }
    breaking += 0.35 * water_contact;
#endif
    const float foamy = saturate(breaking / 0.7);
    const float2 foam_place = uv * 3.56 + perlin_movement * foam_velocity * 2.0;
    const float froth = noise_texture.Sample(g_samplerAnisotropic_Wrap, float2(dot(foam_place, float2(2.48, -1.86)), dot(foam_place, float2(1.86, 2.48)))).z;
    const float lace = lerp(noise_texture.Sample(g_samplerAnisotropic_Wrap, foam_place).z, froth, 0.3);
    float cover = lerp(0.97 * smoothstep(0.22, 1.18, foamy), smoothstep(1.0 - foamy, 1.6 - foamy, lace), saturate(1.5 - 30.0 * footprint));
    cover = lerp(lerp(OCEAN_FOAM_COVERS.x, OCEAN_FOAM_COVERS.y, foam_amount), cover, saturate(2.0 - 2.0 * footprint));
    const float bubbles = saturate((breaking + 0.05) / 0.5);
    lit = (OCEAN_BODY_COLOR + OCEAN_BUBBLE_COLOR * bubbles * bubbles) * (sky_light + sun_in_water * 0.75 * face_light)
          + OCEAN_THROUGH_COLOR * sun_in_water * through * (0.27 + 1.48 * crests.x);
    lit = lit * (1.0 - reflectance) + reflected * sky_share + specular;
    lit = lerp(lit, OCEAN_FOAM_COLOR * (0.5 + 0.86 * froth) * (sky_light + sun_in_water * face_light), cover);

    if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 0.5 && CUSTOM_MGSV_WATER_DEBUG_VIEW < 1.5) {
#if OCEAN_KIND != OCEAN_FILL
      lit = lerp(float3(0.0, 0.15, 0.55) / CUSTOM_POST_SCENE_EXPOSURE_SCALE, reflected / max(reflectance, 1e-4), debug_hit_confidence);
#else
      lit = float3(0.0, 0.15, 0.55) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
#endif
    } else if (CUSTOM_MGSV_WATER_DEBUG_VIEW >= 1.5 && CUSTOM_MGSV_WATER_DEBUG_VIEW < 2.5) {
      lit = deck_sky_vis.xxx * 0.5 / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    }
  }
  lit = EncodeSrgb(ApplyTppTonemap(lit * fog.w + fog.xyz, tonemap_param));

#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  const float alpha = saturate((scene_z_here - view_z) / 2.0f);
#else
  const float alpha = far_rate;
#endif
  output0 = float4(lit * alpha, alpha);
  output1 = output0;
  if (alpha > 0.5f) {
    surface_record[uint2(position.xy)] = float4(0.0f, 0.0f, position.z, 1.0f);
  }
}

#endif  // SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_
