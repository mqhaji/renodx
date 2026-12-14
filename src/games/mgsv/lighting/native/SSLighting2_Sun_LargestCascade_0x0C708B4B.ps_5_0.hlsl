// Port of the native sun light for the largest shadow cascade. The mod adds PCSS
// shadow-map filtering and Bend Studio's contact shadows on direct light, writes
// the environment specular term to an extra output, and clears reflection readiness.
#include "../../atmosphere/clouds/cloud_shadow.hlsli"
#include "../shadows/screen_space_shadows.hlsli"

// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:21 2026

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

cbuffer cPSLight : register(b3) {
  struct
  {
    float4 m_lightParams[11];
  } g_psLight : packoffset(c0);
}

SamplerState g_samplerPoint_Wrap_s : register(s8);
SamplerState g_samplerPoint_Clamp_s : register(s9);
SamplerState g_samplerLinear_Wrap_s : register(s10);
SamplerState g_samplerLinear_Clamp_s : register(s11);
SamplerComparisonState g_samplerComparisonLess_Linear_Clmap_s : register(s15);
Texture2D<float4> g_NormalTexture : register(t0);
Texture2D<float4> g_SpecularTexture : register(t1);
Texture2D<float4> g_DepthTexture : register(t2);
Texture2D<float4> g_ShadowTexture : register(t3);
Texture2D<float4> g_CloudTexture : register(t4);
Texture2D<float> cloud_shadow_map : register(t24);
Texture3D<float4> g_lut2 : register(t8);
Texture2D<float4> g_lut1 : register(t9);
Texture2D<float4> g_MaterialTexture : register(t10);
Texture2D<float4> g_RandomTexture : register(t12);
Texture2D<float4> g_WorldShadowMask : register(t13);
Texture2D<float4> g_SkyReflectTexture : register(t15);

// 3Dmigoto declarations
#define cmp -

void main(
    float4 v0 : SV_Position0,
    float4 v1 : TEXCOORD0,
    float4 v2 : TEXCOORD1,
    out float4 o0 : SV_Target0,
    out float4 o1 : SV_Target1,
    out float4 o2 : SV_Target2,
    out float4 specular_reset : SV_Target3) {
  float4 r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14, r15, r16;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xyzw = float4(-0.5, -0.5, -0.5, -0.5) + v0.xyxy;
  r1.xyz = v2.xyw;
  r1.xyz = r1.xyz;
  r1.xy = r1.xy / r1.zz;
  r1.xy = r1.xy;
  r1.xy = r1.xy;
  r1.xy = r1.xy;
  r2.xyz = g_NormalTexture.Sample(g_samplerPoint_Wrap_s, r1.xy).xyz;
  r2.xyz = r2.xyz;
  r3.xyzw = g_SpecularTexture.Sample(g_samplerPoint_Wrap_s, r1.xy).yxzw;
  r1.x = g_DepthTexture.Sample(g_samplerPoint_Wrap_s, r1.xy).x;
  r1.x = r1.x;
  r2.xyz = r2.xyz;
  r1.yz = float2(2, 2) * r2.xy;
  r1.yz = float2(-1, -1) + r1.yz;
  r1.w = r2.z * r2.z;
  r1.w = 2 * r1.w;
  r2.z = -1 + r1.w;
  r1.w = r2.z * r2.z;
  r1.w = -r1.w;
  r1.w = 1 + r1.w;
  r4.xy = r1.yz * r1.ww;
  r1.y = dot(r1.yz, r1.yz);
  r1.y = r1.w * r1.y;
  r1.y = 1.00000001e-07 + r1.y;
  r1.y = rsqrt(r1.y);
  r2.xy = r4.xy * r1.yy;
  r2.xy = r2.xy;
  r2.z = r2.z;
  r2.xyz = r2.xyz;
  r1.y = r3.y;
  r3.x = r3.x;
  r3.z = r3.z;
  r3.w = r3.w;
  r2.xyz = r2.xyz;
  r3.z = r3.z;
  r3.x = r3.x;
  r1.y = r1.y;
  r3.w = r3.w;
  r1.x = r1.x;
  r1.x = r1.x;
  r4.xyz = v1.xyw;
  r1.x = r1.x;
  r4.xyz = r4.xyz;
  r1.zw = r4.xy / r4.zz;
  r4.xy = -g_psScene.m_cameraCenterOffset.xy;
  r1.zw = r4.xy + r1.zw;
  r1.x = r1.x;
  r4.xyzw = g_psScene.m_projectionParam.xyzw;
  r1.zw = r4.xy * r1.zw;
  r2.w = -r4.w;
  r1.x = r2.w + r1.x;
  r4.z = r4.z / r1.x;
  r5.z = r4.z;
  r4.xy = r5.zz * r1.zw;
  r5.xy = r4.xy;
  r4.w = 1;
  r5.xy = r5.xy;
  r5.z = r5.z;
  r5.w = 1;
  r5.xyzw = r5.xyzw;
  r1.x = dot(r5.xyz, r5.xyz);
  r1.x = rsqrt(r1.x);
  r1.xzw = r5.xyz * r1.xxx;
  r5.xyzw = r5.xyzw;
  r1.xzw = r1.xzw;
  r6.xyz = g_psLight.m_lightParams[0].xyz;
  r7.xyz = g_psLight.m_lightParams[1].xyz * g_psScene.m_exposure.zzz;
  r7.w = g_psLight.m_lightParams[1].w;
  r6.xyz = r6.xyz;
  r7.xyzw = r7.xyzw;
  r5.xyzw = r5.xyzw;
  r0.xyzw = r0.xyzw;
  r5.xyzw = r5.xyzw;
  r0.xyzw = r0.xyzw;
  r8.x = 0.5 / g_psScene.m_shadowMapResolutions.x;
  r8.y = 0.5 / g_psScene.m_shadowMapResolutions.x;
  r9.x = dot(r4.xyzw, g_psScene.m_shadowProjection._m00_m10_m20_m30);
  r9.y = dot(r4.xyzw, g_psScene.m_shadowProjection._m01_m11_m21_m31);
  r9.z = dot(r4.xyzw, g_psScene.m_shadowProjection._m02_m12_m22_m32);
  const float3 shadow_projected = r9.xyz;
  const float3 shadow_projected_dx = ddx(shadow_projected);
  const float3 shadow_projected_dy = ddy(shadow_projected);
  r9.xyz = r9.xyz;
  r9.xyz = r9.xyz;
  r8.zw = r0.zw;
  r2.w = 1 / g_psScene.m_shadowMapResolutions.x;
  r6.w = 8 * r2.w;
  r6.w = -r6.w;
  r6.w = 1 + r6.w;
  r10.xy = r6.ww * r6.ww;
  r10.z = g_psScene.m_shadowProjection2._m33;
  r10.z = r10.z;
  r10.w = r10.y;
  r10.z = cmp(0 != r10.z);
  if (r10.z != 0) {
    r8.zw = float2(0.03125, 0.03125) * r8.zw;
    r8.zw = g_RandomTexture.Sample(g_samplerLinear_Wrap_s, r8.zw).xy;
    r8.z = max(r8.z, r8.w);
    r8.w = 0.00249999994 * r8.z;
    r8.z = g_psScene.m_shadowMapResolutions.x * r8.z;
    r8.z = r8.z / 4;
    r2.w = r8.z * r2.w;
    r2.w = -r2.w;
    r2.w = r6.w + r2.w;
    r2.w = r2.w * r2.w;
    r10.w = 1 * r2.w;
  } else {
    r8.w = 0;
  }
  r2.w = g_psScene.m_shadowProjection2._m30;
  r2.w = r2.w;
  r9.w = 0;
  r11.x = g_psScene.m_shadowProjection2._m00;
  r11.y = g_psScene.m_shadowProjection2._m01;
  r11.z = g_psScene.m_shadowProjection2._m02;
  r11.w = g_psScene.m_shadowProjection2._m03;
  r11.xyzw = r11.xyzw;
  r12.x = g_psScene.m_shadowProjection2._m10;
  r12.y = g_psScene.m_shadowProjection2._m11;
  r12.z = g_psScene.m_shadowProjection2._m12;
  r12.w = g_psScene.m_shadowProjection2._m13;
  r12.xyzw = r12.xyzw;
  r13.x = g_psScene.m_shadowProjection2._m20;
  r13.y = g_psScene.m_shadowProjection2._m21;
  r13.z = g_psScene.m_shadowProjection2._m22;
  r13.w = g_psScene.m_shadowProjection2._m23;
  r13.xyzw = r13.xyzw;
  r14.xyz = r11.www * r9.xyz;
  r11.xyz = r14.xyz + r11.xyz;
  r11.w = 1;
  r14.xyz = r12.www * r9.xyz;
  r12.xyz = r14.xyz + r12.xyz;
  r12.w = 2;
  r14.xyz = r13.www * r9.xyz;
  r13.xyz = r14.xyz + r13.xyz;
  r13.w = 3;
  r6.w = 1 + r9.z;
  r9.z = r6.w * r2.w;
  r6.w = 1 + r11.z;
  r11.z = r6.w * r2.w;
  r6.w = 1 + r12.z;
  r12.z = r6.w * r2.w;
  r6.w = 1 + r13.z;
  r13.z = r6.w * r2.w;
  r14.xy = r9.xy * r9.xy;
  r14.zw = r11.xy * r11.xy;
  r15.xy = r12.xy * r12.xy;
  r10.xy = cmp(r10.xy >= r14.xy);
  r10.xy = r10.xy ? float2(1, 1) : float2(0, 0);
  r2.w = cmp(r9.z >= r8.w);
  r2.w = r2.w ? 1 : 0;
  r10.zw = r10.ww;
  r14.xy = cmp(r10.zw >= r14.zw);
  r14.xy = r14.xy ? float2(1, 1) : float2(0, 0);
  r6.w = cmp(r11.z >= r8.w);
  r6.w = r6.w ? 1 : 0;
  r10.zw = cmp(r10.zw >= r15.xy);
  r10.zw = r10.zw ? float2(1, 1) : float2(0, 0);
  r8.z = cmp(r12.z >= r8.w);
  r8.z = r8.z ? 1 : 0;
  r8.w = r10.x * r10.y;
  r15.xyzw = r8.wwww * r2.wwww;
  r2.w = r14.x * r14.y;
  r2.w = r2.w * r6.w;
  r6.w = r10.z * r10.w;
  r6.w = r6.w * r8.z;
  r8.z = -r15.w;
  r8.z = 1 + r8.z;
  r10.xyzw = r8.zzzz * r2.wwww;
  r2.w = -r10.w;
  r2.w = 1 + r2.w;
  r2.w = r8.z * r2.w;
  r14.xyzw = r6.wwww * r2.wwww;
  r6.w = -r14.w;
  r6.w = 1 + r6.w;
  r2.w = r6.w * r2.w;
  r16.xyzw = float4(1, 1, 1, 1) * r2.wwww;
  r9.xyzw = r15.xyzw * r9.xyzw;
  r10.xyzw = r11.xyzw * r10.xyzw;
  r9.xyzw = r10.xyzw + r9.xyzw;
  r10.xyzw = r14.xyzw * r12.xyzw;
  r9.xyzw = r10.xyzw + r9.xyzw;
  r10.xyzw = r16.xyzw * r13.xyzw;
  r9.xyzw = r10.wxyz + r9.wxyz;
  r9.w = max(9.99999997e-07, r9.w);
  r9.xyz = r9.xyz;
  r9.w = r9.w;
  r9.xyzw = r9.xyzw;
  r9.x = r9.x;
  r8.zw = float2(0.5, 0.5) * r9.yz;
  r10.xy = float2(0.5, 0.5) + r8.zw;
  r2.w = -r10.y;
  r10.z = 1 + r2.w;
  r8.zw = float2(0.5, 0.5) * r10.xz;
  r10.xy = float2(2, 2) * r8.xy;
  r10.xy = -r10.xy;
  r10.xy = float2(1, 1) + r10.xy;
  r8.zw = min(r10.xy, r8.zw);
  r2.w = -1 + r9.x;
  r2.w = max(0, r2.w);
  r2.w = min(1, r2.w);
  r6.w = r9.x / 2;
  r9.x = -r2.w;
  r10.x = r9.x + r6.w;
  r10.y = 0.5 * r2.w;
  r8.zw = r10.xy + r8.zw;
  r9.yz = r8.zw + r8.xy;
  r9.yz = r9.yz;
  r9.w = r9.w;
  r0.xyzw = r0.xyzw;
  r9.yzw = r9.yzw;
  r0.xyzw = r0.xyzw;
  r9.yzw = r9.yzw;
  r0.xyzw = r0.xyzw;
  r0.xyzw = r0.xyzw / float4(2, 2, 2, 2);
  r0.xyzw = frac(r0.xyzw);
  r0.xyzw = cmp(r0.xyzw >= float4(0.300000012, 0.300000012, 0.300000012, 0.300000012));
  r0.xyzw = r0.xyzw ? float4(1, 1, 1, 1) : float4(0, 0, 0, 0);
  r0.xyzw = float4(2, 2, 2, 2) * r0.xyzw;
  r0.xyzw = float4(-1, -1, -1, -1) + r0.xyzw;
  r0.xyzw = float4(0.125, 0.125, 0.125, 0.125) * r0.xyzw;
  r0.xyzw = float4(0.5, 0.5, -0.5, -0.5) + r0.xyzw;
  r8.xyzw = float4(1, 1, 1, 1) / g_psScene.m_shadowMapResolutions.xxxx;
  r0.xyzw = r8.xyzw * r0.xyzw;
  r9.yzw = r9.yzw;
  r8.xy = r9.yz + r0.xy;
  r8.xy = r8.xy;
  r8.z = r9.w;
  r10.xyz = r8.xyz / float3(1, 1, 1);
  const BendShadow contact_shadow = ReadBendShadow(v0.xy, 0u, g_DepthTexture);
  const bool map_debug = CUSTOM_MGSV_ENHANCED_SHADOWS && CUSTOM_SHADOW_MAP_DEBUG_VIEW >= 0.5
                         && uint(CUSTOM_SHADOW_DEBUG_LIGHT) == 0u;
  const bool shadow_required = contact_shadow.visibility > 0.0 || contact_shadow.diagnostic || map_debug;
  PcssResult filtered_shadow = (PcssResult)0;
  [branch]
  if (CUSTOM_MGSV_ENHANCED_SHADOWS && shadow_required) {
    filtered_shadow = FilterSunShadow(g_ShadowTexture, g_samplerComparisonLess_Linear_Clmap_s, g_samplerPoint_Clamp_s,
                                      shadow_projected, shadow_projected_dx, shadow_projected_dy, r9.yz,
                                      ReadPcssProjection(g_psScene.m_shadowProjection, g_psScene.m_shadowProjection2, true),
                                      g_psScene.m_shadowProjection2, PcssNoise(v0.xy));
  }
  // r0.x is occlusion, as the native comparisons return it. Skip the shadow map
  // when the contact shadow already hides the light. The native math below is unchanged.
  [branch]
  if (!shadow_required) {
    r0.x = 1.0;
  }
  else if (filtered_shadow.filtered) {
    r0.x = 1.0 - filtered_shadow.visibility;
  }
  else {
    r2.w = g_ShadowTexture.SampleCmp(g_samplerComparisonLess_Linear_Clmap_s, r10.xy, r10.z).x;
    r2.w = 0 + r2.w;
    r10.xy = r9.yz + r0.zy;
    r10.xy = r10.xy;
    r10.z = r8.z;
    r10.xyz = r10.xyz / float3(1, 1, 1);
    r0.y = g_ShadowTexture.SampleCmp(g_samplerComparisonLess_Linear_Clmap_s, r10.xy, r10.z).x;
    r0.y = r2.w + r0.y;
    r10.xy = r9.yz + r0.xw;
    r10.xy = r10.xy;
    r10.z = r8.z;
    r10.xyz = r10.xyz / float3(1, 1, 1);
    r0.x = g_ShadowTexture.SampleCmp(g_samplerComparisonLess_Linear_Clmap_s, r10.xy, r10.z).x;
    r0.x = r0.y + r0.x;
    r8.xy = r9.yz + r0.zw;
    r8.xy = r8.xy;
    r0.yzw = r8.xyz / float3(1, 1, 1);
    r0.y = g_ShadowTexture.SampleCmp(g_samplerComparisonLess_Linear_Clmap_s, r0.yz, r0.w).x;
    r0.x = r0.x + r0.y;
    r0.x = 0.25 * r0.x;
  }
  filtered_shadow.visibility = 1.0 - r0.x;
  r0.x = 1 * r0.x;
  r0.x = -r0.x;
  r0.x = 1 + r0.x;
  r0.x = r0.x * r0.x;
  r0.x = r0.x;
  r0.x = r0.x;
  r0.x = r0.x;
  r0.x = r0.x;
  r8.xy = float2(-0, -0);
  r8.z = -g_psLight.m_lightParams[8].x;
  r0.yzw = r8.xyz + r5.xyz;
  r0.y = dot(r0.yzw, r0.yzw);
  r0.y = sqrt(r0.y);
  r0.z = -g_psLight.m_lightParams[8].y;
  r0.y = r0.y + r0.z;
  r0.y = max(0, r0.y);
  r0.y = g_psLight.m_lightParams[6].x * r0.y;
  r0.y = max(0, r0.y);
  r0.y = min(1, r0.y);
  r0.z = cmp(r0.w >= 0);
  r0.z = r0.z ? 1 : 0;
  r0.y = r0.y * r0.z;
  r0.y = r0.y * r0.y;
  r8.x = dot(r4.xyzw, g_psScene.m_view._m00_m10_m20_m30);
  r8.y = dot(r4.xyzw, g_psScene.m_view._m02_m12_m22_m32);
  r0.zw = g_psLight.m_lightParams[3].zw * r8.xy;
  r0.zw = float2(0.5, 0.5) + r0.zw;
  r0.z = g_WorldShadowMask.Sample(g_samplerLinear_Wrap_s, r0.zw).x;
  // The darker of the map's and the contact shadow (screen_space_shadows.hlsli).
  // Past the cascades the contact shadow darkens the world shadow mask instead.
  r0.x = min(r0.x, contact_shadow.visibility);
  r0.z *= contact_shadow.visibility;
  r0.w = -r0.x;
  r0.z = r0.z + r0.w;
  r0.y = r0.y * r0.z;
  r0.x = r0.x + r0.y;
  r0.y = g_psLight.m_lightParams[6].w;
  r0.y = -r0.y;
  r0.x = r0.x + r0.y;
  r0.x = max(0, r0.x);
  r0.x = min(1, r0.x);
  r4.x = dot(g_psObject.m_localParam[0].xyzw, r5.xyzw);
  r4.y = dot(g_psObject.m_localParam[1].xyzw, r5.xyzw);
  r0.y = g_psObject.m_localParam[3].w;
  r0.z = g_psObject.m_localParam[3].z;
  r0.w = g_CloudTexture.Sample(g_samplerLinear_Wrap_s, r4.xy).x;
  r0.z = -0 + r0.z;
  r0.w = -0 + r0.w;
  r0.z = 1 / r0.z;
  r0.z = r0.w * r0.z;
  r0.z = max(0, r0.z);
  r0.z = min(1, r0.z);
  r0.w = -2 * r0.z;
  r0.w = 3 + r0.w;
  r0.z = r0.z * r0.z;
  r0.z = r0.w * r0.z;
  r0.y = r0.z * r0.y;
  r0.y = max(0, r0.y);
  r0.y = min(1, r0.y);
  r0.x = r0.x * r0.y;
  // The clouds' shadow (atmosphere/clouds/cloud_shadow.hlsli).
  r0.x *= CloudShadow(cloud_shadow_map, g_samplerLinear_Wrap_s, r5.xyz, g_psScene.m_view, g_psLight.m_lightParams[0].xyz);
  r0.x = r0.x;
  r0.x = r0.x;
  r0.x = r0.x;
  // The game's floors keep part of the sun's specular light, and of the sky's
  // reflection, in shadow. Enhanced shadows drop them: a caster blocks the
  // sun's highlight as it blocks its diffuse light, and the sun's shadow says
  // nothing about the sky.
  r0.y = CUSTOM_MGSV_ENHANCED_SHADOWS ? 0.0 : g_psLight.m_lightParams[7].x;
  r0.y = max(r0.y, r0.x);
  r0.y = r0.y;
  r2.xyz = r2.xyz;
  r6.xyz = r6.xyz;
  r7.xyzw = r7.xyzw;
  r1.xzw = r1.xzw;
  r3.x = r3.x;
  r3.z = r3.z;
  r1.y = r1.y;
  r3.w = r3.w;
  r2.xyz = r2.xyz;
  r6.xyz = r6.xyz;
  r7.xyzw = r7.xyzw;
  r1.xzw = r1.xzw;
  r3.x = r3.x;
  r3.z = r3.z;
  r1.y = r1.y;
  r3.w = r3.w;
  r6.xyz = r6.xyz;
  r1.xzw = r1.xzw;
  r2.xyz = r2.xyz;
  r4.xyz = r6.xyz;
  r0.z = dot(r4.xyz, r2.xyz);
  r5.xyz = -r1.xzw;
  r0.w = dot(r5.xyz, r2.xyz);
  r0.w = r0.w + r0.w;
  r0.w = -r0.w;
  r8.xyz = r2.xyz * r0.www;
  r8.xyz = r8.xyz + r5.xyz;
  r8.xyz = -r8.xyz;
  r9.xyz = -r4.xyz;
  r9.xyz = r9.xyz + r8.xyz;
  r0.w = dot(r9.xyz, r9.xyz);
  r0.w = sqrt(r0.w);
  r0.w = r7.w / r0.w;
  r0.w = max(0, r0.w);
  r9.xyz = min(float3(1, 1, 1), r0.www);
  r10.xyz = -r6.xyz;
  r8.xyz = r10.xyz + r8.xyz;
  r8.xyz = r9.xyz * r8.xyz;
  r6.xyz = r8.xyz + r6.xyz;
  r0.w = dot(r6.xyz, r6.xyz);
  r0.w = rsqrt(r0.w);
  r6.xyz = r6.xyz * r0.www;
  r5.xyz = r6.xyz + r5.xyz;
  r0.w = dot(r5.xyz, r5.xyz);
  r0.w = rsqrt(r0.w);
  r5.xyz = r5.xyz * r0.www;
  r0.w = dot(r5.xyz, r2.xyz);
  r0.w = max(0, r0.w);
  r0.w = min(1, r0.w);
  r4.x = dot(r5.xyz, r4.xyz);
  r3.z = r3.z;
  r3.y = 0.25;
  r5.xyzw = g_MaterialTexture.Sample(g_samplerPoint_Clamp_s, r3.zy).xyzw;
  r3.y = 0.75;
  r6.xz = g_MaterialTexture.Sample(g_samplerPoint_Clamp_s, r3.zy).xw;
  r6.xz = r6.xz;
  r5.xyz = r5.xyz;
  r5.w = r5.w;
  r2.w = r6.x;
  r6.z = r6.z;
  r4.x = r4.x;
  r4.y = r2.w;
  r3.y = g_lut1.Sample(g_samplerLinear_Clamp_s, r4.xy).x;
  r3.y = r3.y;
  r3.y = r3.y;
  r3.z = r0.z * r0.z;
  r3.z = -r3.z;
  r3.z = 1 + r3.z;
  r3.z = r3.z * r3.w;
  r3.z = r3.z + r0.z;
  r3.w = r5.w * r3.w;
  r3.z = max(r3.z, r3.w);
  r3.z = max(0, r3.z);
  r3.z = min(1, r3.z);
  r4.xyz = r5.xyz * r3.xxx;
  r0.w = r0.w;
  r1.y = r1.y;
  r6.z = r6.z;
  r0.w = max(0, r0.w);
  r6.x = min(1, r0.w);
  r6.y = r1.y;
  r6.z = r6.z;
  r6.xyz = r6.xyz * r6.xyz;
  r6.xyz = float3(0.984375, 0.9375, 0.9375) * r6.xyz;
  r6.xyz = float3(0.0078125, 0.03125, 0.03125) + r6.xyz;
  r6.xy = g_lut2.Sample(g_samplerLinear_Clamp_s, r6.xyz).xy;
  r6.xy = r6.xy;
  r6.xy = r6.xy * r6.xy;
  r0.w = r6.x / r6.y;
  r0.w = r3.y * r0.w;
  r0.z = r0.z;
  r0.z = 4 * r0.z;
  r0.z = max(0, r0.z);
  r0.z = min(1, r0.z);
  r0.z = r0.w * r0.z;
  r4.xyz = r4.xyz * r7.xyz;
  r4.xyz = r4.xyz * r0.zzz;
  r0.z = 1 * r3.z;
  r0.z = 1 * r0.z;
  r3.yzw = r0.zzz * r7.xyz;
  r4.xyz = r4.xyz;
  r3.yzw = r3.yzw;
  r0.z = dot(r1.xzw, r2.xyz);
  r0.z = r0.z + r0.z;
  r0.z = -r0.z;
  r6.xyz = r2.xyz * r0.zzz;
  r6.xyz = r6.xyz + r1.xzw;
  r1.xzw = -r1.xzw;
  r0.z = dot(r1.xzw, r2.xyz);
  r0.z = max(0, r0.z);
  r2.x = min(1, r0.z);
  r2.y = max(g_psLight.m_lightParams[2].z, r2.w);
  r0.z = g_lut1.Sample(g_samplerLinear_Clamp_s, r2.xy).x;
  r0.z = r0.z;
  r0.z = r0.z;
  r1.xz = -r6.xy;
  r1.xz = r1.xz;
  r1.xz = float2(0.96875, 0.96875) * r1.xz;
  r1.xz = float2(0.5, 0.5) * r1.xz;
  r1.xz = float2(0.5, 0.5) + r1.xz;
  r1.xz = float2(0.25, 0.125) * r1.xz;
  r1.xz = r1.xz;
  r0.w = cmp(0 < r6.z);
  r2.xy = r0.ww ? float2(0.25, 0) : float2(0, 0);
  r1.xz = r2.xy + r1.xz;
  r1.xz = g_SkyReflectTexture.Sample(g_samplerLinear_Clamp_s, r1.xz).xy;
  r1.xz = float2(4, 4) * r1.xz;
  r0.w = 1.42799997 * r1.y;
  r0.w = -0.300000012 + r0.w;
  r0.w = max(0, r0.w);
  r0.w = min(1, r0.w);
  r1.w = -r1.x;
  r1.z = r1.z + r1.w;
  r0.w = r1.z * r0.w;
  r1.xzw = r1.xxx + r0.www;
  r2.xyz = g_psLight.m_lightParams[3].xyz;
  r1.xzw = r2.xyz * r1.xzw;
  r0.w = -r1.y;
  r0.w = 1 + r0.w;
  r0.w = 0.5 * r0.w;
  r0.z = r0.w * r0.z;
  r0.z = r0.z * r3.x;
  r1.xyz = r1.xzw * r0.zzz;
  r1.xyz = r1.xyz * r5.xyz;
  r3.yzw = r3.yzw;
  r4.xyz = r4.xyz;
  r1.xyz = r1.xyz;
  r3.yzw = r3.yzw;
  r4.xyz = r4.xyz;
  r0.y = r0.y;
  r3.yzw = r3.yzw;
  r4.xyz = r4.xyz;
  r0.y = r0.y;
  r2.xyz = r3.yzw * r0.xxx;
  r2.xyz = float3(1, 1, 1) * r2.xyz;
  r0.yzw = r4.xyz * r0.yyy;
  r0.yzw = float3(1, 1, 1) * r0.yzw;
  r2.xyz = r2.xyz;
  r0.yzw = r0.yzw;
  r2.xyz = r2.xyz;
  r0.yzw = r0.yzw;
  r1.xyz = r1.xyz;
  r2.xyz = r2.xyz;
  r0.yzw = r0.yzw;
  r1.xyz = r1.xyz;
  r0.x = CUSTOM_MGSV_ENHANCED_SHADOWS ? 1.0 : max(g_psLight.m_lightParams[2].x, r0.x);
  r0.x = g_psLight.m_lightParams[2].y * r0.x;
  r2.xyz = float3(-0, -0, -0) + r2.xyz;
  r1.xyz = r1.xyz * r0.xxx;
  const float3 environment_specular = r1.xyz;
  ApplyBendDebug(contact_shadow, r2.xyz, r0.yzw);
  r0.xyz = r1.xyz + r0.yzw;
  r2.xyz = r2.xyz;
  r0.xyz = r0.xyz;
  r0.xyz = r0.xyz;
  r0.xyz = r0.xyz;
  r0.xyz = r0.xyz;
  r0.w = 1;
  r0.xyz = r0.xyz;
  r0.xyzw = r0.xyzw;
  r0.xyzw = r0.xyzw;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r2.w = 1;
  r2.xyz = r2.xyz;
  r2.xyzw = r2.xyzw;
  r2.xyzw = r2.xyzw;
  o0.xyzw = r2.xyzw;
  o1.xyzw = r0.xyzw;
  o2 = float4(environment_specular, 1.0);
  if (map_debug) {
    o0.rgb = PcssDebug(filtered_shadow, uint(CUSTOM_SHADOW_MAP_DEBUG_VIEW), PCSS_MAX_RADIUS);
    o1.rgb = environment_specular;
  }
  specular_reset = 0.0;
  return;
}
