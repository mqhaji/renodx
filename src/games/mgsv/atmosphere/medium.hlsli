// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_MEDIUM_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_MEDIUM_HLSLI_

// Shared atmosphere medium math for the fog volume and the sky environment map.
// Pure helper header with no cbuffer register bindings so sky/ and fog/ do not
// include each other.

#include "./sky/atmosphere.hlsli"

// How far the sun draw's light is the fog's, which its shadow maps, the
// clouds' shadow and its color apply to. Around dawn and dusk the sun draw
// lights from one body (the moon, or a sun the engine holds well above the
// horizon) while the fog is lit from another direction (the rising or setting
// sun). 1 while the two directions are within 30 degrees, 0 beyond 45 and
// without a sun draw.
float AtmosphereLightsMatch(bool has_shadow_maps, float3 toward_fog_light, float3 toward_map_light) {
  return has_shadow_maps ? smoothstep(0.7071, 0.8660, dot(toward_fog_light, toward_map_light)) : 0.0;
}

// The share of the fog's sun light that shadows take: the light the game puts
// on surfaces (surface_light: the sun draw's color, an irradiance over pi, at
// the fog's exposure) over the light the fog's material takes from the sun,
// which the engine exposes apart from the scene. The rest stands for light the
// weather scattered on the way, which reaches into shadows. Weather dims all
// channels alike. Clear air dims blue most, and that light is the sky's, which
// the fog has a term of its own for, so the brightest channel gives the share.
// All of it where the sun draw's light is not the fog's.
float FogDirectShare(float4 materials[8], float3 surface_light, float lights_match) {
  return lerp(1.0, saturate(3.14159265 * max(surface_light.r, max(surface_light.g, surface_light.b)) / max(materials[0].w, 1.0e-6)), lights_match);
}

// The light a unit of optical distance scatters toward the camera, and the
// scattering coefficient that light is over.
struct FogSource {
  float3 sunlit;  // The sun's or moon's, where it reaches.
  float3 skylit;
  float3 scattering;
};

// Along a ray at this cosine from the light: the sun's light by the forward
// lobe of this sharpness and the blue term, the sky's by the third.
FogSource FogMediumSource(float4 materials[8], float cosine, float sharpness) {
  const float forward_lobe = 0.0795774683 * (1.0 - sharpness * sharpness) / ((1.0 - sharpness * cosine) * (1.0 - sharpness * cosine));
  FogSource source;
  source.sunlit = (materials[2].xyz * (materials[0].y + (1.0 - materials[0].y) * forward_lobe) + materials[3].xyz * (0.0596831031 * (1.0 + cosine * cosine))) * materials[0].w;
  source.skylit = materials[3].w * materials[1].xyz;
  source.scattering = materials[3].xyz + materials[2].xyz + materials[3].w;
  return source;
}

// The fog's thickness between two distances along a ray. The game's optical
// depth is a scattering coefficient times a power of the distance past the
// start distance; this is that power's part, which the coefficients multiply.
// It falls off with height above a reference: eye_height is the eye's above
// it, climb the ray's rise per unit of distance, falloff the share lost per
// unit of height. Over a stretch whose height changes from a to b the mean of
// exp(-f h) is (exp(-f a) - exp(-f b)) / (f (b - a)). Below the reference the
// density stays the game's, which makes the mean approximate for a stretch
// that crosses it.
float FogMediumThickness(float4 materials[8], float near, float far, float eye_height, float climb, float falloff) {
  const float low = falloff * max(eye_height + climb * near, 0.0);
  const float high = falloff * max(eye_height + climb * far, 0.0);
  return (pow(max(far - materials[0].z, 0.0), materials[1].w) - pow(max(near - materials[0].z, 0.0), materials[1].w))
         * (abs(high - low) > 1.0e-3 ? (exp(-low) - exp(-high)) / (high - low) : exp(-0.5 * (low + high)));
}

// Normalized optical density proxy (0 for clear air through rain, ~0.88 in
// dense fog, 1.0 in sandstorms) derived continuously from the fog's density
// coefficient and distance exponent with no per-weather branches.
float AtmosphereMediumDensity(float4 fog_materials[8]) {
  const float d0 = max(fog_materials[0].x, 1e-8);
  const float power = max(fog_materials[1].w, 0.25);
  const float far_range = pow(min(5.0 / d0, 1.0e8), 1.0 / power);
  return saturate(log2(2500.0 / max(far_range, 1.0)) / log2(2500.0 / 400.0));
}

// Single-scattering albedo for the unified physical medium: conservative (1.0)
// for air, water droplets and clouds, smoothly applying a power-law dust hue
// (matching SkyTint, so orange-yellow sand does not shift toward pink) in
// optically dense fog and sandstorms.
float3 AtmosphereMediumDustAlbedo(float4 fog_materials[8], float density) {
  const float3 mie_raw = max(fog_materials[2].xyz, 0.0);
  const float mie_max = max(mie_raw.r, max(mie_raw.g, mie_raw.b));
  const float3 mie_hue = mie_max > 1e-6 ? max(mie_raw / mie_max, 1e-4) : 1.0;
  return pow(mie_hue, 0.75 * density);
}

// Unified physical medium source lit by the physical sky mean, ground bounce,
// and the direct sun/moon beam irradiance (PI * sun_light_color * exposure, or
// 0 without a shadowed beam). Normalized Mie + Rayleigh + isotropic mixture
// phase keeps energy conserved without pulling overcast fog down to the dark
// CIE horizon or blowing out low-sun haze.
FogSource AtmospherePhysicalFogSource(
    float4 fog_materials[8],
    float4 sky_materials[8],
    Texture2D<float4> sky_values,
    float3 view_dir,
    float3 toward_beam,
    float3 beam_irradiance,
    float3 ground_radiance,
    float sharpness,
    float exposure) {
  const float d0 = max(fog_materials[0].x, 1e-12);
  const float density = AtmosphereMediumDensity(fog_materials);
  const float3 omega = AtmosphereMediumDustAlbedo(fog_materials, density);
  const float cosine = dot(toward_beam, view_dir);
  const float forward_lobe = 0.0795774683 * (1.0 - sharpness * sharpness) / ((1.0 - sharpness * cosine) * (1.0 - sharpness * cosine));
  const float mie_phase = 0.0795774683 * fog_materials[0].y + (1.0 - fog_materials[0].y) * forward_lobe;
  const float rayleigh_phase = 0.0596831031 * (1.0 + cosine * cosine);
  const float iso_phase = 0.0795774683;
  const float3 phase_weighted = (fog_materials[2].xyz * mie_phase + fog_materials[3].xyz * rayleigh_phase + fog_materials[3].w * iso_phase) / d0;
  const float3 s1 = omega * phase_weighted * beam_irradiance;

  const float3 tint = SkyTint(sky_values, sky_materials);
  const float3 sky_mean = min((sky_values.Load(SKY_VALUES_MEAN).rgb + SKY_FLOOR_COLOR * sky_materials[7].x) * exposure, 65504.0) * tint;
  // SKY_VALUES_MEAN is cosine-weighted (7/9 of zenith under the CIE overcast
  // deck); 3/7 converts it to the half-sphere solid-angle mean matching
  // DECK_AIR_LIGHT in sky_view.cs_6_8.hlsl. Optically dense media also lift
  // the downward hemisphere toward scattered sky light.
  const float3 sky_half = (3.0 / 7.0) * sky_mean;
  const float3 downward = lerp(ground_radiance, sky_half, 0.65 * density);
  const float3 s_amb = omega * (sky_half + 0.5 * downward);

  FogSource source;
  source.sunlit = s1;
  source.skylit = s_amb;
  source.scattering = fog_materials[0].x;
  return source;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_MEDIUM_HLSLI_
