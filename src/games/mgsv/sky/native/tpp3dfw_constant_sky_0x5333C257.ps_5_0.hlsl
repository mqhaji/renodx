// SPDX-License-Identifier: MIT

// Port of the game's painted cloud layers (tpp3dfw_constant_sky), which
// replaces them in the main view while Sky is Enhanced (atmosphere/clouds):
// four texture layers on a dome that follows the camera, drawn just before
// the generative clouds. As in the port of those, the color follows the
// sky's change (SkyChange) and the output is blended in linear light
// (cloud_blend.hlsli), without the game's dither.

#include "../../atmosphere/clouds/cloud_blend.hlsli"

// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:25 2026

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
  } g_psScene : packoffset(c0);
}

cbuffer cPSObject : register(b5) {
  struct
  {
    float4x4 m_viewWorld;
    float4x4 m_world;
    float4 m_useWeightCount;
    float4 m_localParam[4];
  } g_psObject : packoffset(c0);
}

cbuffer cPSMaterial : register(b4) {
  struct
  {
    float4 m_materials[8];
  } g_psMaterial : packoffset(c0);
}

cbuffer cPSSystem : register(b0) {
  struct
  {
    float4 m_param;
    float4 m_renderInfo;
    float4 m_renderBuffer;
    float4 m_dominantLightDir;
  } g_psSystem : packoffset(c0);
}

SamplerState inCloudSampler_s : register(s0);
SamplerState inCylCloudSampler_s : register(s1);
SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inCloudTexture : register(t0);
Texture2D<float4> inCylCloudTexture : register(t1);
Texture2D<float4> g_tex_fog : register(t12);

// 3Dmigoto declarations
#define cmp -

void main(
    float4 v0: COLOR0,
    float4 v1: TEXCOORD0,
    float4 v2: TEXCOORD1,
    float4 v3: TEXCOORD2,
    float4 v4: TEXCOORD3,
    float2 v5: TEXCOORD5,
    float4 v6: SV_Position0,
    out float4 o0: SV_Target0) {
  float4 r0, r1, r2, r3, r4, r5, r6;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xy = float2(-0.5, -0.5) + v6.xy;
  r0.xy = r0.xy;
  r0.xy = r0.xy;
  r0.zw = r0.xy / g_psSystem.m_renderInfo.xy;
  r0.zw = float2(2, -2) * r0.zw;
  r0.zw = float2(-1, 1) + r0.zw;
  r0.zw = r0.zw;
  r1.xyz = v2.xyz;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r2.xyz = g_psScene.m_eyepos.xyz;
  r2.xyz = float3(0.00100000005, 0.00100000005, 0.00100000005) * r2.xyz;
  r2.xyz = -r2.xyz;
  r1.xyz = r2.xyz + r1.xyz;
  r1.w = dot(r1.xyz, r1.xyz);
  r1.w = rsqrt(r1.w);
  r1.xyz = r1.yxz * r1.www;
  r1.xyz = r1.xyz;
  r1.x = max(0, r1.x);
  r1.yz = r1.yz;
  r1.x = r1.x;
  r1.xyz = r1.xyz;
  r1.w = v4.w;
  r2.xyz = r1.yxz;
  r1.w = r1.w;
  r3.xyz = g_psMaterial.m_materials[0].xyz;
  r1.y = dot(r2.xyz, r3.xyz);
  r1.z = g_psMaterial.m_materials[3].w;
  r2.x = r1.z * r1.z;
  r2.x = -r2.x;
  r2.x = 1 + r2.x;
  r2.x = 0.0795774683 * r2.x;
  r1.z = r1.z * r1.y;
  r1.z = -r1.z;
  r1.z = 1 + r1.z;
  r1.z = r1.z * r1.z;
  r1.z = r2.x / r1.z;
  r1.z = r1.z;
  r2.x = g_psScene.m_exposure.z;
  r2.xyz = g_psObject.m_localParam[1].xyz * r2.xxx;
  r2.xyz = r2.xyz;
  r1.z = r1.w * r1.z;
  r3.xyz = r2.xyz * r1.zzz;
  r3.xyz = r3.xyz;
  r4.xyz = v4.xyz;
  r3.xyz = r3.xyz;
  r1.zw = v1.zw;
  r2.w = v0.y;
  r4.xyz = r4.xyz;
  r3.xyz = r3.xyz;
  r1.zw = r1.zw;
  r2.w = r2.w;
  r5.x = 0 + r1.z;
  r1.z = g_psMaterial.m_materials[5].y + r1.w;
  r5.z = 2 * r1.z;
  r1.z = inCylCloudTexture.Sample(inCylCloudSampler_s, r5.zx).w;
  r1.z = r1.z;
  r3.w = g_psMaterial.m_materials[4].x;
  r1.z = r1.z;
  r4.w = g_psMaterial.m_materials[7].y;
  r5.x = g_psMaterial.m_materials[7].z;
  r1.w = r4.w + r1.w;
  r6.x = 2 * r1.w;
  r6.y = v1.z;
  r1.w = inCylCloudTexture.Sample(inCylCloudSampler_s, r6.xy).y;
  r1.w = r1.w;
  r4.w = cmp(r1.z < 9.99999975e-05);
  r5.y = -r1.z;
  r5.y = max(r5.y, r1.z);
  r1.w = r5.x * r1.w;
  r5.x = log2(r5.y);
  r1.w = r5.x * r1.w;
  r1.w = exp2(r1.w);
  r1.w = r4.w ? 0 : r1.w;
  r1.z = r1.z * r1.w;
  r4.xyz = r4.xyz + r3.xyz;
  r1.z = r3.w * r1.z;
  r4.w = r1.z * r2.w;
  r4.xyz = r4.xyz;
  r4.w = r4.w;
  r1.z = v3.w;
  r1.z = r1.z;
  r1.w = g_psMaterial.m_materials[2].w;
  r2.w = r1.w * r1.w;
  r2.w = -r2.w;
  r2.w = 1 + r2.w;
  r2.w = 0.0795774683 * r2.w;
  r1.y = r1.w * r1.y;
  r1.y = -r1.y;
  r1.y = 1 + r1.y;
  r1.y = r1.y * r1.y;
  r1.y = r2.w / r1.y;
  r1.y = r1.y;
  r1.z = 0.5 * r1.z;
  r1.w = r1.y * r1.y;
  r1.y = r1.y + r1.w;
  r1.y = r1.z * r1.y;
  r1.yzw = r2.xyz * r1.yyy;
  r1.yzw = r1.yzw;
  r2.xyz = v3.xyz;
  r1.yzw = r1.yzw;
  r3.xy = v1.xy;
  r2.w = v0.w;
  r2.xyz = r2.xyz;
  r1.yzw = r1.yzw;
  r3.xy = r3.xy;
  r2.w = r2.w;
  r5.x = 0 + r3.x;
  r5.y = g_psMaterial.m_materials[0].w + r3.y;
  r3.zw = float2(2, 2) * r5.xy;
  r5.xyz = inCloudTexture.Sample(inCloudSampler_s, r3.zw).xyz;
  r5.xyz = r5.xyz;
  r3.z = g_psMaterial.m_materials[5].z;
  r3.w = dot(float3(1, 1, 1), r5.xyz);
  r3.w = 0.333330005 * r3.w;
  r5.y = g_psMaterial.m_materials[3].z;
  r5.z = g_psMaterial.m_materials[4].z;
  r5.x = 0;
  r5.xy = r5.xy + r3.xy;
  r5.xy = float2(2, 2) * r5.xy;
  r5.x = inCloudTexture.Sample(inCloudSampler_s, r5.xy).w;
  r5.x = r5.x;
  r5.x = r5.x;
  r5.y = -r3.w;
  r5.y = max(r5.y, r3.w);
  r5.x = r5.z * r5.x;
  r5.y = log2(r5.y);
  r5.x = r5.x * r5.y;
  r5.x = exp2(r5.x);
  r3.w = r5.x * r3.w;
  r3.w = 3 * r3.w;
  r5.xyz = r1.yzw + r2.xyz;
  r1.y = r3.z * r3.w;
  r5.w = r1.y * r2.w;
  r5.xyz = r5.xyz;
  r5.w = r5.w;
  r1.y = v0.z;
  r1.y = r1.y;
  r2.x = 0 + r3.x;
  r2.y = g_psMaterial.m_materials[4].y + r3.y;
  r1.zw = float2(3, 3) * r2.xy;
  r2.xyz = inCloudTexture.Sample(inCloudSampler_s, r1.zw).xyz;
  r2.xyz = r2.xyz;
  r1.z = g_psMaterial.m_materials[2].y;
  r1.w = dot(float3(1, 1, 1), r2.xyz);
  r1.w = 0.333330005 * r1.w;
  r2.y = g_psMaterial.m_materials[2].z;
  r2.z = g_psMaterial.m_materials[3].x;
  r2.x = 0;
  r2.xy = r3.xy + r2.xy;
  r2.xy = float2(3, 3) * r2.xy;
  r2.x = inCloudTexture.Sample(inCloudSampler_s, r2.xy).w;
  r2.x = r2.x;
  r2.x = r2.x;
  r2.y = -r1.w;
  r2.y = max(r2.y, r1.w);
  r2.x = r2.z * r2.x;
  r2.y = log2(r2.y);
  r2.x = r2.x * r2.y;
  r2.x = exp2(r2.x);
  r1.w = r2.x * r1.w;
  r1.w = 3 * r1.w;
  r1.z = r1.z * r1.w;
  r2.w = r1.z * r1.y;
  r2.xyz = r5.xyz;
  r2.w = r2.w;
  r1.y = v0.x;
  r1.y = r1.y;
  r6.x = 0 + r3.x;
  r6.y = g_psMaterial.m_materials[1].y + r3.y;
  r1.zw = float2(2, 2) * r6.xy;
  r6.xyz = inCloudTexture.Sample(inCloudSampler_s, r1.zw).xyz;
  r6.xyz = r6.xyz;
  r1.z = g_psMaterial.m_materials[1].z;
  r1.w = dot(float3(1, 1, 1), r6.xyz);
  r1.w = 0.333330005 * r1.w;
  r6.y = g_psMaterial.m_materials[1].x;
  r3.z = g_psMaterial.m_materials[5].x;
  r6.x = 0;
  r3.xy = r6.xy + r3.xy;
  r3.xy = float2(2, 2) * r3.xy;
  r3.x = inCloudTexture.Sample(inCloudSampler_s, r3.xy).w;
  r3.x = r3.x;
  r3.x = r3.x;
  r3.y = -r1.w;
  r3.y = max(r3.y, r1.w);
  r3.x = r3.z * r3.x;
  r3.y = log2(r3.y);
  r3.x = r3.x * r3.y;
  r3.x = exp2(r3.x);
  r1.w = r3.x * r1.w;
  r1.w = 3 * r1.w;
  r1.z = r1.z * r1.w;
  r3.w = r1.z * r1.y;
  r3.xyz = r5.xyz;
  r3.w = r3.w;
  r1.y = v5.x;
  r1.z = v5.y;
  r3.xyzw = r3.xyzw;
  r2.xyzw = r2.xyzw;
  r5.xyzw = r5.xyzw;
  r4.xyzw = r4.xyzw;
  r1.y = r1.y;
  r1.z = r1.z;
  r3.xyzw = r3.xyzw;
  r2.xyzw = r2.xyzw;
  r5.xyzw = r5.xyzw;
  r4.xyzw = r4.xyzw;
  r1.w = r3.w + r2.w;
  r1.w = r1.w + r5.w;
  r1.w = 9.99999975e-05 + r1.w;
  r6.x = -r1.w;
  r6.x = 1.44269502 * r6.x;
  r6.x = exp2(r6.x);
  r6.x = -r6.x;
  r6.w = 1 + r6.x;
  r3.xyz = r3.xyz * r3.www;
  r2.xyz = r2.xyz * r2.www;
  r2.xyz = r3.xyz + r2.xyz;
  r3.xyz = r5.xyz * r5.www;
  r2.xyz = r3.xyz + r2.xyz;
  r6.xyz = r2.xyz / r1.www;
  r6.w = r6.w;
  r1.w = -r4.w;
  r1.w = 1.44269502 * r1.w;
  r1.w = exp2(r1.w);
  r1.w = -r1.w;
  r4.w = 1 + r1.w;
  r4.xyz = r4.xyz;
  r4.w = r4.w;
  r4.xyzw = r4.xyzw;
  r6.xyzw = r6.xyzw;
  r2.xyz = r4.xyz * r4.www;
  r1.w = -r4.w;
  r1.w = 1 + r1.w;
  r3.xyz = r6.xyz * r1.www;
  r2.xyz = r3.xyz + r2.xyz;
  r2.w = max(r6.w, r4.w);
  r2.xyz = r2.xyz;
  r2.w = r2.w;
  r2.xyzw = r2.xyzw;
  r1.z = r1.z;
  r3.xyz = r2.xyz * r1.yyy;
  r1.y = -r1.z;
  r1.y = 1 + r1.y;
  r1.w = -r2.w;
  r1.w = 1 + r1.w;
  r1.y = r1.y * r1.w;
  r1.y = r1.z + r1.y;
  r2.xyz = r3.xyz * r1.yyy;
  r2.w = r2.w;
  r1.y = r2.w * r2.w;
  r2.xyzw = r2.xyzw * r1.yyyy;
  r2.xyzw = r2.xyzw;
  r1.x = r1.x;
  r2.xyzw = r2.xyzw;
  r0.zw = r0.zw;
  r1.x = r1.x;
  r2.xyzw = r2.xyzw;
  r0.zw = r0.zw;
  r0.zw = r0.zw;
  r0.zw = r0.zw;
  r0.zw = float2(0.0146484375, 0.123046875) * r0.zw;
  r0.zw = float2(0.015625, 0.125) + r0.zw;
  r0.zw = float2(0.96875, 0.75) + r0.zw;
  r3.xyzw = g_tex_fog.Sample(g_samplerLinear_Clamp_s, r0.zw).xyzw;
  r0.z = g_psScene.m_fogParam[1].y;
  r3.xyz = r3.xyz * r0.zzz;
  r3.xyz = r3.xyz;
  r3.w = r3.w;
  r3.xyzw = r3.xyzw;
  r3.xyzw = r3.xyzw;
  r0.z = g_psMaterial.m_materials[7].x;
  r0.w = g_psMaterial.m_materials[5].w;
  r1.y = g_psMaterial.m_materials[6].x;
  r1.z = g_psMaterial.m_materials[6].y;
  r1.x = -1 + r1.x;
  r0.z = r0.z;
  r0.w = r0.w;
  r1.y = r1.y;
  r1.z = r1.z;
  r1.x = r1.x * r1.z;
  r1.x = max(0, r1.x);
  r1.x = min(1, r1.x);
  r1.y = r1.y * r1.x;
  r1.x = r1.y + r1.x;
  r1.y = 1 + r1.y;
  r1.x = r1.x / r1.y;
  r0.w = r1.x * r0.w;
  r0.z = r0.z + r0.w;
  r0.z = r0.z;
  r0.z = r0.z;
  r1.xyz = r3.xyz * r0.zzz;
  r0.w = -r3.w;
  r0.w = 1 + r0.w;
  r0.z = r0.w * r0.z;
  r0.z = -r0.z;
  r0.z = 1 + r0.z;
  // Mod edit: the clouds' light, before their far fog, follows the sky's
  // change along the view.
  r2.xyz *= SkyChange(cloud_sky_change, g_samplerLinear_Clamp_s, v2.xyz - 0.001 * g_psScene.m_eyepos.xyz);
  r3.xyz = r2.xyz * r0.zzz;
  r2.xyz = r3.xyz + r1.xyz;
  r2.w = r2.w;
  r2.xyzw = r2.xyzw;
  r2.xyzw = r2.xyzw;
  r2.xyzw = r2.xyzw;
  // Mod edit: the color and cover blended in linear light, without the
  // game's dither and sRGB curve.
  o0 = CloudBlendOutput(v6, max(0.0, r2.xyz), max(0.0, r2.w));
  return;
}
