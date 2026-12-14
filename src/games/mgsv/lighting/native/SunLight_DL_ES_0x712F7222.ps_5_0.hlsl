#include "../shadows/screen_space_shadows.hlsli"
#include "../../atmosphere/clouds/cloud_shadow.hlsli"
#include "../shadows/terrain_shadows.hlsli"

// Port of a native sun light without a shadow map. The mod adds Bend Studio's
// contact shadows and the terrain's shadow, writes the environment specular
// term to an extra output before it is added, and clears reflection readiness.
// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:27 2026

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
Texture2D<float4> g_NormalTexture : register(t0);
Texture2D<float4> g_SpecularTexture : register(t1);
Texture2D<float4> g_DepthTexture : register(t2);
Texture3D<float4> g_lut2 : register(t8);
Texture2D<float4> g_lut1 : register(t9);
Texture2D<float4> g_MaterialTexture : register(t10);
Texture2D<float> cloud_shadow_map : register(t24);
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
  float4 r0, r1, r2, r3, r4, r5, r6, r7, r8, r9;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xyz = v2.xyw;
  r0.xyz = r0.xyz;
  r0.xy = r0.xy / r0.zz;
  r0.xy = r0.xy;
  r0.xy = r0.xy;
  r0.xy = r0.xy;
  r1.xyz = g_NormalTexture.Sample(g_samplerPoint_Wrap_s, r0.xy).xyz;
  r1.xyz = r1.xyz;
  r2.xyzw = g_SpecularTexture.Sample(g_samplerPoint_Wrap_s, r0.xy).yxzw;
  r0.x = g_DepthTexture.Sample(g_samplerPoint_Wrap_s, r0.xy).x;
  r0.x = r0.x;
  r1.xyz = r1.xyz;
  r0.yz = float2(2, 2) * r1.xy;
  r0.yz = float2(-1, -1) + r0.yz;
  r0.w = r1.z * r1.z;
  r0.w = 2 * r0.w;
  r1.z = -1 + r0.w;
  r0.w = r1.z * r1.z;
  r0.w = -r0.w;
  r0.w = 1 + r0.w;
  r3.xy = r0.yz * r0.ww;
  r0.y = dot(r0.yz, r0.yz);
  r0.y = r0.w * r0.y;
  r0.y = 1.00000001e-07 + r0.y;
  r0.y = rsqrt(r0.y);
  r1.xy = r3.xy * r0.yy;
  r1.xy = r1.xy;
  r1.z = r1.z;
  r1.xyz = r1.xyz;
  r0.y = r2.y;
  r2.x = r2.x;
  r2.z = r2.z;
  r2.w = r2.w;
  r1.xyz = r1.xyz;
  r2.z = r2.z;
  r2.x = r2.x;
  r0.y = r0.y;
  r2.w = r2.w;
  r0.x = r0.x;
  r0.x = r0.x;
  r3.xyz = v1.xyw;
  r0.x = r0.x;
  r3.xyz = r3.xyz;
  r0.zw = r3.xy / r3.zz;
  r3.xy = -g_psScene.m_cameraCenterOffset.xy;
  r0.zw = r3.xy + r0.zw;
  r0.x = r0.x;
  r3.xyzw = g_psScene.m_projectionParam.xyzw;
  r0.zw = r3.xy * r0.zw;
  r1.w = -r3.w;
  r0.x = r1.w + r0.x;
  r3.z = r3.z / r0.x;
  r3.xy = r3.zz * r0.zw;
  r3.xy = r3.xy;
  r3.z = r3.z;
  r3.xyz = r3.xyz;
  const float3 view_position = r3.xyz;
  r0.x = dot(r3.xyz, r3.xyz);
  r0.x = rsqrt(r0.x);
  r0.xzw = r3.xyz * r0.xxx;
  r0.xzw = r0.xzw;
  r3.xyz = g_psLight.m_lightParams[0].xyz;
  r4.xyz = g_psLight.m_lightParams[1].xyz * g_psScene.m_exposure.zzz;
  r4.w = g_psLight.m_lightParams[1].w;
  r3.xyz = r3.xyz;
  r4.xyzw = r4.xyzw;
  r1.xyz = r1.xyz;
  r3.xyz = r3.xyz;
  r4.xyzw = r4.xyzw;
  r0.xzw = r0.xzw;
  r2.x = r2.x;
  r2.z = r2.z;
  r0.y = r0.y;
  r2.w = r2.w;
  r1.xyz = r1.xyz;
  r3.xyz = r3.xyz;
  r4.xyzw = r4.xyzw;
  r0.xzw = r0.xzw;
  r2.x = r2.x;
  r2.z = r2.z;
  r0.y = r0.y;
  r2.w = r2.w;
  r3.xyz = r3.xyz;
  r0.xzw = r0.xzw;
  r1.xyz = r1.xyz;
  r5.xyz = r3.xyz;
  r1.w = dot(r5.xyz, r1.xyz);
  r6.xyz = -r0.xzw;
  r3.w = dot(r6.xyz, r1.xyz);
  r3.w = r3.w + r3.w;
  r3.w = -r3.w;
  r7.xyz = r3.www * r1.xyz;
  r7.xyz = r7.xyz + r6.xyz;
  r7.xyz = -r7.xyz;
  r8.xyz = -r5.xyz;
  r8.xyz = r8.xyz + r7.xyz;
  r3.w = dot(r8.xyz, r8.xyz);
  r3.w = sqrt(r3.w);
  r3.w = r4.w / r3.w;
  r3.w = max(0, r3.w);
  r8.xyz = min(float3(1, 1, 1), r3.www);
  r9.xyz = -r3.xyz;
  r7.xyz = r9.xyz + r7.xyz;
  r7.xyz = r8.xyz * r7.xyz;
  r3.xyz = r7.xyz + r3.xyz;
  r3.w = dot(r3.xyz, r3.xyz);
  r3.w = rsqrt(r3.w);
  r3.xyz = r3.xyz * r3.www;
  r3.xyz = r3.xyz + r6.xyz;
  r3.w = dot(r3.xyz, r3.xyz);
  r3.w = rsqrt(r3.w);
  r3.xyz = r3.xyz * r3.www;
  r3.w = dot(r3.xyz, r1.xyz);
  r3.w = max(0, r3.w);
  r3.w = min(1, r3.w);
  r3.x = dot(r3.xyz, r5.xyz);
  r2.z = r2.z;
  r2.y = 0.25;
  r5.xyzw = g_MaterialTexture.Sample(g_samplerPoint_Clamp_s, r2.zy).xyzw;
  r2.y = 0.75;
  r6.xz = g_MaterialTexture.Sample(g_samplerPoint_Clamp_s, r2.zy).xw;
  r6.xz = r6.xz;
  r5.xyz = r5.xyz;
  r5.w = r5.w;
  r2.y = r6.x;
  r6.z = r6.z;
  r3.x = r3.x;
  r3.y = r2.y;
  r2.z = g_lut1.Sample(g_samplerLinear_Clamp_s, r3.xy).x;
  r2.z = r2.z;
  r2.z = r2.z;
  r3.x = r1.w * r1.w;
  r3.x = -r3.x;
  r3.x = 1 + r3.x;
  r3.x = r3.x * r2.w;
  r3.x = r3.x + r1.w;
  r2.w = r5.w * r2.w;
  r2.w = max(r3.x, r2.w);
  r2.w = max(0, r2.w);
  r2.w = min(1, r2.w);
  r3.xyz = r5.xyz * r2.xxx;
  r3.w = r3.w;
  r0.y = r0.y;
  r6.z = r6.z;
  r3.w = max(0, r3.w);
  r6.x = min(1, r3.w);
  r6.y = r0.y;
  r6.z = r6.z;
  r6.xyz = r6.xyz * r6.xyz;
  r6.xyz = float3(0.984375, 0.9375, 0.9375) * r6.xyz;
  r6.xyz = float3(0.0078125, 0.03125, 0.03125) + r6.xyz;
  r6.xy = g_lut2.Sample(g_samplerLinear_Clamp_s, r6.xyz).xy;
  r6.xy = r6.xy;
  r6.xy = r6.xy * r6.xy;
  r3.w = r6.x / r6.y;
  r2.z = r3.w * r2.z;
  r1.w = r1.w;
  r1.w = 4 * r1.w;
  r1.w = max(0, r1.w);
  r1.w = min(1, r1.w);
  r1.w = r2.z * r1.w;
  r3.xyz = r3.xyz * r4.xyz;
  r3.xyz = r3.xyz * r1.www;
  r1.w = 1 * r2.w;
  r1.w = 1 * r1.w;
  r4.xyz = r1.www * r4.xyz;
  r3.xyz = r3.xyz;
  r4.xyz = r4.xyz;
  r1.w = dot(r0.xzw, r1.xyz);
  r1.w = r1.w + r1.w;
  r1.w = -r1.w;
  r6.xyz = r1.xyz * r1.www;
  r6.xyz = r6.xyz + r0.xzw;
  r0.xzw = -r0.xzw;
  r0.x = dot(r0.xzw, r1.xyz);
  r0.x = max(0, r0.x);
  r1.x = min(1, r0.x);
  r1.y = max(g_psLight.m_lightParams[2].z, r2.y);
  r0.x = g_lut1.Sample(g_samplerLinear_Clamp_s, r1.xy).x;
  r0.x = r0.x;
  r0.x = r0.x;
  r0.zw = -r6.xy;
  r0.zw = r0.zw;
  r0.zw = float2(0.96875, 0.96875) * r0.zw;
  r0.zw = float2(0.5, 0.5) * r0.zw;
  r0.zw = float2(0.5, 0.5) + r0.zw;
  r0.zw = float2(0.25, 0.125) * r0.zw;
  r0.zw = r0.zw;
  r1.x = cmp(0 < r6.z);
  r1.xy = r1.xx ? float2(0.25, 0) : float2(0, 0);
  r0.zw = r1.xy + r0.zw;
  r0.zw = g_SkyReflectTexture.Sample(g_samplerLinear_Clamp_s, r0.zw).xy;
  r0.zw = float2(4, 4) * r0.zw;
  r1.x = 1.42799997 * r0.y;
  r1.x = -0.300000012 + r1.x;
  r1.x = max(0, r1.x);
  r1.x = min(1, r1.x);
  r1.y = -r0.z;
  r0.w = r1.y + r0.w;
  r0.w = r1.x * r0.w;
  r1.xyz = r0.zzz + r0.www;
  r2.yzw = g_psLight.m_lightParams[3].xyz;
  r1.xyz = r2.yzw * r1.xyz;
  r0.y = -r0.y;
  r0.y = 1 + r0.y;
  r0.y = 0.5 * r0.y;
  r0.x = r0.y * r0.x;
  r0.x = r0.x * r2.x;
  r0.xyz = r1.xyz * r0.xxx;
  r0.xyz = r0.xyz * r5.xyz;
  r4.xyz = r4.xyz;
  r3.xyz = r3.xyz;
  r0.xyz = r0.xyz;
  r4.xyz = r4.xyz;
  r3.xyz = r3.xyz;
  r4.xyz = r4.xyz;
  r3.xyz = r3.xyz;
  r1.xyz = float3(1, 1, 1) * r4.xyz;
  r1.xyz = float3(1, 1, 1) * r1.xyz;
  r2.xyz = float3(1, 1, 1) * r3.xyz;
  r2.xyz = float3(1, 1, 1) * r2.xyz;
  r1.xyz = r1.xyz;
  r2.xyz = r2.xyz;
  r1.xyz = r1.xyz;
  r2.xyz = r2.xyz;
  r0.xyz = r0.xyz;
  r1.xyz = r1.xyz;
  r2.xyz = r2.xyz;
  r0.xyz = r0.xyz;
  // The terrain shades this light as the shadowed sun's port shades its
  // light past the cascades: diffuse in full, direct specular and the
  // environment term down to the light's floors. The contact shadow shades
  // it with the terrain's.
  const BendShadow contact_shadow = ReadBendShadow(v0.xy, 0u, g_DepthTexture);
  const float terrain_visibility = TerrainSunVisibility(mul(float4(view_position, 1.0), g_psScene.m_view).xyz, g_samplerLinear_Clamp_s);
  // The clouds shade it as a shadow does (atmosphere/clouds/cloud_shadow.hlsli).
  const float visibility = terrain_visibility * contact_shadow.visibility * CloudShadow(cloud_shadow_map, g_samplerLinear_Wrap_s, view_position, g_psScene.m_view, g_psLight.m_lightParams[0].xyz);
  // The game's floors keep part of the sun's specular light, and of the sky's
  // reflection, in shadow. Enhanced shadows drop them: a caster blocks the
  // sun's highlight as it blocks its diffuse light, and the sun's shadow says
  // nothing about the sky.
  r0.w = CUSTOM_MGSV_ENHANCED_SHADOWS ? 1.0 : max(g_psLight.m_lightParams[2].x, visibility);
  r0.w = g_psLight.m_lightParams[2].y * r0.w;
  r1.xyz = float3(-0, -0, -0) + r1.xyz;
  r0.xyz = r0.xyz * r0.www;
  const float3 environment_specular = r0.xyz;
  r1.xyz *= visibility;
  r2.xyz *= CUSTOM_MGSV_ENHANCED_SHADOWS ? visibility : max(g_psLight.m_lightParams[7].x, visibility);
  ApplyBendDebug(contact_shadow, r1.xyz, r2.xyz);
  r0.xyz = r2.xyz + r0.xyz;
  r1.xyz = r1.xyz;
  r0.xyz = r0.xyz;
  r0.xyz = r0.xyz;
  r0.xyz = r0.xyz;
  r0.xyz = r0.xyz;
  r0.w = 1;
  r0.xyz = r0.xyz;
  r0.xyzw = r0.xyzw;
  r0.xyzw = r0.xyzw;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r1.w = 1;
  r1.xyz = r1.xyz;
  r1.xyzw = r1.xyzw;
  r1.xyzw = r1.xyzw;
  o0.xyzw = r1.xyzw;
  o1.xyzw = r0.xyzw;
  if (CUSTOM_TERRAIN_SHADOW_DEBUG) {
    o0.rgb = TerrainShadowDebug(terrain_visibility);
  }
  o2 = float4(environment_specular, 1.0);
  specular_reset = 0.0;
  return;
}
