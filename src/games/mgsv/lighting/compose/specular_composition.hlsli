// SPDX-License-Identifier: MIT
#ifndef MGSV_SPECULAR_COMPOSITION_HLSLI_
#define MGSV_SPECULAR_COMPOSITION_HLSLI_

#include "../../atmosphere/sky/atmosphere.hlsli"
#include "../../materials/brdf.hlsli"
#include "../../materials/material_record.hlsli"
#include "../../shared.h"
// Mod additions to the game's six deferred composition shaders for enhanced
// indirect lighting. captured_environment is the environment specular the
// native light draws added, in linear light; its alpha is 0 where nothing was
// captured, 2 where sky_openness holds a value, else 1.
Texture2D<float4> captured_environment : register(t16);
// Identify materials that bake a cube map into albedo.
Texture2D<uint4> resolved_material_owner : register(t17);
Texture2D<float4> resolved_normal : register(t18);
Texture2D<float4> resolved_material : register(t19);
Texture2D<float4> resolved_material_color : register(t20);
Texture2D<float4> material_palette : register(t21);
// The sky environment map with its level texels, unbound while the physical sky
// is not drawn.
Texture2D<float4> sky_environment : register(t22);
Texture2D<float4> sky_environment_level : register(t23);
// With DLSS or FSR the samplers the game's shaders use can carry a mip bias
// (reconstruction/mip_bias.hpp), which Direct3D adds to SampleLevel's level too.
// Those shaders leave this one alone.
SamplerState sky_environment_sampler : register(s13);
// The share of the sky's light that reaches the surface, per color channel
// (gtvbgi_add.cs_5_0.hlsl).
Texture2D<float3> sky_openness : register(t24);

// The host binds the environment capture only for the view whose diffuse gather
// and late reflections also run. Other views draw with these same shaders and
// keep the game's light. So does every view under the vanilla tone mapper,
// where the mode is off.
bool UsesEnhancedIndirectLighting() {
  if (!CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING) return false;
  uint width, height;
  captured_environment.GetDimensions(width, height);
  return width != 0u && height != 0u;
}

// Composes a pixel's light in place of the game's albedo * diffuse plus specular,
// times AO. False where the game's stays.
//
// - Diffuse light loses what the surface's interface reflects, so that the two
//   never add up to more than arrives. GT-VBGI has already applied its AO to it.
// - Direct highlights keep their own shadows and no AO.
// - The sky's reflection is the sky environment map over the mirror lobe, by the
//   share of the sky that is open over the surface. The game's is not used: its
//   strength follows the weather and falls to nothing on rough surfaces and in
//   rain. A cube baked into albedo stands in for the surroundings where it is
//   brighter than that. Without a sky map the game's reflection stays, with its
//   AO, the cube and in rain the wet cube.
//
// environment_output receives the environment light in this pixel, which the
// enhanced reflections replace, with alpha 1. The rays learn from it how open
// the sky is (sssr_trace.cs_6_8.hlsl). Alpha -1 means nothing can be replaced.
// The caller then multiplies it by its fog transmission, which leaves that
// transmission in alpha.
bool ComposeEnhancedLighting(float2 uv, Texture2D<float4> scene_depth, float4 projection, float2 center_offset, float4x4 view_to_world,
                             float native_visibility, float3 native_specular, float3 native_albedo, float3 diffuse,
                             out float3 light, out float4 environment_output, float3 wet_cube = 0.0) {
  light = 0.0;
  environment_output = float4(0.0, 0.0, 0.0, -1.0);
  if (!UsesEnhancedIndirectLighting()) return false;
  uint width, height;
  captured_environment.GetDimensions(width, height);
  const int2 pixel = clamp(int2(uv * float2(width, height)), 0, int2(width, height) - 1);
  const MaterialRecord material = LoadMaterialRecord(resolved_material_color, resolved_material_owner, pixel, uint2(width, height),
                                                     native_albedo, resolved_normal.Load(int3(pixel, 0)),
                                                     resolved_material.Load(int3(pixel, 0)), scene_depth.Load(int3(pixel, 0)).x);
  const SpecularMaterial surface = LoadSpecularMaterial(material_palette, material);
  const float3 view = normalize(float3((float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - center_offset) * projection.xy, 1.0));
  float3 reflected = 0.0;
  if (surface.valid && all(isfinite(material.normal))) {
    reflected = surface.rate * GetSpecularResponse(surface.f0, abs(dot(material.normal, view)), surface.roughness).energy;
  }
  const float3 cube = max(native_albedo - material.albedo, 0.0) * diffuse;
  light = (native_albedo * diffuse - cube) * (1.0 - reflected);

  // The captured environment must be part of the specular sum, within FP16
  // rounding; otherwise the split into direct and environment is unknown.
  const float4 captured = captured_environment.Load(int3(pixel, 0));
  const float3 rounding = max(abs(captured.rgb), abs(native_specular)) * (2.0 / 1024.0) + 1.2e-7;
  if (captured.a < 0.5 || !all(isfinite(captured)) || !all(isfinite(native_specular)) || any(captured.rgb > native_specular + rounding)) {
    light += native_visibility * native_specular + cube + wet_cube;
    return true;
  }
  float3 environment = native_visibility * captured.rgb + cube + wet_cube;
  if (surface.valid && captured.a >= 1.5 && sky_environment_level.Load(int3(0, 0, 0)).a > 0.5) {
    const float3 mirror = mul(reflect(view, material.normal), (float3x3)view_to_world);
    const float3 sky = sky_environment.SampleLevel(sky_environment_sampler, SkyEnvironmentUv(mirror), SkyEnvironmentMip(surface.roughness * surface.roughness)).rgb;
    environment = max(sky_openness.Load(int3(pixel, 0)) * reflected * sky, cube);
  }
  light += max(native_specular - captured.rgb, 0.0) + environment;
  if (material.albedo_known) environment_output = float4(environment, 1.0);
  return true;
}
#endif
