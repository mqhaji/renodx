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
// Water on Enhanced, in the presented main view with Sky on Enhanced: real
// water's color and foam under the sun's or moon's light and the sky's, in place
// of the game's fixed colors. The sea reflects the sky environment map, and what
// the screen has shown in front of it, by Fresnel's equations; one slope
// variance drives that, the sun's glitter and the light in the water. DESIGN,
// Water, has the reasons and what was tried.

#include "../atmosphere/clouds/cloud_shadow.hlsli"
#include "../shared.h"
#include "../sky/atmosphere.hlsli"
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
// The variances of the slopes along any direction: the patch's waves, and the
// ripples on them, with those that no copy below holds.
static const float OCEAN_WAVE_VARIANCE = 0.16 * 0.16;
static const float OCEAN_RIPPLE_VARIANCE = 0.057 * 0.057;
static const float OCEAN_SLOPE_VARIANCE = OCEAN_WAVE_VARIANCE + OCEAN_RIPPLE_VARIANCE;
// What a wave shows that stands in the way of another's reflection, as a share
// of what that would reflect (DESIGN, Water).
static const float WAVE_SECOND_BOUNCE = 0.3;
// The mean of the patch's crest mask and of its foam mask.
static const float OCEAN_CREST_MEAN = 0.31;
// Copies of the patch that do not repeat: the cosine and sine of each copy's
// turn, its size, and the share of the patch's slopes it adds. The first takes
// over where the game fades the patch out, so that the far waves match the near
// ones. The others are ripples, which break up the long crests.
static const int OCEAN_COPIES = 3;
static const float4 OCEAN_WAVE_COPIES[OCEAN_COPIES] = {
  float4(1.0, 0.0, 1.0, 1.0),
  float4(0.857, 0.515, 0.37, 0.25),
  float4(0.766, -0.643, 0.17, 0.11),
};

// How much of the slopes' variance that nothing else shows goes into the two
// ripples for the sun's reflection, which then breaks up into glitter.
static const float GLITTER_SHARE = 0.96;

// How wide a ray through the cover is over its length, for a reflection and for
// the light from all of the sky, and how thick what the cover holds is taken
// to be.
static const float COVER_RAY_WIDTH = 0.3;
static const float COVER_SKY_WIDTH = 1.2;
static const float COVER_THICKNESS = 25.0;

// t0 is the wave patch's displacement map, which the vertex shader reads.

// The patch's gradient: the slope in xy, z for crest foam and scattered light,
// the foam mask in w.
Texture2D<float4> gradient_texture : register(t1);
Texture2D<float4> whitecap_texture : register(t2);
// The game's first foam texture, read as noise.
Texture2D<float4> noise_texture : register(t3);
Texture2D<float4> normal_detail_texture : register(t4);
Texture2D<float4> foam_texture : register(t5);
// Bound on Enhanced only (AddedInput in water.hpp): the panorama's cover, whose
// texels are the sky environment map's size, the light of what it holds
// (panorama_cover.cs_5_0.hlsl), and the structures' shadow, how far toward the
// sun the last thing in its way is (panorama_shadow.cs_5_0.hlsl).
Texture2D<float4> panorama_cover : register(t24);
Texture2D<float4> cover_light : register(t20);
Texture2D<float> sea_shadow : register(t21);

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
  const float2 uv_ddx = ddx(uv);
  const float2 uv_ddy = ddy(uv);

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
  float3 normal = normalize(float3(gradient.xy, two_texels)).xzy;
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
  lit = specular * saturate(1 - 12 * foam_intensity) + lit;
  if (follows_sky) {
    // The waves' slopes: the patch as far as the game shows it, and the copies.
    const float level_length = max(length(eye_direction.xz), 0.0001);
    const float2 toward_eye = -eye_direction.xz / level_length;
    const float rise = eye_direction.y / level_length;
    const float wave_strength = 1.0 - 0.65 * abs(dot(normalize(g_psMaterial.m_materials[1].xy), toward_eye));
    const float patch_share = saturate(1.0 - (view_z - patch_blend_begin) / patch_blend_end);
    const float patch_amount = wave_strength * patch_share;
    const float footprint = sqrt(max(dot(uv_ddx, uv_ddx), dot(uv_ddy, uv_ddy)));
    // The slopes' variance without the patch's part, and what is left of it
    // that no pixel resolves, which blurs the reflection.
    const float unshown = OCEAN_SLOPE_VARIANCE - OCEAN_WAVE_VARIANCE * patch_amount * patch_amount;
    float hidden = unshown;
    float2 copies_slope = 0.0;
    // The same for the sun's reflection.
    float glint_hidden = unshown;
    float2 glint_slope = 0.0;
    float glitter = 0.0;
    // The crest and foam masks.
    float2 crests = 0.0;
    [unroll]
    for (int index = 0; index < OCEAN_COPIES; ++index) {
      const float4 waves = OCEAN_WAVE_COPIES[index];
      const float2x2 turn = float2x2(waves.x, -waves.y, waves.y, waves.x);
      const float2 copy_uv = mul(turn, uv) / waves.z;
      const float copy_footprint = footprint / waves.z;
      if (index == 1) glitter = sqrt(0.5 * GLITTER_SHARE * hidden / OCEAN_WAVE_VARIANCE);
      // Out where a pixel spans the whole copy.
      const float shown = saturate(2.0 - 2.0 * copy_footprint);
      const float amount = shown * waves.w * (index == 0 ? wave_strength * sqrt(1.0 - patch_share * patch_share) : 1.0);
      const float glint_amount = index == 0 ? amount : shown * glitter;
      // A grid of triangles, 3/4 of the copy to a side. Each corner reads the
      // copy at a random offset, and the three around a point mix at an even
      // strength, so that no repeat shows (Heitz and Neyret 2018).
      const float2 grid = mul(float2x2(1.0, -0.57735, 0.0, 1.1547), copy_uv / 0.75);
      const float2 cell = floor(grid);
      const float2 within = grid - cell;
      const float upper = step(1.0, within.x + within.y);
      const float3 corner_weights = upper == 0.0 ? float3(1.0 - within.x - within.y, within) : float3(within.x + within.y - 1.0, 1.0 - within.yx);
      const float2 corners[3] = { cell + upper, cell + float2(1.0, 0.0), cell + float2(0.0, 1.0) };
      float2 slope = 0.0;
      [unroll]
      for (int corner = 0; corner < 3; ++corner) {
        const float2 offset = frac(sin(mul(float2x2(127.1, 311.7, 269.5, 183.3), corners[corner])) * 43758.5453);
        const float4 corner_gradient = gradient_texture.SampleGrad(g_samplerAnisotropic_Wrap, copy_uv + offset, mul(turn, uv_ddx) / waves.z, mul(turn, uv_ddy) / waves.z);
        slope += corner_gradient.xy * corner_weights[corner];
        if (index == 0) crests += (corner_gradient.zw - OCEAN_CREST_MEAN) * corner_weights[corner];
      }
      if (index == 0) crests = OCEAN_CREST_MEAN + crests / length(corner_weights);
      slope = mul(slope, turn) / (two_texels * length(corner_weights));
      // What filtering over a pixel leaves of the variance, fitted to the
      // patch's gradient.
      const float variance = OCEAN_WAVE_VARIANCE / (1.0 + pow(copy_footprint / 0.14, 1.35));
      copies_slope += slope * amount;
      hidden -= variance * amount * amount;
      glint_slope += slope * glint_amount;
      glint_hidden -= variance * glint_amount * glint_amount;
    }
    const float hidden_slope = sqrt(max(hidden, WATER_LEAST_VARIANCE));
    // At a low angle the waves hide their far sides. The slopes in view then
    // lean toward the eye and vary less along the view, for Gaussian slopes
    // down to a share of 2 - pi / 2 of their variance at the horizon.
    const float lean_root = rise * rise + TWO_OVER_PI * unshown;
    const float lean = unshown / sqrt(lean_root);
    const float narrowing = sqrt(1.0 - (1.0 - TWO_OVER_PI) * unshown / lean_root);
    const float4 patch_gradient = gradient_texture.Sample(g_samplerLinear_Wrap, uv);
    const float2 patch_slope = patch_gradient.xy / two_texels * patch_amount;
    crests = lerp(lerp(OCEAN_CREST_MEAN, crests, saturate(2.0 - 2.0 * footprint)), patch_gradient.zw, patch_share);
    const float2 sea_slope = patch_slope + copies_slope + toward_eye * (lean + dot(copies_slope, toward_eye) * (narrowing - 1.0));

    // How much of the sky shows past the structures around the sea, and the light
    // of what hides it, from the panorama's cover: two rays for the flatter and
    // the steeper facets below, which follow the waves by a third only to keep a
    // structure's edge whole, and one straight up, as wide as the sky, for the
    // light on the sea.
    float3 sky_seen = 1.0;
    float3 structure_light[2] = { (float3)0.0, (float3)0.0 };
    const float3 from_eye = world_position.xyz - g_psScene.m_eyepos.xyz;
    [unroll]
    for (int ray = 0; ray < 3; ++ray) {
      const float2 ray_slope = toward_eye * (OCEAN_SLOPE_VARIANCE / sqrt(rise * rise + TWO_OVER_PI * OCEAN_SLOPE_VARIANCE) + (ray == 0 ? -0.1 : 0.1)) + 0.35 * (sea_slope - toward_eye * lean);
      float3 ray_direction = reflect(eye_direction, normalize(float3(ray_slope.x, 1.0, ray_slope.y)));
      ray_direction.y = max(ray_direction.y, 0.02);
      ray_direction = ray == 2 ? float3(0.0, 1.0, 0.0) : normalize(ray_direction);
      const float ray_texels = SKY_TEXELS_PER_RADIAN * (ray == 2 ? COVER_SKY_WIDTH : COVER_RAY_WIDTH);
      float3 hidden_at = 0.0;
      [unroll]
      for (int tap = 0; tap < 9; ++tap) {
        const float travel = 3.0 * pow(1.7, float(tap));
        const float3 reached = from_eye + ray_direction * travel;
        const float reached_distance = length(reached);
        const float2 cover = panorama_cover.SampleLevel(g_samplerAnisotropic_Clamp, (SkyEnvironmentUv(reached) - 0.5) / PANORAMA_COVER_SPAN + 0.5, log2(max(ray_texels * travel / reached_distance, 1.0))).xy;
        const float behind = reached_distance - cover.x / max(cover.y, 1e-6);
        const float soft_edge = 0.4 * travel;
        const float hidden_here = sky_seen[ray] * cover.x * saturate(behind / soft_edge + 1.0) * saturate((COVER_THICKNESS - behind) / soft_edge + 1.0);
        sky_seen[ray] -= hidden_here;
        hidden_at += reached * hidden_here;
      }
      if (ray < 2) {
        // Read once, at the mean of where the ray was hidden.
        hidden_at /= max(1.0 - sky_seen[ray], 1e-3);
        const float4 light = cover_light.SampleLevel(g_samplerAnisotropic_Clamp, (SkyEnvironmentUv(hidden_at + float3(0.0, 1e-4, 0.0)) - 0.5) / PANORAMA_COVER_SPAN + 0.5, log2(max(ray_texels * length(hidden_at - from_eye) / max(length(hidden_at), 1e-3), 1.0)));
        structure_light[ray] = light.rgb / max(light.a, 1e-3) * SeaPanoramaLight(sky_level);
      }
    }
    // The sun's shadow past the cascades, from the structures' map, four texels
    // blended. Unbound it shades nothing. The waves reach about a unit over and
    // under the level sea.
    const float3 shadow_place = SeaShadowPosition(world_position.xyz, sun_direction);
    const float2 shadow_corner = floor(shadow_place.xy - 0.5);
    const float2 shadow_blend = shadow_place.xy - 0.5 - shadow_corner;
    const float4 in_sun = sea_shadow.GatherRed(g_samplerPoint_Clamp, (shadow_corner + 1.0) / float(SEA_SHADOW_TEXELS)) < shadow_place.z + 2.0;
    float sunlit = lerp(lerp(in_sun.w, in_sun.z, shadow_blend.x), lerp(in_sun.x, in_sun.y, shadow_blend.x), shadow_blend.y);
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    sunlit = shadow_rate * lerp(1.0, sunlit, PastCascades(view_z));
#endif

    // The reflection: the mean over four facets, a quarter of the unresolved
    // slopes each. The waves' slopes leave out the detail map, whose tiling
    // shows as a weave in a reflection. Where other waves hide what a facet in
    // sight reflects, more so the lower it is, they show little of its light.
    float3 reflected = 0.0;
    float reflectance = 0.0;
    const float eye_masking = 1.0 + WaveMasking(rise, OCEAN_SLOPE_VARIANCE);
    // The means of a normal distribution's quarters.
    const float4 facet_offsets = float4(-1.271, -0.325, 0.325, 1.271);
    [unroll]
    for (int side = 0; side < 4; ++side) {
      const float2 facet_slope = sea_slope + toward_eye * (hidden_slope * narrowing * facet_offsets[side]);
      const float3 facet = normalize(float3(facet_slope.x, 1.0, facet_slope.y));
      const float share = 0.25 * WaterReflectance(saturate(dot(facet, -eye_direction)));
      float3 facet_mirror = reflect(eye_direction, facet);
      facet_mirror.y = max(facet_mirror.y, 1e-3);
      const float passed = eye_masking / (eye_masking + WaveMasking(facet_mirror.y / max(length(facet_mirror.xz), 1e-3), OCEAN_SLOPE_VARIANCE));
      const float3 sky = sky_environment.SampleLevel(g_samplerAnisotropic_Clamp, SkyEnvironmentUv(normalize(facet_mirror)), log2(hidden_slope * SKY_TEXELS_PER_RADIAN)).rgb;
      reflected += lerp(structure_light[side / 2], sky, sky_seen[side / 2]) * share * lerp(WAVE_SECOND_BOUNCE, 1.0, passed);
      reflectance += share;
    }

    // The sun's or moon's reflection, which the map leaves out, off the share of
    // the same slopes that the waves hide from neither the eye nor the light. It
    // is out from sunset until the light is the moon's, as the game's is.
    const float3 glint_facet = normalize(sun_direction - eye_direction);
    const float glint_rise = max(glint_facet.y, 0.01);
    const float2 glint_offset = glint_facet.xz / glint_rise - patch_slope - glint_slope;
    // The surface in view over the level sea's, at the patch's slope here.
    const float facing = dot(patch_slope, toward_eye) - rise;
    const float in_view = 0.5 * (facing + sqrt(facing * facing + TWO_OVER_PI * unshown)) * level_length;
    const float sun_level = max(length(sun_direction.xz), 1e-3);
    const float sun_masking = WaveMasking(max(sun_direction.y, 1e-3) / sun_level, OCEAN_SLOPE_VARIANCE);
    const float glint_passed = eye_masking / (eye_masking + sun_masking);
    specular = sun_color * (sunlit * saturate(4.0 * day_and_night * day_and_night) * glint_passed * SunReflection(glint_rise, dot(glint_offset, glint_offset), max(glint_hidden, WATER_LEAST_VARIANCE), in_view, saturate(dot(glint_facet, sun_direction))));

    // The sun's light in the water: what each wave's face takes in, and what
    // comes through the waves toward the eye, more at the crests. The weights are
    // fitted to sunlight traced through the patch.
    const float3 sun_in_water = sun_color * sunlit / (1.0 + sun_masking);
    const float face_rise = sun_direction.y - dot(sea_slope, sun_direction.xz);
    const float face_light = 0.5 * (face_rise + sqrt(face_rise * face_rise + TWO_OVER_PI * hidden * sun_level * sun_level));
    const float toward_sun = 0.5 + 0.5 * dot(eye_direction, sun_direction);
    const float through = toward_sun * toward_sun * sqrt(saturate(sun_direction.y));
    const float3 sky_light = SkyLevelLight(sky_level) * sky_seen.z;
    // Foam lies where the game's masks and noise put it, and wears from a dense
    // cover to lace: the noise texture, a photo of foam, at two real sizes shows
    // where it is brighter than the foam is worn. Past what a pixel resolves the
    // mean cover stands in.
    float breaking = (crests.y + 0.15 * saturate(crests.x - 1.0)) * smoothstep(0.2, 0.8, noise.z) - lerp(OCEAN_FOAM_THRESHOLDS.x, OCEAN_FOAM_THRESHOLDS.y, foam_amount);
#if OCEAN_KIND == OCEAN_HIGH_QUALITY
    breaking += 0.3 * contact;
#endif
    const float foamy = saturate(breaking / 0.7);
    const float2 foam_place = uv * 3.56 + perlin_movement * foam_velocity * 2.0;
    const float froth = noise_texture.Sample(g_samplerAnisotropic_Wrap, float2(dot(foam_place, float2(2.48, -1.86)), dot(foam_place, float2(1.86, 2.48)))).z;
    const float lace = lerp(noise_texture.Sample(g_samplerAnisotropic_Wrap, foam_place).z, froth, 0.3);
    float cover = lerp(0.97 * smoothstep(0.22, 1.18, foamy), smoothstep(1.0 - foamy, 1.6 - foamy, lace), saturate(1.5 - 30.0 * footprint));
    cover = lerp(lerp(OCEAN_FOAM_COVERS.x, OCEAN_FOAM_COVERS.y, foam_amount), cover, saturate(2.0 - 2.0 * footprint));
    // The bubbles reach farther around the breaking crests than the foam.
    const float bubbles = saturate((breaking + 0.05) / 0.5);
    lit = (OCEAN_BODY_COLOR + OCEAN_BUBBLE_COLOR * bubbles * bubbles) * (sky_light + sun_in_water * 0.75 * face_light)
          + OCEAN_THROUGH_COLOR * sun_in_water * through * (0.27 + 1.48 * crests.x);
    lit = lit * (1.0 - reflectance) + reflected + specular;
    lit = lerp(lit, OCEAN_FOAM_COLOR * (0.5 + 0.86 * froth) * (sky_light + sun_in_water * face_light), cover);
  }
  const float4 fog = FogAt(pixel, view_z, true);
  lit = EncodeSrgb(ApplyTppTonemap(lit * fog.w + fog.xyz, tonemap_param));

#if OCEAN_KIND == OCEAN_HIGH_QUALITY
  const float alpha = saturate((SceneViewZ(screen_uv) - view_z) / 2.0f);
#else
  const float alpha = far_rate;
#endif
  output0 = float4(lit * alpha, alpha);
  output1 = output0;
}

#endif  // SRC_GAMES_MGSV_WATER_OCEAN_HLSLI_
