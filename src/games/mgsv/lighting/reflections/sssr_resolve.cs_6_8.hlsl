#include "common.hlsli"
#include "../indirect/signal_exposure.hlsli"
// Last enhanced reflection pass. Reads NRD's denoised, demodulated light and
// multiplies the receiver's material response and this frame's exposure back
// in. Writes linear reflected light (alpha 0: no reflection data, so
// composition keeps the saved environment) and passes the environment weight
// and visibility through, except in the NRD Validation view, where NRD writes
// that image instead. The material response is kept for the next frame's rays,
// which divide this frame's environment light by it.
Texture2D<float4> input_light : register(t0);
Texture2D<float4> input_environment_weight : register(t1);
Texture2D<float4> normals : register(t2);
Texture2D<float4> materials : register(t3);
Texture2D<float> depth : register(t4);
Texture2D<float2> specular_brdf_lut : register(t5);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> output_light : register(u0);
RWTexture2D<float4> output_environment_weight : register(u1);
RWTexture2D<float4> response_record : register(u2);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= reflection_size)) return;
  const int2 pixel = id.xy;
  response_record[pixel] = 0.0;
  const float4 normal = normals.Load(int3(pixel, 0));
  const float4 material = materials.Load(int3(pixel, 0));
  if (normal.a < 0.0) {
    output_light[pixel] = 0.0;
    if ((reflection_flags & 2u) == 0u) output_environment_weight[pixel] = 1.0;
    return;
  }
  // A qualified surface with no specular interface is a valid black result,
  // not missing data. Remove its saved fallback instead of preserving it.
  if (material.a <= 0.0) {
    output_light[pixel] = float4(0.0, 0.0, 0.0, 1.0);
    if ((reflection_flags & 2u) == 0u) output_environment_weight[pixel] = float4(0.0, 0.0, 0.0, 1.0);
    return;
  }
  const float3 view = normalize(-GetReflectionPosition(float2(pixel) + 0.5, depth.Load(int3(pixel, 0))));
  const SpecularResponse response = GetSpecularResponse(specular_brdf_lut, linear_clamp, material.rgb, abs(dot(normal.xyz, view)), normal.a);
  const float3 energy = response.energy * material.a;
  response_record[pixel] = float4(energy, 0.0);
  // NRD returns demodulated linear light in its documented YCoCg packing.
  // Reapply the original material response, not NRD's filtered guide roughness.
  const float3 light = REBLUR_BackEnd_UnpackRadianceAndNormHitDist(input_light.Load(int3(pixel, 0))).rgb;
  output_light[pixel] = float4(max(light, 0.0) * signal_unit * energy, 1.0);
  // Alpha is the environment visibility measured by the same rays. It is
  // separate from the importance weight and is not a second AO factor.
  if ((reflection_flags & 2u) == 0u) output_environment_weight[pixel] = input_environment_weight.Load(int3(pixel, 0));
}
