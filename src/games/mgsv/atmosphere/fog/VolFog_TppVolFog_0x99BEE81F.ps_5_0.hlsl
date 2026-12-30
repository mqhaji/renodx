// SPDX-License-Identifier: MIT
// Port of VolFog_TppVolFog_ps (0x99BEE81F), after the embedded source: lifts
// the native saturate(rgb) ceiling by 1 / CUSTOM_POST_SCENE_EXPOSURE_SCALE so
// post-scene exposure does not clamp the RGBA16F fog volume prematurely.
#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"

static const float PI = 3.14159265;

Texture2D<float4> inInterruptTexture : register(t0);

float MiePhase(float costheta, float k, float ratio) {
  const float p = (1.0 / (4.0 * PI)) * (1.0 - k * k) / ((1.0 - k * costheta) * (1.0 - k * costheta));
  return ratio + (1.0 - ratio) * p;
}

float RayleighPhase(float costheta) {
  return (3.0 / (16.0 * PI)) * (1.0 + costheta * costheta);
}

float CalcAlphaFromScreeningTexture(float3 ssPos, float margin) {
  const float2 offset = -0.5 * g_psSystem.m_renderBuffer.zw;
  const float4 texColor = inInterruptTexture.Sample(g_samplerLinear_Clamp, ssPos.xy + offset);
  const float2 depth = texColor.xz;
  const float2 alpha = texColor.yw;
  const float2 t = saturate((depth + margin - ssPos.zz) / margin);
  const float2 a = t * alpha + (1.0 - t);
  return a.x * a.y;
}

float2 NGlobalOpticalDepth(float3 inWorldPos) {
  const float near = g_psMaterial.m_materials[0].z;
  const float power = g_psMaterial.m_materials[1].w;
  const float3 cameraPos = g_psObject.m_localParam[0].xyz;
  const float3 sunDir = g_psObject.m_localParam[1].xyz;
  const float3 r = inWorldPos - cameraPos;
  const float viewLength = length(r);
  const float3 viewDir = r / max(viewLength, 1e-4);
  const float opticalDepth = pow(max(0.0, viewLength - near), power);
  return float2(opticalDepth, dot(sunDir, viewDir));
}

float4 NGlobalFogColor(float inOpticalDepth, float inViewSunAngle, float inRainAlpha) {
  const float representativeDensity = g_psMaterial.m_materials[0].x;
  const float mieRatio = g_psMaterial.m_materials[0].y;
  const float3 sunIntensity = g_psMaterial.m_materials[0].www;
  const float3 skyLum = g_psMaterial.m_materials[1].xyz;
  const float3 selfLum = g_psMaterial.m_materials[7].xyz;
  const float3 betaU = g_psMaterial.m_materials[3].www;
  const float3 betaM = g_psMaterial.m_materials[2].xyz;
  const float3 betaR = g_psMaterial.m_materials[3].xyz;
  const float mieK = g_psMaterial.m_materials[2].w * inRainAlpha;
  const float3 phase = betaM * MiePhase(inViewSunAngle, mieK, mieRatio) + betaR * RayleighPhase(inViewSunAngle);
  const float3 betaTotal = betaM + betaR + betaU;
  float3 color = (skyLum * betaU + sunIntensity * phase) / max(1e-6, betaTotal) * (1.0 - exp(-betaTotal * inOpticalDepth));
  const float alpha = exp(-inOpticalDepth * representativeDensity);
  color += selfLum * (1.0 - alpha);
  return float4(color, alpha);
}

float4 NComputeOutputColor(float4 inColor) {
  const float n = g_psScene.m_fogParam[1].y;
  return float4(clamp(inColor.rgb / n, 0.0, 1.0 / CUSTOM_POST_SCENE_EXPOSURE_SCALE), saturate(inColor.a));
}

float4 main(
    float3 inWorldPos : TEXCOORD0,
    float3 inRainSsPos : TEXCOORD1) : SV_Target0 {
  const float rainAlpha = CalcAlphaFromScreeningTexture(inRainSsPos, 0.001);
  const float2 optical = NGlobalOpticalDepth(inWorldPos);
  return NComputeOutputColor(NGlobalFogColor(optical.x, optical.y, rainAlpha));
}
