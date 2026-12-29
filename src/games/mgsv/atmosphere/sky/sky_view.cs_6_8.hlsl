// SPDX-License-Identifier: MIT
// The sky around the camera (Hillaire 2020, section 5.3), lit by the sun and
// by the moon opposite it at their levels. The sun's Mie single scattering is
// kept without its phase function, so the sky shader applies the phase per
// pixel and the glow around the sun stays sharp; the moon's is stored with
// its phase. By the weather's cloudiness the sky is the one under an overcast
// deck. One group also writes the values the sky draw reads once per pixel
// (SKY_VALUES_SUN and the next four in atmosphere.hlsli).
#include "atmosphere.hlsli"

// runtime.hpp TableConstants.
cbuffer SkyTableConstants : register(b0) {
  // Toward the sun, y up. The engine places the moon opposite.
  float3 sky_toward_sun;
  // 0 in sunny weather, 1 overcast.
  float sky_cloudiness;
  // The sun's and moon's levels in the sky: pi x lux x the weather's sky
  // color sun scale, the game's units.
  float sky_sun_level;
  float sky_moon_level;
  // The sun's and moon's lux, for their discs.
  float sky_sun_lux;
  float sky_moon_lux;
  // The sun's or moon's light that a closed sky keeps off surfaces
  // (engine/sky_state.hpp), on level ground, in lux.
  float3 sky_withheld_light;
  // The camera's distance from the planet's center, in km.
  float sky_camera_radius;
};

Texture2D<float4> transmittance : register(t0);
Texture2D<float4> multiple_scattering : register(t1);
Texture2D<float4> game_transmittance : register(t2);
Texture2D<float4> game_multiple_scattering : register(t3);
SamplerState linear_clamp : register(s1);
// Everything but the sun's Mie single scattering.
RWTexture2D<float4> output_sky : register(u0);
// The sun's Mie single scattering without its phase function.
RWTexture2D<float4> output_mie : register(u1);
RWTexture2D<float4> output_values : register(u2);

static const uint STEPS = 40u;
// One per thread of a group, spread as the cosine above the horizon.
static const uint HEMISPHERE_DIRECTIONS = 64u;

// The overcast deck: a cloud layer whose base is 2 km up, the top of the low
// clouds' range. Its light on a level surface is gray: each channel gets the
// length of the light color of the game's open sky there, which is how the
// game levels its cloudy sky. On top of that it passes on the light the
// closed sky keeps off surfaces (sky_withheld_light). The deck spreads its
// light as the CIE standard overcast sky, (1 + 2 x the zenith cosine) / 3 of
// its zenith's radiance. The discs keep their lux; the game's clouds and far
// fog cover them (sky.hlsli).
static const float DECK_HEIGHT = 2.0;
// The CIE sky's cosine-weighted mean radiance over its zenith's.
static const float DECK_MEAN = 7.0 / 9.0;
// The mean light around a point under the deck, over the deck's zenith
// radiance: a third from the deck's half, and half the ground's radiance.
static const float DECK_AIR_LIGHT = 1.0 / 3.0 + 0.5 * SKY_GROUND_ALBEDO * DECK_MEAN;

groupshared float3 open_sky_light[HEMISPHERE_DIRECTIONS];
groupshared float3 sky_light[HEMISPHERE_DIRECTIONS];
groupshared float3 game_sky_light[HEMISPHERE_DIRECTIONS];
groupshared float3 game_passed_light[HEMISPHERE_DIRECTIONS];

// What a ray gathers on its way to the ground or to a shell, per wavelength.
struct SkyMarch {
  // The sun's and moon's scattered light, except the sun's Mie single
  // scattering, which is kept apart without its phase function.
  float4 scattered;
  float4 sun_mie;
  // What the air scatters along the ray of one unit of light that is the
  // same from every side.
  float4 even_scattered;
  // The share of the light at the shell that arrives, none where the ground
  // is in the way, and the ray's zenith cosine at the shell.
  float4 transmittance;
  float shell_zenith_cosine;
};

// Through the air, given with its tables, from the camera toward a direction,
// with the sun at azimuth 0, to the ground or to the shell.
SkyMarch MarchSky(SkyAir sky_air, Texture2D<float4> transmittance_table, Texture2D<float4> multiple_scattering_table, float3 direction, float3 toward_sun, float shell_radius) {
  const float radius = sky_camera_radius;
  const float zenith_cosine = direction.y;
  const float sun_cosine = dot(direction, toward_sun);
  const bool ground = SkyHitsGround(radius, zenith_cosine);
  const float ray_length = ground ? SkyDistanceToGround(radius, zenith_cosine) : SkyDistanceToShell(radius, zenith_cosine, shell_radius);
  const float rayleigh_phase = SkyRayleighPhase(sun_cosine);
  const float moon_mie_phase = SkyMiePhase(-sun_cosine, SKY_MIE_ANISOTROPY);
  SkyMarch march = (SkyMarch)0;
  float4 throughput = 1.0;
  float step_start = 0.0;
  for (uint step_index = 0u; step_index < STEPS; ++step_index) {
    // Steps grow with the square of their index, so the dense air near the
    // start gets the most.
    const float step_end = ray_length * ((step_index + 1.0) / STEPS) * ((step_index + 1.0) / STEPS);
    const float step_length = step_end - step_start;
    const float ray_distance = 0.5 * (step_start + step_end);
    step_start = step_end;
    const float step_radius = SkyRadiusAlong(radius, zenith_cosine, ray_distance);
    // The moon's zenith cosine here is the sun's, negated.
    const float sun_zenith_cosine = (radius * toward_sun.y + ray_distance * sun_cosine) / step_radius;
    const SkyMedium air = SkyMediumAt(sky_air, step_radius);
    const float4 sun_light = SkyTransmittance(transmittance_table, linear_clamp, step_radius, sun_zenith_cosine) * sky_sun_level;
    const float4 moon_light = SkyTransmittance(transmittance_table, linear_clamp, step_radius, -sun_zenith_cosine) * sky_moon_level;
    const float4 multiple = SkyMultipleScattering(multiple_scattering_table, linear_clamp, step_radius, sun_zenith_cosine) * sky_sun_level
                            + SkyMultipleScattering(multiple_scattering_table, linear_clamp, step_radius, -sun_zenith_cosine) * sky_moon_level;
    const float4 step_transmittance = exp(-air.extinction * step_length);
    const float4 integral = throughput * (1.0 - step_transmittance) / max(air.extinction, 1e-9);
    march.scattered += integral * (air.rayleigh * rayleigh_phase * (sun_light + moon_light) + air.mie * moon_mie_phase * moon_light + (air.rayleigh + air.mie) * multiple);
    march.sun_mie += integral * air.mie * sun_light;
    march.even_scattered += integral * (air.rayleigh + air.mie);
    throughput *= step_transmittance;
  }
  if (!ground) march.transmittance = throughput;
  march.shell_zenith_cosine = (radius * zenith_cosine + ray_length) / shell_radius;
  return march;
}

// The light a direction shows in linear BT.709: scattered, the sun's Mie single
// scattering apart without its phase function, and what the deck passes on.
struct SkyLight {
  float3 scattered;
  float3 sun_mie;
  float3 passed_on;
};

// What a direction from the camera shows through the air, given with its
// tables: the open sky and, by the cloudiness, the sky under a deck with that
// zenith radiance.
SkyLight CameraSky(SkyAir sky_air, Texture2D<float4> transmittance_table, Texture2D<float4> multiple_scattering_table, float3 direction, float3 toward_sun, float deck_radius, float deck_zenith) {
  SkyLight sky = (SkyLight)0;
  if (sky_cloudiness < 1.0) {
    const SkyMarch open = MarchSky(sky_air, transmittance_table, multiple_scattering_table, direction, toward_sun, SKY_TOP_RADIUS);
    sky.scattered = mul(open.scattered, sky_air.colors);
    sky.sun_mie = mul(open.sun_mie, sky_air.colors);
  }
  if (sky_cloudiness > 0.0) {
    // Per unit of the deck's zenith radiance: the deck where the ray meets
    // it, through the air below, and what that air scatters of the light
    // around it.
    const SkyMarch below = MarchSky(sky_air, transmittance_table, multiple_scattering_table, direction, toward_sun, deck_radius);
    const float3 deck_shown = mul(below.transmittance * (1.0 + 2.0 * below.shell_zenith_cosine) / 3.0 + below.even_scattered * DECK_AIR_LIGHT, sky_air.colors);
    sky.scattered = lerp(sky.scattered, deck_zenith * deck_shown, sky_cloudiness);
    sky.sun_mie *= 1.0 - sky_cloudiness;
    // The withheld light already follows the cloudiness, so it stays outside
    // the blend. As the deck's zenith radiance it is its irradiance over pi
    // and the deck's mean.
    sky.passed_on = sky_withheld_light / (SKY_PI * DECK_MEAN) * deck_shown;
  }
  return sky;
}

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID, uint3 group: SV_GroupID, uint index: SV_GroupIndex) {
  // The tables' frame has the sun at azimuth 0.
  const float3 toward_sun = float3(sqrt(saturate(1.0 - sky_toward_sun.y * sky_toward_sun.y)), sky_toward_sun.y, 0.0);
  // The thread's direction over the hemisphere: the zenith cosine's square
  // is even, the azimuth steps by the golden angle.
  const float hemisphere_zenith_cosine = sqrt((index + 0.5) / HEMISPHERE_DIRECTIONS);
  const float hemisphere_ring = sqrt(1.0 - hemisphere_zenith_cosine * hemisphere_zenith_cosine);
  const float hemisphere_azimuth = 2.39996323 * index;
  const float3 hemisphere_direction = float3(hemisphere_ring * cos(hemisphere_azimuth), hemisphere_zenith_cosine, hemisphere_ring * sin(hemisphere_azimuth));
  const float hemisphere_mie_phase = SkyMiePhase(dot(hemisphere_direction, toward_sun), SKY_MIE_ANISOTROPY);
  // Kept above the camera.
  const float deck_radius = max(SKY_GROUND_RADIUS + DECK_HEIGHT, sky_camera_radius + 0.5);
  const SkyAir real_air = SkyRealAir();
  const SkyAir game_air = SkyGameAir();
  float deck_zenith = 0.0;
  if (sky_cloudiness > 0.0) {
    // Every group sums the light of the game's open sky on a level surface at
    // the camera.
    const SkyMarch open = MarchSky(game_air, game_transmittance, game_multiple_scattering, hemisphere_direction, toward_sun, SKY_TOP_RADIUS);
    open_sky_light[index] = mul(open.scattered + open.sun_mie * hemisphere_mie_phase, game_air.colors);
    GroupMemoryBarrierWithGroupSync();
    float3 ground_light = 0.0;
    for (uint direction_index = 0u; direction_index < HEMISPHERE_DIRECTIONS; ++direction_index) {
      ground_light += open_sky_light[direction_index];
    }
    deck_zenith = length(ground_light) / (HEMISPHERE_DIRECTIONS * DECK_MEAN);
  }
  if (all(group.xy == 0u)) {
    const SkyLight sky = CameraSky(real_air, transmittance, multiple_scattering, hemisphere_direction, toward_sun, deck_radius, deck_zenith);
    const SkyLight game_sky = CameraSky(game_air, game_transmittance, game_multiple_scattering, hemisphere_direction, toward_sun, deck_radius, deck_zenith);
    sky_light[index] = max(0.0, sky.scattered + sky.passed_on + sky.sun_mie * hemisphere_mie_phase);
    game_sky_light[index] = game_sky.scattered + game_sky.sun_mie * hemisphere_mie_phase;
    game_passed_light[index] = game_sky.passed_on;
    GroupMemoryBarrierWithGroupSync();
    if (index == 0u) {
      float3 sky_sum = 0.0;
      float3 game_sky_sum = 0.0;
      float3 game_passed_sum = 0.0;
      for (uint direction_index = 0u; direction_index < HEMISPHERE_DIRECTIONS; ++direction_index) {
        sky_sum += sky_light[direction_index];
        game_sky_sum += game_sky_light[direction_index];
        game_passed_sum += game_passed_light[direction_index];
      }
      output_values[uint2(SKY_VALUES_SUN.xy)] = float4(sky_toward_sun, sky_camera_radius);
      output_values[uint2(SKY_VALUES_DISCS.xy)] = float4(sky_sun_lux, sky_moon_lux, 0.0, 1.0);
      output_values[uint2(SKY_VALUES_MEAN.xy)] = float4(sky_sum / HEMISPHERE_DIRECTIONS, 0.0);
      output_values[uint2(SKY_VALUES_GAME_MEAN.xy)] = float4(game_sky_sum / HEMISPHERE_DIRECTIONS, 0.0);
      output_values[uint2(SKY_VALUES_GAME_PASSED_MEAN.xy)] = float4(game_passed_sum / HEMISPHERE_DIRECTIONS, 0.0);
    }
  }
  // The sky rows and the first row under the horizon
  // (atmosphere/sky/runtime.hpp).
  if (id.x >= SKY_VIEW_SIZE.x || id.y > SKY_VIEW_SIZE.y / 2u) return;
  float zenith_cosine;
  float light_azimuth_cosine;
  SkyViewRay((float2(id.xy) + 0.5) / float2(SKY_VIEW_SIZE), sky_camera_radius, zenith_cosine, light_azimuth_cosine);
  const float ring = sqrt(saturate(1.0 - zenith_cosine * zenith_cosine));
  const float3 texel_direction = float3(ring * light_azimuth_cosine, zenith_cosine, ring * sqrt(saturate(1.0 - light_azimuth_cosine * light_azimuth_cosine)));
  const SkyLight sky = CameraSky(real_air, transmittance, multiple_scattering, texel_direction, toward_sun, deck_radius, deck_zenith);
  output_sky[id.xy] = float4(sky.scattered + sky.passed_on, 0.0);
  output_mie[id.xy] = float4(sky.sun_mie, 0.0);
}
