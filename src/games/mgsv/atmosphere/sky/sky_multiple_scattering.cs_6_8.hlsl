// SPDX-License-Identifier: MIT
// Light scattered toward a point once per unit scattering, for all orders from
// the second on, in closed form (Hillaire 2020, section 5.5): the second order
// from 64 directions with an even phase function, and every higher order as
// the series 1 / (1 - f) of the share f the air around the point scatters back.
#include "atmosphere.hlsli"

Texture2D<float4> transmittance : register(t0);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> output_multiple_scattering : register(u0);

static const uint DIRECTIONS = 64u;
static const uint STEPS = 20u;

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  if (any(id.xy >= SKY_MULTIPLE_SCATTERING_SIZE)) return;
  const float2 unit = float2(SkyUvToUnit((id.x + 0.5) / SKY_MULTIPLE_SCATTERING_SIZE.x, SKY_MULTIPLE_SCATTERING_SIZE.x),
                             SkyUvToUnit((id.y + 0.5) / SKY_MULTIPLE_SCATTERING_SIZE.y, SKY_MULTIPLE_SCATTERING_SIZE.y));
  const float light_zenith_cosine = unit.x * 2.0 - 1.0;
  const float radius = SKY_GROUND_RADIUS + max(unit.y, 1e-4) * (SKY_TOP_RADIUS - SKY_GROUND_RADIUS);
  const float3 toward_light = float3(sqrt(saturate(1.0 - light_zenith_cosine * light_zenith_cosine)), light_zenith_cosine, 0.0);
  float3 second_order = 0.0;
  float3 scattered_back = 0.0;
  for (uint direction_index = 0u; direction_index < DIRECTIONS; ++direction_index) {
    // Fibonacci directions over the sphere.
    const float zenith_cosine = 1.0 - 2.0 * (direction_index + 0.5) / DIRECTIONS;
    const float azimuth = SKY_PI * (1.0 + sqrt(5.0)) * (direction_index + 0.5);
    const float ring = sqrt(saturate(1.0 - zenith_cosine * zenith_cosine));
    const float light_cosine = dot(float3(ring * cos(azimuth), zenith_cosine, ring * sin(azimuth)), toward_light);
    const bool ground = SkyHitsGround(radius, zenith_cosine);
    const float ray_length = ground ? SkyDistanceToGround(radius, zenith_cosine) : SkyDistanceToTop(radius, zenith_cosine);
    const float step_length = ray_length / STEPS;
    float3 throughput = 1.0;
    for (uint step_index = 0u; step_index < STEPS; ++step_index) {
      const float ray_distance = (step_index + 0.5) * step_length;
      const float step_radius = SkyRadiusAlong(radius, zenith_cosine, ray_distance);
      const float step_light_zenith_cosine = (radius * light_zenith_cosine + ray_distance * light_cosine) / step_radius;
      const SkyMedium air = SkyMediumAt(step_radius);
      const float3 scattering = air.rayleigh + air.mie;
      const float3 step_transmittance = exp(-air.extinction * step_length);
      const float3 integral = (1.0 - step_transmittance) / max(air.extinction, 1e-9);
      second_order += throughput * scattering * SkyTransmittance(transmittance, linear_clamp, step_radius, step_light_zenith_cosine) / (4.0 * SKY_PI) * integral;
      scattered_back += throughput * scattering * integral;
      throughput *= step_transmittance;
    }
    if (ground) {
      const float ground_light_zenith_cosine = (radius * light_zenith_cosine + ray_length * light_cosine) / SKY_GROUND_RADIUS;
      second_order += throughput * SkyTransmittance(transmittance, linear_clamp, SKY_GROUND_RADIUS + 1e-4, ground_light_zenith_cosine) * SKY_GROUND_ALBEDO / SKY_PI * saturate(ground_light_zenith_cosine);
    }
  }
  second_order /= DIRECTIONS;
  scattered_back /= DIRECTIONS;
  output_multiple_scattering[id.xy] = float4(second_order / (1.0 - scattered_back), 1.0);
}
