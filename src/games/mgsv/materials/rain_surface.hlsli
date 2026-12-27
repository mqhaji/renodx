// Wet surfaces in rain. The game's rain pass rewrites the albedo and roughness of
// the whole view; the two ports in native/ do the same with a wetness model while
// Enhanced indirect lighting runs. Elsewhere the game's shader runs unchanged. A list
// the game replays after the mode was turned off still holds a port, which then gives
// the game's result.
//   RAIN_COVER   the variant that reads the game's map of rain shelters
#ifndef MGSV_RAIN_SURFACE_HLSLI_
#define MGSV_RAIN_SURFACE_HLSLI_

#include "../atmosphere/rain_cover.hlsli"
#include "material_record.hlsli"

cbuffer cPSScene : register(b2) {
  struct {
    float4x4 m_projectionView;
    float4x4 m_projection;
    float4x4 m_view;
    float4x4 m_shadowProjection;
    float4x4 m_shadowProjection2;
    float4 m_eyepos;
    float4 m_projectionParam;
    float4 m_viewportSize;
    float4 m_exposure;
    float4 m_fogParam[3];
    float4 m_fogColor;
    float4 m_cameraCenterOffset;
    float4 m_shadowMapResolutions;
  } g_psScene : packoffset(c0);
}

// [0] albedo ratio, roughness ratio, roughness threshold, cover height scale
// [2].x where the wetness starts, from the camera; [3].x inverse length of its
// fade-in; [3].y the roughness ratio for the range above the threshold
cbuffer cPSMaterial : register(b4) {
  struct {
    float4 m_materials[8];
  } g_psMaterial : packoffset(c0);
}

SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inViewportCaptureMap : register(t0);
Texture2D<float4> inAlbedoMap : register(t8);
Texture2D<float4> inMaterialMap : register(t11);
Texture2D<float4> inDepthMap : register(t12);

// Copies of the cube-material records as they were before this draw, which
// writes the same images. Both read as zero where the scene has no records.
Texture2D<float4> rain_material_color : register(t18);
Texture2D<uint4> rain_material_owner : register(t19);
Texture2D<uint> rain_capture_parameters : register(t20);

// Every location's rain data lowers this ratio from 1 to 0.55 as rain sets in.
static const float RAIN_ROUGHNESS_RATIO = 0.55;

// The most a water film scales a material's gloss, 1 minus the game's roughness, by
// (Lagarde 2013): loose ground soaks the water up and stays matte.
static const float WET_GLOSS_SCALE = 2.5;

// Materials that take up no water, a bit per ID; 100 to 199 repeat 0 to 99. They are
// those the palette gives a reflectance of 0.09 or more, metal and its paint, and
// skin (10) and leaves (43).
static const uint4 WATERPROOF_IDS = uint4(0xE007BC1Eu, 0xBF5FC814u, 0xFFFFFFFFu, 0x0000000Fu);

// The share of the diffuse light in a water film that its surface reflects back
// down (Lekner and Dorf 1988).
static const float WATER_INTERNAL_REFLECTANCE = 0.475;

// Porous materials take up water, and light then meets the material several
// times before it leaves, so they look darker and more saturated.
float3 DarkenWetAlbedo(float3 albedo, float porous_wetness) {
  return albedo * lerp(1.0, (1.0 - WATER_INTERNAL_REFLECTANCE) / (1.0 - WATER_INTERNAL_REFLECTANCE * albedo), porous_wetness);
}

void main(float4 screen : TEXCOORD0, float4 position : SV_Position0,
          out float4 wet_albedo : SV_Target0, out float4 wet_material : SV_Target1,
          out float4 record_color : SV_Target2, out uint4 record_owner : SV_Target3) {
  const int3 pixel = int3(position.xy, 0);
  const float4 albedo = inAlbedoMap.Load(pixel);
  const float4 material = inMaterialMap.Load(pixel);

  const bool enhanced = rain_capture_parameters.Load(int3(0, 0, 0)) != 0u;

  // The game keeps what is near the camera dry.
  const float view_z = g_psScene.m_projectionParam.z / (inDepthMap.Load(pixel).x - g_psScene.m_projectionParam.w);
  float wetness = enhanced ? 1.0 : saturate(g_psMaterial.m_materials[3].x * (view_z - g_psMaterial.m_materials[2].x));
#ifdef RAIN_COVER
  const float2 view_xy = g_psScene.m_projectionParam.xy * (screen.xy - g_psScene.m_cameraCenterOffset.xy) * view_z;
  wetness *= ReadRainOpenness(inViewportCaptureMap, g_samplerLinear_Clamp_s, mul(float4(view_xy, view_z, 1.0), g_psScene.m_view).xyw, 0.04);
#endif

  const float threshold = g_psMaterial.m_materials[0].z;
  wet_material = material;
  if (material.r >= threshold) {
    float film_roughness = threshold + g_psMaterial.m_materials[3].y * (material.r - threshold);
    if (enhanced) film_roughness = max(film_roughness, 1.0 - WET_GLOSS_SCALE * (1.0 - material.r));
    wet_material.r = lerp(material.r, film_roughness, wetness);
  }

  // Roughness stands in for the porosity of the others (Lagarde 2013). The game
  // darkens nothing.
  const uint id = (uint)round(material.b * 255.0) % 100u;
  const float porosity = (WATERPROOF_IDS[id / 32u] >> (id % 32u) & 1u) != 0u ? 0.0 : saturate(2.75 * material.r - 1.5);
  const float rain = saturate((1.0 - g_psMaterial.m_materials[0].y) / (1.0 - RAIN_ROUGHNESS_RATIO));
  const float porous_wetness = enhanced ? porosity * wetness * rain : 0.0;
  wet_albedo = float4(renodx::color::srgb::Encode(DarkenWetAlbedo(albedo.rgb, porous_wetness)), albedo.a);

  // Carry a record that describes the dry surface to its wet values; rain keeps
  // normal and depth. Any other record stays as it is, so it still reads as
  // changed or as another surface.
  record_color = float4(0.0, 0.0, 0.0, -1.0);
  record_owner = 0u;
  if (!enhanced) return;
  record_color = rain_material_color.Load(pixel);
  record_owner = rain_material_owner.Load(pixel);
  if (record_owner.w == 0u || record_color.a < 0.0 || !all(isfinite(record_color))
      || !MatchAlbedoUNorm(record_owner.x, PackMaterialUNorm(float4(renodx::color::srgb::Encode(saturate(albedo.rgb)), 0.0)))) {
    return;
  }
  record_color = float4(DarkenWetAlbedo(max(record_color.rgb, 0.0), porous_wetness), 1.0);
  record_owner = uint4(PackMaterialUNorm(wet_albedo), record_owner.y, PackMaterialUNorm(wet_material), record_owner.w);
}

#endif  // MGSV_RAIN_SURFACE_HLSLI_
