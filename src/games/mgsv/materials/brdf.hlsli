// SPDX-License-Identifier: MIT
// Copyright and license notices: ../lighting/indirect/README.md#credits-and-license.

// The specular BRDF every lighting pass shares: GGX with height-correlated Smith
// masking, Schlick Fresnel and energy compensation. Materials come from
// material_record.hlsli.
#ifndef SRC_GAMES_MGSV_MATERIALS_BRDF_HLSLI_
#define SRC_GAMES_MGSV_MATERIALS_BRDF_HLSLI_

static const float SPECULAR_MIN_ALPHA = 1e-4;

// Tokuyoshi and Eto (2024), visible GGX normals from a cap cut short of most of
// the normals whose reflection goes below the surface. The caller supplies the
// view in an orthonormal tangent frame with N = (0,0,1), above the surface. The
// reflected direction's density is D / (2 (bound NoV + root)), with root the
// view's Smith root, sqrt(alpha^2 + (1 - alpha^2) NoV^2).
float3 SampleSpecularVisibleNormal(float3 view, float alpha, float2 sample, out float bound) {
  const float3 stretched = normalize(float3(alpha * view.xy, view.z));
  const float a2 = alpha * alpha;
  const float reach = 1.0 + length(view.xy);
  const float reach2 = reach * reach;
  bound = (1.0 - a2) * reach2 / (reach2 + a2 * view.z * view.z);
  const float lowest = bound * stretched.z;
  const float height = (1.0 - sample.x) * (1.0 + lowest) - lowest;
  const float angle = 2.0 * 3.14159265358979323846 * sample.y;
  const float3 cap = float3(sqrt(saturate(1.0 - height * height)) * float2(cos(angle), sin(angle)), height);
  const float3 normal = stretched + cap;
  return normalize(float3(alpha * normal.xy, normal.z));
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

#endif  // SRC_GAMES_MGSV_MATERIALS_BRDF_HLSLI_
