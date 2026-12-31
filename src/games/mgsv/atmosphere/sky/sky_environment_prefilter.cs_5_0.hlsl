// SPDX-License-Identifier: MIT

// Spherically GGX-prefilters mips 1..8 of the octahedral sky environment map
// from mip 0 (sky_environment.cs_5_0.hlsl), replacing 2D box filtering with
// Hammersley GGX importance sampling across octahedral seams and solid angles.
#include "./atmosphere.hlsli"

cbuffer PrefilterPass : register(b0) {
  uint mip_size;
  float alpha;
  uint mip_level;
  float padding;
};

Texture2D<float4> source_mip0 : register(t0);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> target_mip : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= mip_size)) return;

  static const uint SAMPLES = 64u;
  float3 sum = 0.0;
  float weight_sum = 0.0;

  if (mip_level >= 8u) {
    [loop]
    for (uint i = 0u; i < SAMPLES; ++i) {
      const float y = -1.0 + 2.0 * (float(i) + 0.5) / float(SAMPLES);
      const float az = 2.39996323 * float(i);
      const float r = sqrt(saturate(1.0 - y * y));
      const float3 dir = float3(r * cos(az), y, r * sin(az));
      sum += source_mip0.SampleLevel(linear_clamp, SkyEnvironmentUv(dir), 0.0).rgb;
      weight_sum += 1.0;
    }
  } else {
    const float3 R = SkyEnvironmentDirection((float2(id.xy) + 0.5) / float(mip_size));
    const float3 up = abs(R.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 T = normalize(cross(up, R));
    const float3 B = cross(R, T);
    const float a2 = max(alpha * alpha, 1e-6);

    [loop]
    for (uint i = 0u; i < SAMPLES; ++i) {
      const float u1 = (float(i) + 0.5) / float(SAMPLES);
      const float u2 = float(reversebits(i)) * 2.3283064365386963e-10;
      const float cos_t = sqrt((1.0 - u1) / (1.0 + (a2 - 1.0) * u1));
      const float sin_t = sqrt(saturate(1.0 - cos_t * cos_t));
      const float phi = 2.0 * SKY_PI * u2;
      const float3 H = (sin_t * cos(phi)) * T + (sin_t * sin(phi)) * B + cos_t * R;
      const float3 L = 2.0 * cos_t * H - R;
      const float nol = dot(R, L);
      if (nol > 0.0) {
        sum += source_mip0.SampleLevel(linear_clamp, SkyEnvironmentUv(L), 0.0).rgb * nol;
        weight_sum += nol;
      }
    }
  }

  target_mip[id.xy] = float4(min(sum / max(weight_sum, 1e-6), 65504.0), 1.0);
}
