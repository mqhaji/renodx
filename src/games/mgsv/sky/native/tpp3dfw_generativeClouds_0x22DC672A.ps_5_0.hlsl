// SPDX-License-Identifier: MIT

// Port of the game's cloud shader (tpp3dfw_generativeClouds), which replaces
// it in the main view while Sky is Enhanced (atmosphere/clouds).
//
// The clouds are the game's: its march, its far fog, and its light before
// the sky's change. The game blends them over the sky in sRGB-encoded values,
// which thins bright cloud edges and thickens dark ones; here they are blended
// in linear light (cloud_blend.hlsli), and their light follows the sky's
// change from the game's sky to the physical one (SkyChange), so they stay as
// bright against the sky as the game has them. The game's dither is left out,
// as in the sky ports under temporal reconstruction: it is a fixed pattern on
// the screen, and the float target has no steps for it to hide.

#include "../../atmosphere/clouds/cloud_blend.hlsli"
#include "../../atmosphere/clouds/cloud_march.hlsli"

// clang-format off
cbuffer cPSScene : register(b2) {
  struct
  {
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
  } g_psScene: packoffset(c0);
}

cbuffer cPSObject : register(b5) {
  struct
  {
    float4x4 m_viewWorld;
    float4x4 m_world;
    float4 m_useWeightCount;
    float4 m_localParam[4];
  } g_psObject: packoffset(c0);
}

cbuffer cPSMaterial : register(b4) {
  struct
  {
    float4 m_materials[8];
  } g_psMaterial: packoffset(c0);
}

cbuffer cPSSystem : register(b0) {
  struct
  {
    float4 m_param;
    float4 m_renderInfo;
    float4 m_renderBuffer;
    float4 m_dominantLightDir;
  } g_psSystem: packoffset(c0);
}
// clang-format on

SamplerState g_samplerLinear_Wrap_s : register(s10);
SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inLowEnergyTexture : register(t0);
Texture2D<float4> inPotentialTexture : register(t2);
Texture2D<float4> g_tex_fog : register(t12);

void main(
    float4 v0: COLOR0,
    float4 v1: TEXCOORD0,
    float4 v2: TEXCOORD1,
    float4 v3: SV_Position0,
    out float4 o0: SV_Target0) {
  float3 ray = normalize(v2.xyz - g_psScene.m_eyepos.xyz);
  ray.y = max(0.0, ray.y);
  const float2 marched = CloudMarch(inLowEnergyTexture, inPotentialTexture, g_samplerLinear_Wrap_s, g_psMaterial.m_materials, v2.xyz, ray, v0.x);
  const float cover = v0.x * (1.0 - marched.y);
  const float2 clip = float2(2.0, -2.0) * ((v3.xy - 0.5) / g_psSystem.m_renderInfo.xy) + float2(-1.0, 1.0);
  float4 fog = g_tex_fog.Sample(g_samplerLinear_Clamp_s, float2(0.0146484375, 0.123046875) * clip + float2(0.984375, 0.875));
  fog.rgb *= g_psScene.m_fogParam[1].y;
  const float3 sky_change = SkyChange(cloud_sky_change, g_samplerLinear_Clamp_s, ray);
  o0 = CloudBlendOutput(v3, CloudColor(g_psMaterial.m_materials, g_psObject.m_localParam[1].xyz, g_psScene.m_exposure.z, ray, marched.x, fog, sky_change), cover);
}
