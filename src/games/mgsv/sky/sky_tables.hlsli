// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_SKY_SKY_TABLES_HLSLI_
#define SRC_GAMES_MGSV_SKY_SKY_TABLES_HLSLI_

#include "atmosphere.hlsli"

// The constants of the sky's table passes (runtime.hpp TableConstants).
cbuffer SkyTableConstants : register(b0) {
  // Toward the sun, y up. The engine places the moon opposite.
  float3 sky_sun;
  // 0 in sunny weather, 1 overcast.
  float sky_cloudiness;
  // The sun's and moon's levels in the sky: pi x lux x the weather's sky
  // color sun scale, the game's units.
  float sky_sun_level;
  float sky_moon_level;
  // The sun's and moon's lux, for their discs.
  float sky_sun_lux;
  float sky_moon_lux;
  // The camera's distance from the planet's center, in km.
  float sky_camera_radius;
  float sky_padding;
};

struct SkyMediumSample {
  float4 rayleigh;
  float4 mie;
  float4 extinction;
};

SkyMediumSample SampleSkyMedium(float radius) {
  const float height = max(radius - SKY_GROUND_RADIUS, 0.0);
  SkyMediumSample result;
  result.rayleigh = SKY_RAYLEIGH * exp(-height / SKY_RAYLEIGH_HEIGHT);
  result.mie = lerp(SKY_AEROSOL_SCATTERING, SKY_MIE_OVERCAST, sky_cloudiness) * exp(-height / SKY_AEROSOL_HEIGHT);
  result.extinction = result.rayleigh + result.mie / SKY_AEROSOL_ALBEDO;
  return result;
}

#endif  // SRC_GAMES_MGSV_SKY_SKY_TABLES_HLSLI_
