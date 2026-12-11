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
  // The region's aerosols in clear air: scattering per km at the ground at
  // the four wavelengths, the share of the light they meet that they scatter,
  // and their scale height in km.
  float4 sky_aerosol_scattering;
  float sky_aerosol_albedo;
  float sky_aerosol_height;
  // The sun's and moon's levels in the sky: pi x lux x the weather's sky
  // color sun scale, the game's units.
  float sky_sun_level;
  float sky_moon_level;
  // The sun's and moon's lux, for their discs.
  float sky_sun_lux;
  float sky_moon_lux;
  float2 sky_padding;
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
  result.mie = lerp(sky_aerosol_scattering, SKY_MIE_OVERCAST, sky_cloudiness) * exp(-height / sky_aerosol_height);
  const float ozone = max(0.0, 1.0 - abs(height - SKY_OZONE_CENTER) / SKY_OZONE_HALF_WIDTH);
  result.extinction = result.rayleigh + result.mie / sky_aerosol_albedo + SKY_OZONE_ABSORPTION * ozone;
  return result;
}

#endif  // SRC_GAMES_MGSV_SKY_SKY_TABLES_HLSLI_
