// SPDX-License-Identifier: MIT
// Light scattered toward a point once per unit scattering, for all orders from
// the second on, in closed form (Hillaire 2020, section 5.5): the second order
// from 64 directions with an even phase function, and every higher order as
// the series 1 / (1 - f) of the share f the air around the point scatters back.
#include "sky_tables.hlsli"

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
  const float mu_light = unit.x * 2.0 - 1.0;
  const float radius = SKY_GROUND_RADIUS + max(unit.y, 1e-4) * (SKY_TOP_RADIUS - SKY_GROUND_RADIUS);
  const float3 light = float3(sqrt(saturate(1.0 - mu_light * mu_light)), mu_light, 0.0);
  float4 second_order = 0.0;
  float4 scattered_back = 0.0;
  for (uint index = 0u; index < DIRECTIONS; ++index) {
    // Fibonacci directions over the sphere.
    const float z = 1.0 - 2.0 * (index + 0.5) / DIRECTIONS;
    const float phi = SKY_PI * (1.0 + sqrt(5.0)) * (index + 0.5);
    const float ring = sqrt(saturate(1.0 - z * z));
    const float3 direction = float3(ring * cos(phi), z, ring * sin(phi));
    const float mu = direction.y;
    const bool ground = SkyHitsGround(radius, mu);
    const float ray_length = ground ? SkyDistanceToGround(radius, mu) : SkyDistanceToTop(radius, mu);
    const float step_length = ray_length / STEPS;
    const float nu = dot(direction, light);
    float4 throughput = 1.0;
    for (uint i = 0u; i < STEPS; ++i) {
      const float t = (i + 0.5) * step_length;
      const float r = sqrt(radius * radius + t * t + 2.0 * radius * t * mu);
      const float mu_light_here = (radius * mu_light + t * nu) / r;
      const SkyMediumSample air = SampleSkyMedium(r);
      const float4 scattering = air.rayleigh + air.mie;
      const float4 step_transmittance = exp(-air.extinction * step_length);
      const float4 integral = (1.0 - step_transmittance) / max(air.extinction, 1e-9);
      second_order += throughput * scattering * SkyTransmittance(transmittance, linear_clamp, r, mu_light_here) / (4.0 * SKY_PI) * integral;
      scattered_back += throughput * scattering * integral;
      throughput *= step_transmittance;
    }
    if (ground) {
      const float mu_light_ground = (radius * mu_light + ray_length * nu) / SKY_GROUND_RADIUS;
      second_order += throughput * SkyTransmittance(transmittance, linear_clamp, SKY_GROUND_RADIUS + 1e-4, mu_light_ground) * SKY_GROUND_ALBEDO / SKY_PI * saturate(mu_light_ground);
    }
  }
  second_order /= DIRECTIONS;
  scattered_back /= DIRECTIONS;
  output_multiple_scattering[id.xy] = second_order / (1.0 - scattered_back);
}
