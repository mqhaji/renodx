// SPDX-License-Identifier: MIT
// Copyright and license notices: ../lighting/indirect/README.md#credits-and-license.

// The specular BRDF every lighting pass shares: GGX with height-correlated Smith
// masking, Schlick Fresnel and energy compensation. Materials come from
// material_record.hlsli.
#ifndef MGSV_SPECULAR_BRDF_HLSLI_
#define MGSV_SPECULAR_BRDF_HLSLI_

static const float SPECULAR_MIN_ALPHA = 1e-4;

// Heitz (2018), visible GGX normals. The caller supplies an orthonormal tangent
// frame with N = (0,0,1).
float3 SampleSpecularVisibleNormal(float3 view, float alpha, float2 sample) {
  const float3 stretched = normalize(float3(alpha * view.xy, view.z));
  const float length_squared = dot(stretched.xy, stretched.xy);
  const float3 tangent = length_squared > 0.0 ? float3(-stretched.y, stretched.x, 0.0) * rsqrt(length_squared) : float3(1.0, 0.0, 0.0);
  const float3 bitangent = cross(stretched, tangent);
  const float radius = sqrt(sample.x);
  const float angle = 2.0 * 3.14159265358979323846 * sample.y;
  float2 disk = radius * float2(cos(angle), sin(angle));
  const float visible = 0.5 * (1.0 + stretched.z);
  disk.y = lerp(sqrt(max(0.0, 1.0 - disk.x * disk.x)), disk.y, visible);
  const float3 normal = disk.x * tangent + disk.y * bitangent + sqrt(max(0.0, 1.0 - dot(disk, disk))) * stretched;
  return normalize(float3(alpha * normal.xy, max(normal.z, 0.0)));
}

struct SpecularResponse {
  float3 single;  // The share of even light one bounce on the microsurface reflects.
  float3 energy;  // The same with every bounce: what the interface reflects.
};

// What a surface reflects of even light, the same amount from every direction.
// Turquin (2019): the light one bounce loses inside the microsurface is given
// back by scaling the lobe, so the whole response keeps the lobe's shape. Diffuse
// light under the interface gets the rest, 1 - energy (OpenPBR's albedo scaling).
//
// The two sums over the lobe are fits, within 0.02 of the integrals over the
// roughness the game's materials can have (0.15 to 0.84); the energy is within
// 0.016, and 1 for a perfect mirror.
SpecularResponse GetSpecularResponse(float3 f0, float no_v, float roughness) {
  const float x = saturate(no_v);
  const float alpha = roughness * roughness;
  // One bounce at full reflectance.
  const float whole = 1.0 - saturate(alpha * (0.2216 + 1.2953 * alpha + x * (1.2031 * alpha - 0.2821)) * x
                                         / max(0.9315 * alpha * alpha + x * (x + 1.4874 * alpha - 0.0276), 1e-6)
                                     + alpha * alpha * (0.3336 * alpha - 0.1962));
  // The part of it that Schlick's Fresnel adds toward grazing.
  const float grazing = clamp((0.9082 + x * (1.4746 * x - 2.4975) + roughness * (0.0249 + 0.7014 * x - 0.5416 * roughness))
                                  / (1.0 + x * (9.9266 * x - 0.1557) + roughness * (12.6414 * roughness - 0.0707 - 5.6782 * x)),
                              0.0, whole);
  SpecularResponse response;
  response.single = f0 * (whole - grazing) + grazing;
  response.energy = response.single * (1.0 + f0 * (1.0 - whole) / whole);
  return response;
}

#endif  // MGSV_SPECULAR_BRDF_HLSLI_
