// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_MEDIUM_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_MEDIUM_HLSLI_

// Shared atmosphere medium math for the fog volume, near-field raymarch, and
// the sky environment map. Pure helper header with no cbuffer register bindings
// so sky/ and fog/ do not include each other.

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
// which the engine exposes apart from the scene.
float FogDirectShare(float4 materials[8], float3 surface_light, float lights_match) {
  return lerp(1.0, saturate(3.14159265 * max(surface_light.r, max(surface_light.g, surface_light.b)) / max(materials[0].w, 1.0e-6)), lights_match);
}

// Henyey-Greenstein phase function normalized to 1 over the sphere.
float AtmospherePhaseHG(float cosine, float g) {
  const float g2 = g * g;
  const float denom = max(1.0 + g2 - 2.0 * g * cosine, 1.0e-6);
  return (1.0 - g2) / (4.0 * 3.14159265 * denom * sqrt(denom));
}

// Draine phase function (Draine 2003 / Jendersie & d'Eon 2023), normalized to
// 1 over the sphere.
float AtmospherePhaseDraine(float cosine, float g, float alpha) {
  return AtmospherePhaseHG(cosine, g) * (1.0 + alpha * cosine * cosine) / (1.0 + alpha * (1.0 + 2.0 * g * g) / 3.0);
}

// Analytic two-lobe HG-Draine Mie phase function for water droplets and haze
// (Jendersie & d'Eon, SIGGRAPH 2023). When sharp_peak is false, g_hg is capped
// at 0.84 so coarse froxels and low-order SH environment maps do not alias.
float AtmospherePhaseMieHGDraine(float cosine, float droplet_um, bool sharp_peak) {
  const float d = clamp(droplet_um, 4.5, 11.0);
  const float g_cap = sharp_peak ? 0.935 : 0.84;
  const float g_hg = min(exp(-0.0990567 / (d - 1.67154)), g_cap);
  const float g_d = exp(-2.20679 / (d + 3.91029) - 0.428934);
  const float alpha = exp(3.62489 - 8.29288 / (d + 5.52825));
  const float w_d = exp(-0.599085 / (d - 0.641583) - 0.665888);
  return (1.0 - w_d) * AtmospherePhaseHG(cosine, g_hg) + w_d * AtmospherePhaseDraine(cosine, g_d, alpha);
}

// The light a unit of optical distance scatters toward the camera, and the
// scattering coefficient that light is over.
struct FogSource {
  float3 sunlit;     // Octave 0 single-scattered direct sun/moon light.
  float3 sunlit_ms;  // Octave 1 Wrenninge multi-scattered direct light.
  float3 skylit;
  float3 scattering;
};

// Legacy game medium for Sky on Vanilla parity.
FogSource FogMediumSource(float4 materials[8], float cosine, float sharpness) {
  const float forward_lobe = 0.0795774683 * (1.0 - sharpness * sharpness) / ((1.0 - sharpness * cosine) * (1.0 - sharpness * cosine));
  FogSource source;
  source.sunlit = (materials[2].xyz * (materials[0].y + (1.0 - materials[0].y) * forward_lobe) + materials[3].xyz * (0.0596831031 * (1.0 + cosine * cosine))) * materials[0].w;
  source.sunlit_ms = 0.0;
  source.skylit = materials[3].w * materials[1].xyz;
  source.scattering = materials[3].xyz + materials[2].xyz + materials[3].w;
  return source;
}

// The fog's thickness between two distances along a ray.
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

// Restores physical volumetric direct sun/moon irradiance when surface
// lighting was reduced to DECK_BEAM_SHARE (1/256) under cloudiness == 1.0.
// Clear weather keeps sun_light unchanged. Broken clouds let shafts punch
// through cloud gaps via raw cloud transmittance. Fog and sandstorm (no active
// cloud deck) attenuate the un-withheld beam by overhead fog optical depth.
float3 AtmosphereVolumetricBeam(
    float3 sun_light,
    float beam_share,
    float cloudiness,
    float cloud_mean,
    float3 toward_beam,
    float4 fog_materials[8],
    float exposure,
    out bool use_raw_cloud_gaps) {
  use_raw_cloud_gaps = false;
  if (cloudiness <= 0.01) {
    return 3.14159265 * sun_light * exposure;
  }
  const float3 unwithheld = sun_light / max(beam_share, 1.0 / 256.0);
  const bool has_cloud_deck = (cloud_mean > 0.001 && cloud_mean < 0.995);
  if (has_cloud_deck) {
    use_raw_cloud_gaps = true;
    return 3.14159265 * unwithheld * exposure;
  }
  // Fog or sandstorm with no generative cloud deck: transmit sunlight through
  // an overhead boundary layer (~120 m) with a physical multi-scattered floor
  // so sunrise/sunset fog stays luminous and directional instead of dark mud.
  const float path = min(120.0 / max(toward_beam.y, 0.15), 250.0);
  const float tau_overhead = fog_materials[0].x * pow(path, max(fog_materials[1].w, 0.25));
  const float transmission = lerp(0.22, 0.60, exp(-tau_overhead * 0.35));
  return 3.14159265 * unwithheld * (exposure * transmission);
}

// Replaces the game's non-physical 3-channel fog Rayleigh coefficient with
// CIE 1931 physical Rayleigh from SkyRealAir(), preserving its peak weight.
float3 AtmospherePhysicalRayleigh(float3 game_rayleigh) {
  const SkyAir air = SkyRealAir();
  const float3 real_r_rgb = max(mul(air.rayleigh, air.colors), 0.0);
  const float game_peak = max(game_rayleigh.r, max(game_rayleigh.g, game_rayleigh.b));
  const float real_peak = max(real_r_rgb.r, max(real_r_rgb.g, real_r_rgb.b));
  return real_r_rgb * (game_peak / max(real_peak, 1.0e-12));
}

// Unified physical medium source lit by the physical sky mean, ground bounce,
// and the direct sun/moon beam irradiance (PI * sun_light_color * exposure, or
// 0 without a shadowed beam). Uses HG-Draine Mie phase (Jendersie & d'Eon 2023),
// analytic 4-band solar Rayleigh transmittance with 300 DU ozone, and 2-octave
// Wrenninge (2013) multi-scattering normalized to a consistent scalar sigma_t.
FogSource AtmospherePhysicalFogSource(
    float4 fog_materials[8],
    float4 sky_materials[8],
    Texture2D<float4> sky_values,
    float3 view_dir,
    float3 toward_beam,
    float3 beam_irradiance,
    float3 ground_radiance,
    float sharpness,
    float exposure,
    bool sharp_peak) {
  const SkyAir air = SkyRealAir();
  const float3 lum = float3(0.2126, 0.7152, 0.0722);
  const float3 real_r_rgb = max(mul(air.rayleigh, air.colors), 0.0);
  const float game_peak = max(fog_materials[3].x, max(fog_materials[3].y, fog_materials[3].z));
  const float real_peak = max(real_r_rgb.r, max(real_r_rgb.g, real_r_rgb.b));
  const float rayleigh_strength = game_peak / max(real_peak, 1.0e-12);
  const float3 beta_r = real_r_rgb * rayleigh_strength;
  const float3 total_scat = max(fog_materials[2].xyz, 0.0) + beta_r + max(fog_materials[3].w, 0.0);
  const float sigma_t = max(fog_materials[0].x, max(total_scat.r, max(total_scat.g, total_scat.b)));
  const float inv_sigma_t = 1.0 / max(sigma_t, 1.0e-12);
  const float density = AtmosphereMediumDensity(fog_materials);
  const float3 omega = AtmosphereMediumDustAlbedo(fog_materials, density);
  const float cosine = dot(toward_beam, view_dir);
  const float droplet_um = lerp(4.5, 11.0, saturate(0.55 * sharpness + 0.45 * density));
  const float mie_phase = AtmospherePhaseMieHGDraine(cosine, droplet_um, sharp_peak);
  const float rayleigh_phase = 0.0596831031 * (1.0 + cosine * cosine);
  const float iso_phase = 0.0795774683;

  // Analytic 4-band ground-level SkyRealAir() transmittance along toward_beam.y
  // (Chapman-erfcx airmass for Rayleigh/aerosol plus 25 km ozone shell secant).
  const float mu = max(toward_beam.y, 0.0);
  const float u_r = mu * sqrt(SKY_GROUND_RADIUS / (2.0 * SKY_RAYLEIGH_HEIGHT));
  const float u_m = mu * sqrt(SKY_GROUND_RADIUS / (2.0 * SKY_AEROSOL_HEIGHT));
  const float m_r = sqrt(0.5 * SKY_PI * SKY_GROUND_RADIUS / SKY_RAYLEIGH_HEIGHT)
                    * (2.911 / (1.911 * 1.77245385 * u_r + sqrt(SKY_PI * u_r * u_r + 2.911 * 2.911)));
  const float m_m = sqrt(0.5 * SKY_PI * SKY_GROUND_RADIUS / SKY_AEROSOL_HEIGHT)
                    * (2.911 / (1.911 * 1.77245385 * u_m + sqrt(SKY_PI * u_m * u_m + 2.911 * 2.911)));
  const float r_ratio = SKY_GROUND_RADIUS / (SKY_GROUND_RADIUS + 25.0);
  const float m_o = rsqrt(max(1.0 - r_ratio * r_ratio * (1.0 - mu * mu), 1.0e-6));
  const float4 t_sun = exp(-(air.rayleigh * (SKY_RAYLEIGH_HEIGHT * m_r)
                             + (SKY_AEROSOL_SCATTERING / SKY_AEROSOL_ALBEDO) * (SKY_AEROSOL_HEIGHT * m_m)
                             + air.ozone * (15.0 * m_o)));
  const float3 sun_4b = max(mul(t_sun, air.colors), 0.0);
  const float3 ray_4b = max(mul(t_sun * air.rayleigh, air.colors), 0.0);
  const float3 ray_solar = ray_4b * (rayleigh_strength * dot(beam_irradiance, lum) / max(dot(sun_4b, lum), 1.0e-6));
  const float3 toward_sun = sky_values.Load(SKY_VALUES_SUN).xyz;
  const float is_solar = smoothstep(-0.10, -0.02, toward_sun.y) * smoothstep(0.0, 0.5, dot(toward_beam, toward_sun));
  const float3 ray_scatter = lerp(beta_r * beam_irradiance, ray_solar, is_solar);

  // Consistent scalar-transmittance RTE source terms normalized by sigma_t.
  const float3 s1 = omega * (fog_materials[2].xyz * mie_phase * beam_irradiance + ray_scatter * rayleigh_phase) * inv_sigma_t;

  // Octave 1 multi-scattering (Wrenninge 2013: a = 0.5, broadened phase g = 0.45)
  // gated on density and direct scattering albedo so zero-beta media do not emit.
  const float ms_phase = AtmospherePhaseHG(cosine, 0.45);
  const float ms_weight = 0.5 * density;
  const float3 direct_albedo = saturate((max(fog_materials[2].xyz, 0.0) + beta_r) * inv_sigma_t);
  const float3 s_ms = ms_weight * (omega * omega) * direct_albedo * lerp(iso_phase, ms_phase, 0.65) * beam_irradiance;

  const float3 tint = SkyTint(sky_values, sky_materials);
  const float3 sky_mean = min((sky_values.Load(SKY_VALUES_MEAN).rgb + SKY_FLOOR_COLOR * sky_materials[7].x) * exposure, 65504.0) * tint;
  // SKY_VALUES_MEAN is cosine-weighted (7/9 of zenith under the CIE overcast
  // deck); 3/7 converts it to the half-sphere solid-angle mean matching
  // DECK_AIR_LIGHT in sky_view.cs_6_8.hlsl. Optically dense media also lift
  // the downward hemisphere toward scattered sky light.
  const float3 sky_half = (3.0 / 7.0) * sky_mean;
  const float3 downward = lerp(ground_radiance, sky_half, 0.65 * density);
  const float3 scat_albedo = saturate(total_scat * inv_sigma_t);
  const float3 s_amb = omega * scat_albedo * (sky_half + 0.5 * downward);

  FogSource source;
  source.sunlit = s1;
  source.sunlit_ms = s_ms;
  source.skylit = s_amb;
  source.scattering = sigma_t;
  return source;
}

// Liquid water-droplet boundary-layer mist source (achromatic conservative
// Mie scattering, omega = 1.0, effective droplet diameter ~8 um). Normalized
// per unit mist extinction for linear optical-depth mixing with
// AtmospherePhysicalFogSource in two-species scalar-transmittance RTE.
FogSource AtmosphereWaterMistSource(
    float4 sky_materials[8],
    Texture2D<float4> sky_values,
    float3 view_dir,
    float3 toward_beam,
    float3 beam_irradiance,
    float3 ground_radiance,
    float exposure,
    bool sharp_peak) {
  const float cosine = dot(toward_beam, view_dir);
  const float mie_phase = AtmospherePhaseMieHGDraine(cosine, 8.0, sharp_peak);
  const float ms_phase = AtmospherePhaseHG(cosine, 0.45);
  const float iso_phase = 0.0795774683;

  const float3 tint = SkyTint(sky_values, sky_materials);
  const float3 sky_mean = min((sky_values.Load(SKY_VALUES_MEAN).rgb + SKY_FLOOR_COLOR * sky_materials[7].x) * exposure, 65504.0) * tint;
  const float3 sky_half = (3.0 / 7.0) * sky_mean;

  FogSource mist;
  mist.sunlit = mie_phase * beam_irradiance;
  mist.sunlit_ms = 0.5 * lerp(iso_phase, ms_phase, 0.65) * beam_irradiance;
  mist.skylit = sky_half + 0.5 * ground_radiance;
  mist.scattering = 1.0;
  return mist;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_MEDIUM_HLSLI_
