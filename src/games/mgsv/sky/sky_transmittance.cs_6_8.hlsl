// SPDX-License-Identifier: MIT
// Transmittance from a height to the top of the air along a direction, per
// wavelength (Hillaire 2020, section 5.1).
#include "atmosphere.hlsli"

RWTexture2D<float4> output_transmittance : register(u0);

static const uint STEPS = 40u;

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  if (any(id.xy >= SKY_TRANSMITTANCE_SIZE)) return;
  float radius;
  float zenith_cosine;
  SkyTransmittanceRay((float2(id.xy) + 0.5) / float2(SKY_TRANSMITTANCE_SIZE), radius, zenith_cosine);
  const float step_length = SkyDistanceToTop(radius, zenith_cosine) / STEPS;
  float3 depth = 0.0;
  for (uint step_index = 0u; step_index < STEPS; ++step_index) {
    depth += SkyMediumAt(SkyRadiusAlong(radius, zenith_cosine, (step_index + 0.5) * step_length)).extinction;
  }
  output_transmittance[id.xy] = float4(exp(-depth * step_length), 1.0);
}
