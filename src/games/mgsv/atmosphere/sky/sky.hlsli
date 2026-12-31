// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_HLSLI_

// The sky draw's declarations (Sky_Draw_Tpp and Sky_Draw_TppBaked) and, with
// Sky on Enhanced, the physical sky in place of the game's baked table and
// sprite: the tables computed on D3D12 (atmosphere/sky/runtime.hpp) for the sun
// and the moon at the game's sky levels, which its exposure and far fog are
// authored for, with the sun near its true angular radius (0.0050 rad) and
// the moon at the game's sprite size. The
// weather's flat floor of sky light, horizon lift, far fog, dither and tone map
// stay, and most of its sky color (SkyTint).
#include "../../rendering/game_shader_common.hlsli"
#include "../../tonemap/tonemap.hlsli"
#include "../fog/fog_read.hlsli"
#include "atmosphere.hlsli"

SamplerState inMoonSampler : register(s0);
Texture2D<float4> inMoonTexture : register(t0);
Texture2D<float4> inInscattering : register(t3);
Texture2D<float4> inMesh : register(t8);
Texture2D<float4> g_tex_fog : register(t12);
// Bound by atmosphere/sky/runtime.hpp, or null (sky_view.cs_6_8.hlsl,
// sky_transmittance.cs_6_8.hlsl).
Texture2D<float4> sky_view : register(t4);
Texture2D<float4> sky_mie_view : register(t5);
Texture2D<float4> sky_game_transmittance : register(t6);
Texture2D<float4> sky_values : register(t7);
// The sky environment map (sky_environment.cs_5_0.hlsl), for the Atmosphere Debug View.
Texture2D<float4> sky_environment : register(t9);
// Near-field volumetric shafts and depth (fog/near_field.hpp), bound at t16..t17.
Texture2D<float4> near_fog_resolved : register(t16);
Texture2D<float4> near_fog_depth : register(t17);

// Limb darkening, the cosine at the sun's surface to a power per channel
// (Pierce and Slaughter, in Hestroffer and Magnan 1998, interpolated to the
// channels' wavelengths).
static const float3 SKY_SUN_LIMB = float3(0.376, 0.515, 0.633);
// The moon reflects sunlight a little redder (Jensen et al. 2001), scaled so
// the disc casts the moon's lux.
static const float3 SKY_MOON_COLOR = float3(1.1664, 0.9704, 0.8031);
// The moon's mean scene-referred level relative to diffuse white (independent
// of display peak brightness; GammaControl tone maps it to the display).
static const float SKY_MOON_SCENE_LEVEL = 1.5;
// The share of the moon texture's width its disc covers.
static const float SKY_MOON_TEXTURE_RADIUS = 0.454;

// The disc of the angular radius around the body that casts the lux, darkened
// toward its limb as the cosine of the surface's angle from the view to the
// power limb. It shines through the game's air: a low sun through real air has
// no blue in linear BT.709, so it would clip to yellow, not white. rgb: its
// light on the pixel; a: the share of the pixel it covers.
float4 SkyDisc(float3 view, float3 body, float radius, float camera_radius, float lux, float3 limb, float3 color) {
  // Precise at small angles, unlike acos of the dot product. The edge spans
  // two pixels.
  const float angle = 2.0 * asin(0.5 * length(view - body));
  const float coverage = saturate((radius - angle) / max(2.0 * fwidth(angle), 1e-7) + 0.5);
  if (coverage <= 0.0) return 0.0;
  const float from_center = min(angle / radius, 1.0);
  const float surface_cosine = sqrt(max(1.0 - from_center * from_center, 1e-8));
  const float solid_angle = 2.0 * SKY_PI * (1.0 - cos(radius));
  const float3 transmittance = SkyTransmittance(sky_game_transmittance, g_samplerLinear_Clamp, camera_radius, view.y).rgb;
  // (limb + 2) / 2 keeps the disc's mean radiance at lux over its solid angle.
  return float4(coverage * lux / solid_angle * pow(surface_cosine, limb) * (limb + 2.0) * 0.5 * color * transmittance, coverage);
}

// The values table's flag: zero, or no table bound, draws the game's sky.
bool PhysicalSkyBound() {
  return sky_values.Load(SKY_VALUES_DISCS).w > 0.5;
}

// position, view_ray and sprite are the sky draw's SV_Position, TEXCOORD0 and
// TEXCOORD2.
float4 PhysicalSky(float4 position, float3 view_ray, float4 sprite) {
  const float4 materials[8] = g_psMaterial.m_materials;
  const float2 pixel = position.xy - 0.5;
  const float2 clip = pixel / g_psSystem.m_renderInfo.xy * float2(2, -2) + float2(-1, 1);

  const float3 view = SkyLiftedView(normalize(view_ray), materials, g_psScene.m_eyepos.y);
  const float2 discs_lux = sky_values.Load(SKY_VALUES_DISCS).xy;
  const float camera_radius = sky_values.Load(SKY_VALUES_SUN).w;
  const float3 toward_sun = sky_values.Load(SKY_VALUES_SUN).xyz;
  const float3 toward_moon = -toward_sun;
  const float3 tint = SkyTint(sky_values, materials);
  const float3 sky = SkyRadiance(sky_view, sky_mie_view, sky_values, g_samplerLinear_Clamp, materials[7].x, view, true);

  // The moon's photo, normalized to its mean, on a disc facing the camera
  // with the sky's up at the top; read only near the disc.
  const float3 right = normalize(cross(float3(0, 1, 0), toward_moon));
  const float2 photo_uv = 0.5 + float2(dot(view, right), -dot(view, cross(toward_moon, right))) * (SKY_MOON_TEXTURE_RADIUS / SKY_MOON_RADIUS);
  const float2 photo_dx = ddx(photo_uv);
  const float2 photo_dy = ddy(photo_uv);
  float albedo = 1.0;
  [branch]
  if (dot(view, toward_moon) > cos(2.0 * SKY_MOON_RADIUS)) {
    const float3 photo = inMoonTexture.SampleGrad(inMoonSampler, photo_uv, photo_dx, photo_dy).rgb;
    const float3 photo_mean = inMoonTexture.SampleLevel(inMoonSampler, float2(0.5, 0.5), 16).rgb;
    albedo = dot(photo, float3(0.2126, 0.7152, 0.0722)) / max(dot(photo_mean, float3(0.2126, 0.7152, 0.0722)), 1e-4);
  }
  const float4 sun_disc = SkyDisc(view, toward_sun, SKY_SUN_RADIUS, camera_radius, discs_lux.x, SKY_SUN_LIMB, 1.0);
  // Full: the game's date is a day before a full moon. At full phase the
  // Lommel-Seeliger law gives an even disc. Exposed for the night, the moon is
  // tens of thousands of times diffuse white; the eye adapts to it and sees its
  // markings, so its mean is held to a fixed scene-referred level independent
  // of display peak brightness.
  const float4 moon_disc = SkyDisc(view, toward_moon, SKY_MOON_RADIUS, camera_radius, discs_lux.y * albedo, 0.0, SKY_MOON_COLOR);
  const float moon_target_unexposed = SKY_MOON_SCENE_LEVEL / max(CUSTOM_TRUE_EXPOSURE(g_psScene.m_exposure.z), 1e-20);
  const float moon_shown = min(1.0, moon_target_unexposed * 2.0 * SKY_PI * (1.0 - cos(SKY_MOON_RADIUS)) / max(discs_lux.y, 1e-20));

  // What the game shows of its sun and moon sprite (sprite.a: about 1 less the
  // weather's cloudiness, and 0 between the sun's last light and the moon's
  // first), its far fog and the clouds drawn later
  // (atmosphere/clouds/cloud_blend.hlsli) pass the discs as beams. Clouds keep
  // the eighth-power beam rule so closed skies hide the sun; clear horizon fog
  // uses Beer-Lambert transmission with a smooth cutoff below 0.25 so low suns
  // retain true physical HDR contrast while dense fog still extinguishes them.
  const float4 fog = FogVolumeSample(g_tex_fog, g_samplerLinear_Clamp, clip * float2(0.0146484375, 0.123046875) + float2(0.984375, 0.875));
  const float fog_amount = SkyFogAmount(materials, view);
  uint near_w = 0u, near_h = 0u;
  near_fog_resolved.GetDimensions(near_w, near_h);
  float3 air;
  float passed;
  if (near_w > 0u && near_h > 0u && CUSTOM_FOG_NEAR_FIELD_ACTIVE) {
    const float z_max = FogNearFieldMaxDepthRead(g_psScene.m_fogParam[1].x);
    const float2 sky_uv = pixel / g_psSystem.m_renderInfo.xy;
    const float4 near_f = SampleNearFieldFog(near_fog_resolved, near_fog_depth, g_samplerLinear_Clamp, sky_uv, z_max, true, z_max);
    if (CUSTOM_ATMOSPHERE_DEBUG_VIEW == 4.0) {
      air = near_f.rgb;
      passed = 0.0;
    } else {
      const float4 vol_z0 = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip, z_max, g_psScene.m_fogParam[1].xy, true);
      const float4 vol_far = float4(fog.rgb * g_psScene.m_fogParam[1].y, fog.a);
      const float4 stitched = StitchNearAndFarFog(near_f, vol_far, vol_z0, fog_amount);
      passed = stitched.a;
      air = min(sky * g_psScene.m_exposure.z, 65504.0) * tint * passed + stitched.rgb;
    }
  } else {
    passed = 1.0 - (1.0 - fog.a) * fog_amount;
    air = min(sky * g_psScene.m_exposure.z, 65504.0) * tint * passed + fog.rgb * (g_psScene.m_fogParam[1].y * fog_amount);
  }
  const float beam_transmittance = SkyBeamShare(sprite.a) * saturate(passed) * smoothstep(0.0, 0.25, passed);
  const float3 sun_tinted = sun_disc.rgb * (g_psScene.m_exposure.z * beam_transmittance) * tint;
  const float3 moon_tinted = moon_disc.rgb * (moon_shown * g_psScene.m_exposure.z * beam_transmittance) * tint;
  // Hue-preserving proportional FP16 clamp after tint (including air so
  // prepare_reconstruction's 65504 Decode cap never per-channel clips sunset reds).
  const float3 raw_total = air + sun_tinted + moon_tinted;
  const float fp16_scale = min(1.0, 65504.0 / max(max(raw_total.r, max(raw_total.g, raw_total.b)), 1e-20));
  float3 color = raw_total * fp16_scale;
  // Jitter-free disc-mean headroom for FP16-clipped solar pixels so subpixel
  // jitter at occluder edges cannot strobe bloom energy across the sun limb.
  const float sun_solid_angle = 2.0 * SKY_PI * (1.0 - cos(SKY_SUN_RADIUS));
  const float3 sun_mean_transmittance = SkyTransmittance(sky_game_transmittance, g_samplerLinear_Clamp, camera_radius, max(toward_sun.y, 0.0)).rgb;
  const float3 sun_mean_tinted = (discs_lux.x / sun_solid_angle) * sun_mean_transmittance * (g_psScene.m_exposure.z * beam_transmittance) * tint;
  const float sun_mean_peak = max(sun_mean_tinted.r, max(sun_mean_tinted.g, sun_mean_tinted.b));
  const float sun_disc_headroom = (sun_disc.a > 0.0) ? max(1.0, sun_mean_peak / 65504.0) : 1.0;
  const float moon_raw_sum = dot(moon_disc.rgb * (g_psScene.m_exposure.z * beam_transmittance) * tint, 1.0);
  const float moon_shown_sum = dot(moon_tinted * fp16_scale, 1.0);
  const float moon_headroom = (moon_disc.a > 0.0) ? min(moon_raw_sum / max(moon_shown_sum, 1e-20), 65504.0) : 1.0;
  const float beam_headroom = min(max(sun_disc_headroom, moon_headroom), 65504.0);
  float beams_share = (1.0 - saturate(dot(air * fp16_scale, 1.0) / max(dot(color, 1.0), 1e-20))) * max(beam_headroom, 1.0);

  // The Atmosphere Debug View: the environment map along the view, which should match
  // the sky without its discs, and the whole map in the corner.
  if (CUSTOM_ATMOSPHERE_DEBUG_VIEW == 5.0) {
    const float2 corner = pixel / 512.0;
    color = sky_environment.SampleLevel(g_samplerLinear_Clamp, all(corner < 1.0) ? corner : SkyEnvironmentUv(view), 0).rgb;
    beams_share = 0.0;
  }

  // The game's 8x8 dither is kept only without temporal reconstruction, which
  // would take its fixed pattern for detail.
  if (CUSTOM_RECONSTRUCTION_MODE == 0.0) {
    color += (inMesh.Sample(g_samplerPoint_Wrap, frac(pixel * 0.125)).x - 0.5) / 128;
  }

  color = ApplyTppTonemap(color, materials[1].xyz);
  // Alpha is 0 from the game's sky; here it is minus the beams' share.
  return float4(renodx::color::srgb::Encode(color), -min(beams_share, 65504.0));
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_SKY_SKY_HLSLI_
