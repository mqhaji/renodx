// SPDX-License-Identifier: MIT
#ifndef MGSV_SPECULAR_COMPOSITION_HLSLI_
#define MGSV_SPECULAR_COMPOSITION_HLSLI_

#include "../../atmosphere/sky/atmosphere.hlsli"
#include "../../materials/material_record.hlsli"
#include "../../shared.h"
// Mod additions to the game's six deferred composition shaders for enhanced
// indirect lighting. captured_environment is the environment specular the
// native light draws added (alpha >= 0.5 where captured); the resolved_*
// inputs identify materials that bake a cube map into albedo.
Texture2D<float4> captured_environment : register(t16);
Texture2D<uint4> resolved_material_owner : register(t17);
Texture2D<float4> resolved_normal : register(t18);
Texture2D<float4> resolved_material : register(t19);
Texture2D<float4> resolved_material_color : register(t20);
// For the rain compositions: the game's specular palette, and the sky environment
// map with its level texels, unbound while the physical sky is not drawn.
Texture2D<float4> material_palette : register(t21);
Texture2D<float4> sky_environment : register(t22);
Texture2D<float4> sky_environment_level : register(t23);

// The host binds the environment capture only for the view whose diffuse gather
// and late reflections also run. Other views draw with these same shaders and
// keep the game's occlusion and environment light. So does every view under
// the vanilla tone mapper, where the mode is off.
bool UsesEnhancedIndirectLighting() {
  if (!CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING) return false;
  uint width, height;
  captured_environment.GetDimensions(width, height);
  return width != 0u && height != 0u;
}

// The native composition multiplies diffuse plus specular by its AO
// (native_visibility). With enhanced indirect lighting, the caller applies AO
// to specular only, since diffuse already has GT-VBGI's ambient-only AO. This
// returns (1 - native_visibility) * direct specular to add back, so AO darkens
// only the environment part of specular; direct highlights keep their own
// shadows.
//
// environment_output receives the environment light in this pixel that the
// enhanced reflections will replace: AO-scaled captured environment, any cube
// baked into albedo, and the rain shader's wet environment, in linear light with
// alpha 1. Alpha -1 means nothing can be replaced. The caller then multiplies
// it by its own fog transmission, which leaves that transmission in alpha.
float3 GetEnvironmentSpecularCorrection(float2 uv, Texture2D<float4> scene_depth, float native_visibility, float3 native_specular,
    float3 native_albedo, float3 diffuse, out float4 environment_output, float3 wet_environment = 0.0) {
  environment_output = float4(0.0, 0.0, 0.0, -1.0);
  if (!UsesEnhancedIndirectLighting()) return 0.0;
  uint width, height;
  captured_environment.GetDimensions(width, height);
  const int2 pixel = clamp(int2(uv * float2(width, height)), 0, int2(width, height) - 1);
  const float4 environment = captured_environment.Load(int3(pixel, 0));
  if (environment.a < 0.5 || !all(isfinite(environment)) || !all(isfinite(native_specular))) return 0.0;
  // The captured environment must be part of the specular sum, within FP16
  // rounding; otherwise the split into direct and environment is unknown.
  const float3 rounding = max(abs(environment.rgb), abs(native_specular)) * (2.0 / 1024.0) + 1.2e-7;
  if (any(environment.rgb > native_specular + rounding)) return 0.0;
  const float3 direct = max(native_specular - environment.rgb, 0.0);
  const MaterialRecord material = LoadMaterialRecord(resolved_material_color, resolved_material_owner, pixel, uint2(width, height),
                                                     native_albedo, resolved_normal.Load(int3(pixel, 0)),
                                                     resolved_material.Load(int3(pixel, 0)), scene_depth.Load(int3(pixel, 0)).x);
  if (material.albedo_known) {
    // A material cube is packed into albedo, while rain adds its environment
    // after the lighting sum. Scene color has both.
    // Diffuse light carries no native AO here; GT-VBGI already applied its own.
    const float3 material_cube = max(native_albedo - material.albedo, 0.0) * diffuse;
    environment_output = float4(native_visibility * environment.rgb + material_cube + wet_environment, 1.0);
  }
  return (1.0 - native_visibility) * direct;
}

// The game scales its wet cube by the rain's strength times 0.65 to 0.9,
// depending on the location.
static const float RAIN_FULL_REFLECTION = 0.65;

// The sky's light that a rain-wet surface mirrors, in place of the game's wet
// cube, which is one fixed image at a fixed brightness. In rain the game's own
// sky reflection is off, so this is where the reflection rays learn how open the
// sky is (sssr_trace.cs_6_8.hlsl); like the environment light they expect, it has
// the game's level of sky light. Without a sky map the cube stays.
float3 GetWetEnvironment(float3 wet_cube, float3 mirror, float no_v, float4 native_material, float openness, SamplerState linear_clamp) {
  const float4 sky_level = sky_environment_level.Load(int3(0, 0, 0));
  if (!UsesEnhancedIndirectLighting() || sky_level.a <= 0.5) return wet_cube;
  MaterialRecord record = (MaterialRecord)0;
  record.native = native_material;
  record.id = (uint)round(saturate(native_material.b) * 255.0);
  const SpecularMaterial surface = LoadSpecularMaterial(material_palette, record);
  if (!surface.valid) return wet_cube;
  // A fit of the rays' response to even light (GetSpecularResponse in
  // materials/brdf.hlsli), within 12% at wet roughness.
  const float grazing = exp(0.37 - 3.915 * surface.roughness) * pow(saturate(1.0 - no_v), 3.394 + 1.196 * surface.roughness);
  const float3 sky = sky_level.rgb * sky_environment.SampleLevel(linear_clamp, SkyEnvironmentUv(mirror), SkyEnvironmentMip(surface.roughness * surface.roughness)).rgb;
  return openness * surface.rate * lerp(grazing, 1.0, surface.f0) * sky;
}
#endif
