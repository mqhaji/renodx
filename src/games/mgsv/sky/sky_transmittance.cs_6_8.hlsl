// SPDX-License-Identifier: MIT
// Transmittance from a height to the top of the air along a direction, per
// wavelength (Hillaire 2020, section 5.1).
#include "sky_tables.hlsli"

RWTexture2D<float4> output_transmittance : register(u0);

static const uint STEPS = 40u;

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  if (any(id.xy >= SKY_TRANSMITTANCE_SIZE)) return;
  float radius;
  float mu;
  SkyTransmittanceRadiusMu((float2(id.xy) + 0.5) / float2(SKY_TRANSMITTANCE_SIZE), radius, mu);
  const float step_length = SkyDistanceToTop(radius, mu) / STEPS;
  float4 depth = 0.0;
  for (uint i = 0u; i < STEPS; ++i) {
    const float t = (i + 0.5) * step_length;
    depth += SampleSkyMedium(sqrt(radius * radius + t * t + 2.0 * radius * t * mu)).extinction;
  }
  output_transmittance[id.xy] = exp(-depth * step_length);
}
