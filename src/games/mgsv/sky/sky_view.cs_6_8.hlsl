// SPDX-License-Identifier: MIT
// The sky around the camera (Hillaire 2020, section 5.3), lit by the sun and
// by the moon opposite it at their levels, integrated per channel and stored
// as linear BT.709. The sun's Mie single scattering is kept without its
// phase function, so the sky shader applies the phase per pixel and the glow
// around the sun stays sharp; the moon's is stored with its phase. One group
// also writes the values the sky draw reads once per pixel (sky.hlsli).
#include "sky_tables.hlsli"

Texture2D<float4> transmittance : register(t0);
Texture2D<float4> multiple_scattering : register(t1);
SamplerState linear_clamp : register(s1);
// Everything but the sun's Mie single scattering.
RWTexture2D<float4> output_sky : register(u0);
// The sun's Mie single scattering without its phase function.
RWTexture2D<float4> output_mie : register(u1);
// Texel 0: toward the sun, and the cosine-weighted mean luminance of the sky
// above the horizon. Texel 1: the sun's and moon's lux for their discs, the
// Mie anisotropy, and 1, the flag that tells the sky draw the tables are
// written. Texel 2's alpha: the camera's radius the views are for.
RWTexture2D<float4> output_values : register(u2);

static const uint STEPS = 40u;
// The engine's sun color of cloudy sky: an overcast deck passes half the light,
// spread out. The discs keep their lux; the game's clouds and far fog cover
// them (sky.hlsli).
static const float OVERCAST_LIGHT = 0.5;
static const uint MEAN_DIRECTIONS = 64u;

groupshared float mean_luminance[MEAN_DIRECTIONS];

float MieAnisotropy() {
  return lerp(SKY_MIE_ANISOTROPY, SKY_MIE_ANISOTROPY_OVERCAST, sky_cloudiness);
}

struct SkyLight {
  float3 sky;
  float3 mie;
};

// Toward a direction from the camera, with the sun at azimuth 0.
SkyLight MarchSky(float3 direction, float3 sun, float overcast) {
  const float radius = sky_camera_radius;
  const float mu = direction.y;
  const float nu = dot(direction, sun);
  const float ray_length = SkyHitsGround(radius, mu) ? SkyDistanceToGround(radius, mu) : SkyDistanceToTop(radius, mu);
  const float rayleigh_phase = SkyRayleighPhase(nu);
  const float moon_mie_phase = SkyMiePhase(-nu, MieAnisotropy());
  const float sun_level = sky_sun_level * overcast;
  const float moon_level = sky_moon_level * overcast;
  float4 sky = 0.0;
  float4 mie = 0.0;
  float4 throughput = 1.0;
  float previous = 0.0;
  for (uint i = 0u; i < STEPS; ++i) {
    // Steps grow with the square of their index, so the dense air near the
    // camera gets the most.
    const float next = ray_length * ((i + 1.0) / STEPS) * ((i + 1.0) / STEPS);
    const float step_length = next - previous;
    const float t = 0.5 * (previous + next);
    previous = next;
    const float r = sqrt(radius * radius + t * t + 2.0 * radius * t * mu);
    // The moon's cosine from the zenith here is the sun's, negated.
    const float mu_sun = (radius * sun.y + t * nu) / r;
    const SkyMediumSample air = SampleSkyMedium(r);
    const float4 sun_light = SkyTransmittance(transmittance, linear_clamp, r, mu_sun) * sun_level;
    const float4 moon_light = SkyTransmittance(transmittance, linear_clamp, r, -mu_sun) * moon_level;
    const float4 multiple = SkyMultipleScattering(multiple_scattering, linear_clamp, r, mu_sun) * sun_level
                            + SkyMultipleScattering(multiple_scattering, linear_clamp, r, -mu_sun) * moon_level;
    const float4 step_transmittance = exp(-air.extinction * step_length);
    const float4 integral = throughput * (1.0 - step_transmittance) / max(air.extinction, 1e-9);
    sky += integral * (air.rayleigh * rayleigh_phase * (sun_light + moon_light) + air.mie * moon_mie_phase * moon_light + (air.rayleigh + air.mie) * multiple);
    mie += integral * air.mie * sun_light;
    throughput *= step_transmittance;
  }
  SkyLight result;
  result.sky = SkySpectralToRgb(sky);
  result.mie = SkySpectralToRgb(mie);
  return result;
}

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID, uint3 group: SV_GroupID, uint index: SV_GroupIndex) {
  const float3 sun = float3(sqrt(saturate(1.0 - sky_sun.y * sky_sun.y)), sky_sun.y, 0.0);
  const float overcast = lerp(1.0, OVERCAST_LIGHT, sky_cloudiness);
  if (all(group.xy == 0u)) {
    // Directions spread as the cosine above the horizon: mu squared even, the
    // azimuth by the golden angle.
    const float mu = sqrt((index + 0.5) / MEAN_DIRECTIONS);
    const float ring = sqrt(1.0 - mu * mu);
    const float azimuth = 2.39996323 * index;
    const float3 direction = float3(ring * cos(azimuth), mu, ring * sin(azimuth));
    const SkyLight light = MarchSky(direction, sun, overcast);
    mean_luminance[index] = dot(light.sky + light.mie * SkyMiePhase(dot(direction, sun), MieAnisotropy()), float3(0.2126, 0.7152, 0.0722));
    GroupMemoryBarrierWithGroupSync();
    if (index == 0u) {
      float sum = 0.0;
      for (uint i = 0u; i < MEAN_DIRECTIONS; ++i) {
        sum += mean_luminance[i];
      }
      output_values[uint2(0u, 0u)] = float4(sky_sun, sum / MEAN_DIRECTIONS);
      output_values[uint2(1u, 0u)] = float4(sky_sun_lux, sky_moon_lux, MieAnisotropy(), 1.0);
      output_values[uint2(2u, 0u)] = float4(0.0, 0.0, 0.0, sky_camera_radius);
    }
  }
  // The sky rows and the first row under the horizon (sky/runtime.hpp).
  if (id.x >= SKY_VIEW_SIZE.x || id.y > SKY_VIEW_SIZE.y / 2u) return;
  float mu;
  float light_view_cos;
  SkySkyViewDirection((float2(id.xy) + 0.5) / float2(SKY_VIEW_SIZE), sky_camera_radius, mu, light_view_cos);
  const float ring = sqrt(saturate(1.0 - mu * mu));
  const SkyLight light = MarchSky(float3(ring * light_view_cos, mu, ring * sqrt(saturate(1.0 - light_view_cos * light_view_cos))), sun, overcast);
  output_sky[id.xy] = float4(light.sky, 0.0);
  output_mie[id.xy] = float4(light.mie, 0.0);
}
