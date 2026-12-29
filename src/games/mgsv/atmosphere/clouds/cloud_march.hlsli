// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_MARCH_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_MARCH_HLSLI_

// The march of the game's cloud shader (tpp3dfw_generativeClouds), as its
// pixel shader has it, for the port of that shader and for the cloud shadow
// pass: a few samples of two noise textures along a ray from a point on the
// cloud dome, in two layers, the second finer and at half the cover.
//
// materials is the shader's cPSMaterial. [1]: the first drift in kilometers,
// how sparse the clouds are, their cover. [3]: the power on the potential
// noise, the total and the scattering cross sections, the noise scale. [5]:
// the march's depth over both layers and its steps per layer, the second
// drift. [6].x: the base of the density's power.

// The game's noise at a place: the texture's alpha through the game's curve.
// The third dimension is the same texture, shifted for each whole height.
float CloudNoise(Texture2D<float4> noise, SamplerState linear_wrap, float3 place) {
  const float2 lower = (place.xz + floor(place.y) * float2(1.09050775, 1.2228446)) * 0.1;
  float2 heights = float2(noise.SampleLevel(linear_wrap, lower, 0.0).a, noise.SampleLevel(linear_wrap, lower + float2(0.109050775, 0.12228446), 0.0).a);
  heights *= 0.0159964 + heights * (0.668276 + heights * 0.317465);
  return lerp(heights.x, heights.y, frac(place.y));
}

float CloudNoiseOctaves(Texture2D<float4> noise, SamplerState linear_wrap, float3 place) {
  return saturate((CloudNoise(noise, linear_wrap, place) + 0.5 * CloudNoise(noise, linear_wrap, place * 2.0)) / 1.5);
}

// x: the light the clouds along the ray scatter toward its start, for a light
// of 1 before the phase function. y: the share of what is behind them that
// passes. place is the world position of the ray's start on the dome, ray its
// direction with no downward part, dome_alpha the dome's fade toward the
// horizon.
float2 CloudMarch(Texture2D<float4> low_energy_noise, Texture2D<float4> potential_noise, SamplerState linear_wrap, float4 materials[8], float3 place, float3 ray, float dome_alpha) {
  const uint steps = (uint)materials[5].y;
  const float step_depth = materials[5].x / 2.0 / float(steps);
  float3 density_place = (place * 0.001 + float3(materials[1].x, 0.0, materials[1].y)) * (0.25 * materials[3].w);
  float3 potential_place = (place * 0.001 + float3(materials[5].z, 0.0, materials[5].w)) * materials[3].w;
  float cover = materials[1].w * dome_alpha;
  float2 marched = float2(0.0, 1.0);
  for (uint layer = 0u; layer < 2u; ++layer) {
    for (uint step_index = 0u; step_index < steps; ++step_index) {
      const float potential = CloudNoiseOctaves(potential_noise, linear_wrap, potential_place);
      const float low_energy = CloudNoiseOctaves(low_energy_noise, linear_wrap, density_place * float3(1.0, 6.0, 1.0));
      const float density = pow(abs(materials[6].x), pow(potential * potential, materials[3].x) * low_energy * low_energy * materials[1].z) * cover;
      marched.y *= exp(-density * materials[3].z * dome_alpha * step_depth);
      marched.x += marched.y * density * exp(-density * materials[3].y * dome_alpha * 0.01) * step_depth;
      density_place += ray * step_depth;
      potential_place += ray * step_depth;
    }
    density_place *= float3(2.0, 1.0, 2.0);
    cover *= 0.5;
  }
  return marched;
}

// The game's light on its clouds for a march along the ray (CloudMarch's x):
// the sun or moon, local_light (the draw's cPSObject localParam[1]), through
// its phase function and a flat ambient term. sky_change is the sky's change
// along the ray (SkyChange in atmosphere/sky/atmosphere.hlsli): its a limits
// the ambient term, which keeps its color, and its rgb scales the whole.
float3 CloudLight(float4 materials[8], float3 local_light, float exposure, float3 ray, float scattered, float4 sky_change) {
  const float light_cosine = dot(ray, materials[0].xyz);
  // The game's phase function, scaled by (1 - g^2) / (4 pi), forward and toward
  // the folded cosine.
  const float phase_scale = 0.0795774683 * (1.0 - materials[0].w * materials[0].w);
  const float2 fall = 1.0 - materials[0].w * float2(light_cosine, 1.0 - (1.0 - light_cosine) * (1.0 - light_cosine));
  const float phase = dot(phase_scale / (fall * fall), 1.0);
  const float3 sun_light = local_light * materials[2].w * exposure;
  const float ambient_share = min(1.0, sky_change.a / max(max(materials[2].x, max(materials[2].y, materials[2].z)), 1e-20));
  return (scattered * (0.2 + 0.8 * phase) * sun_light + materials[2].xyz * (ambient_share * exposure) + sun_light * 0.00025) * sky_change.rgb;
}

// How much of its far fog the game lays over its clouds along the ray, most at
// the horizon.
float CloudFogShare(float4 materials[8], float3 ray) {
  const float low = saturate((ray.y - 1.0) * materials[4].w);
  return materials[4].x + materials[4].y * (materials[4].z * low + low) / (1.0 + materials[4].z * low);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_MARCH_HLSLI_
