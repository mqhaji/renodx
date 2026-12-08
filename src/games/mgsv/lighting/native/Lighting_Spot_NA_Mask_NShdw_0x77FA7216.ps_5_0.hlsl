// Port of a native spot light without a shadow map. The mod adds Bend Studio's
// screen-space contact shadows.
#include "../shadows/screen_space_shadows.hlsli"

// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:28 2026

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

cbuffer cPSMaterial : register(b4) {
  struct
  {
    float4 m_materials[8];
  } g_psMaterial : packoffset(c0);
}

SamplerState g_samplerPoint_Wrap_s : register(s8);
SamplerState g_samplerPoint_Clamp_s : register(s9);
SamplerState g_samplerLinear_Wrap_s : register(s10);
SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> g_NormalTexture : register(t0);
Texture2D<float4> g_SpecularTexture : register(t1);
Texture2D<float4> g_DepthTexture : register(t2);
Texture2D<float4> g_MaskTexture : register(t4);
Texture3D<float4> g_lut2 : register(t8);
Texture2D<float4> g_lut1 : register(t9);
Texture2D<float4> g_MaterialTexture : register(t10);

// 3Dmigoto declarations
#define cmp -

void main(
    float4 v0 : SV_Position0,
    float4 v1 : TEXCOORD0,
    float4 v2 : TEXCOORD1,
    out float4 o0 : SV_Target0,
    out float4 o1 : SV_Target1) {
  float4 r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10;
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
  r3.y = r2.y;
  r2.x = r2.x;
  r2.z = r2.z;
  r2.w = r2.w;
  r1.xyz = r1.xyz;
  r2.z = r2.z;
  r2.x = r2.x;
  r3.y = r3.y;
  r2.w = r2.w;
  r0.x = r0.x;
  r0.x = r0.x;
  r0.yzw = v1.xyw;
  r0.x = r0.x;
  r0.yzw = r0.yzw;
  r0.yz = r0.yz / r0.ww;
  r4.xy = -g_psScene.m_cameraCenterOffset.xy;
  r0.yz = r4.xy + r0.yz;
  r0.x = r0.x;
  r4.xyzw = g_psScene.m_projectionParam.xyzw;
  r0.yz = r4.xy * r0.yz;
  r0.w = -r4.w;
  r0.x = r0.x + r0.w;
  r4.z = r4.z / r0.x;
  r5.z = r4.z;
  r4.xy = r5.zz * r0.yz;
  r5.xy = r4.xy;
  r4.w = 1;
  r5.xy = r5.xy;
  r5.z = r5.z;
  r5.xyz = r5.xyz;
  r0.x = dot(r5.xyz, r5.xyz);
  r0.x = rsqrt(r0.x);
  r0.xyz = r5.xyz * r0.xxx;
  r5.xyz = r5.xyz;
  r0.xyz = r0.xyz;
  r5.xyz = r5.xyz;
  r5.xyz = r5.xyz;
  r5.xyz = -r5.xyz;
  r5.xyz = g_psLight.m_lightParams[3].xyz + r5.xyz;
  r0.w = g_psMaterial.m_materials[7].x;
  r1.w = dot(r5.xyz, r5.xyz);
  r3.w = rsqrt(r1.w);
  r5.w = r3.w * r1.w;
  r0.w = max(r5.w, r0.w);
  r5.xyz = r5.xyz * r3.www;
  r5.w = g_psMaterial.m_materials[7].w;
  r1.w = r1.w * r1.w;
  r1.w = r1.w * r1.w;
  r1.w = r1.w * r1.w;
  r1.w = min(3.40282347e+38, r1.w);
  r3.w = r3.w * r3.w;
  r1.w = g_psLight.m_lightParams[6].z * r1.w;
  r1.w = -r1.w;
  r1.w = 1 + r1.w;
  r1.w = r3.w * r1.w;
  r1.w = min(r5.w, r1.w);
  r1.w = max(0, r1.w);
  r6.xyz = g_psLight.m_lightParams[7].xyz;
  r7.xyz = g_psLight.m_lightParams[5].xyz;
  r5.xyz = r5.xyz;
  r6.x = r6.x;
  r6.y = r6.y;
  r8.xyz = -r5.xyz;
  r3.w = dot(r7.xyz, r8.xyz);
  r6.z = r6.z;
  r5.w = -r6.x;
  r3.w = r5.w + r3.w;
  r3.w = r3.w * r6.y;
  r3.w = max(0, r3.w);
  r3.w = min(1, r3.w);
  r3.w = log2(r3.w);
  r3.w = r6.z * r3.w;
  r6.xyz = exp2(r3.www);
  r6.xyz = r6.xyz;
  r6.xyz = r6.xyz;
  r7.xyz = g_psLight.m_lightParams[4].xyz * r1.www;
  r6.xyz = r7.xyz * r6.xyz;
  r6.xyz = g_psScene.m_exposure.zzz * r6.xyz;
  r1.w = g_psLight.m_lightParams[4].w;
  r0.w = r0.w;
  r1.w = 1 * r1.w;
  r0.w = r1.w / r0.w;
  r0.w = 0.899999976 * r0.w;
  r0.w = max(0, r0.w);
  r6.w = min(1, r0.w);
  r6.w = r6.w;
  r5.xyz = r5.xyz;
  r6.xyz = r6.xyz;
  r6.w = r6.w;
  r1.xyz = r1.xyz;
  r5.xyz = r5.xyz;
  r6.xyzw = r6.xyzw;
  r0.xyz = r0.xyz;
  r2.x = r2.x;
  r2.z = r2.z;
  r3.y = r3.y;
  r2.w = r2.w;
  r1.xyz = r1.xyz;
  r5.xyz = r5.xyz;
  r6.xyzw = r6.xyzw;
  r0.xyz = r0.xyz;
  r2.x = r2.x;
  r2.z = r2.z;
  r3.y = r3.y;
  r2.w = r2.w;
  r5.xyz = r5.xyz;
  r1.xyz = r1.xyz;
  r7.xyz = r5.xyz;
  r0.w = dot(r7.xyz, r1.xyz);
  // Skip quads this light adds nothing to.
  [branch]
  if (LocalLightSkipsQuad(r0.w, r2.w, 1u)) {
    o0 = float4(0.0, 0.0, 0.0, 1.0);
    o1 = float4(0.0, 0.0, 0.0, 1.0);
    return;
  }
  r0.xyz = -r0.xyz;
  r1.w = dot(r0.xyz, r1.xyz);
  r1.w = r1.w + r1.w;
  r1.w = -r1.w;
  r8.xyz = r1.xyz * r1.www;
  r8.xyz = r8.xyz + r0.xyz;
  r8.xyz = -r8.xyz;
  r9.xyz = -r7.xyz;
  r9.xyz = r9.xyz + r8.xyz;
  r1.w = dot(r9.xyz, r9.xyz);
  r1.w = sqrt(r1.w);
  r1.w = r6.w / r1.w;
  r1.w = max(0, r1.w);
  r9.xyz = min(float3(1, 1, 1), r1.www);
  r10.xyz = -r5.xyz;
  r8.xyz = r10.xyz + r8.xyz;
  r8.xyz = r9.xyz * r8.xyz;
  r5.xyz = r8.xyz + r5.xyz;
  r1.w = dot(r5.xyz, r5.xyz);
  r1.w = rsqrt(r1.w);
  r5.xyz = r5.xyz * r1.www;
  r0.xyz = r5.xyz + r0.xyz;
  r1.w = dot(r0.xyz, r0.xyz);
  r1.w = rsqrt(r1.w);
  r0.xyz = r1.www * r0.xyz;
  r1.x = dot(r0.xyz, r1.xyz);
  r1.x = max(0, r1.x);
  r1.x = min(1, r1.x);
  r0.x = dot(r0.xyz, r7.xyz);
  r2.z = r2.z;
  r2.y = 0.25;
  r5.xyzw = g_MaterialTexture.Sample(g_samplerPoint_Clamp_s, r2.zy).xyzw;
  r2.y = 0.75;
  r3.xz = g_MaterialTexture.Sample(g_samplerPoint_Clamp_s, r2.zy).xw;
  r3.xz = r3.xz;
  r5.xyz = r5.xyz;
  r5.w = r5.w;
  r0.y = r3.x;
  r3.z = r3.z;
  r0.x = r0.x;
  r0.y = r0.y;
  r0.x = g_lut1.Sample(g_samplerLinear_Clamp_s, r0.xy).x;
  r0.x = r0.x;
  r0.x = r0.x;
  r0.y = r0.w * r0.w;
  r0.y = -r0.y;
  r0.y = 1 + r0.y;
  r0.y = r0.y * r2.w;
  r0.y = r0.w + r0.y;
  r0.z = r5.w * r2.w;
  r0.y = max(r0.y, r0.z);
  r0.y = max(0, r0.y);
  r0.y = min(1, r0.y);
  r1.yzw = r5.xyz * r2.xxx;
  r1.x = r1.x;
  r3.y = r3.y;
  r3.z = r3.z;
  r0.z = max(0, r1.x);
  r3.x = min(1, r0.z);
  r3.y = r3.y;
  r3.z = r3.z;
  r2.xyz = r3.xyz * r3.xyz;
  r2.xyz = float3(0.984375, 0.9375, 0.9375) * r2.xyz;
  r2.xyz = float3(0.0078125, 0.03125, 0.03125) + r2.xyz;
  r2.xy = g_lut2.Sample(g_samplerLinear_Clamp_s, r2.xyz).xy;
  r2.xy = r2.xy;
  r2.xy = r2.xy * r2.xy;
  r0.z = r2.x / r2.y;
  r0.x = r0.x * r0.z;
  r0.w = r0.w;
  r0.z = 4 * r0.w;
  r0.z = max(0, r0.z);
  r0.z = min(1, r0.z);
  r0.x = r0.x * r0.z;
  r1.xyz = r1.yzw * r6.xyz;
  r0.xzw = r1.xyz * r0.xxx;
  r0.y = 1 * r0.y;
  r0.y = 1 * r0.y;
  r1.xyz = r0.yyy * r6.xyz;
  r0.xzw = r0.xzw;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r0.xzw = r0.xzw;
  r2.x = dot(r4.xyzw, g_psScene.m_shadowProjection2._m00_m10_m20_m30);
  r2.y = dot(r4.xyzw, g_psScene.m_shadowProjection2._m01_m11_m21_m31);
  r2.z = dot(r4.xyzw, g_psScene.m_shadowProjection2._m03_m13_m23_m33);
  r2.xyz = r2.xyz;
  r2.xy = r2.xy / r2.zz;
  r2.xy = float2(0.5, 0.5) * r2.xy;
  r2.xy = float2(0.5, 0.5) + r2.xy;
  r0.y = -r2.y;
  r2.z = 1 + r0.y;
  r2.xyz = g_MaskTexture.SampleLevel(g_samplerLinear_Wrap_s, r2.xz, 0).xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r1.xyz = r1.xyz;
  r0.xzw = r0.xzw;
  r2.xyz = r2.xyz;
  r1.xyz = r1.xyz;
  r0.xzw = r0.xzw;
  r2.xyz = r2.xyz;
  r1.xyz = float3(1, 1, 1) * r1.xyz;
  r0.y = g_psLight.m_lightParams[8].y;
  r1.xyz = r1.xyz * r0.yyy;
  r1.xyz = r1.xyz * r2.xyz;
  r0.xyz = float3(1, 1, 1) * r0.xzw;
  r0.w = g_psLight.m_lightParams[8].x;
  r0.xyz = r0.xyz * r0.www;
  r0.xyz = r0.xyz * r2.xyz;
  r1.xyz = r1.xyz;
  r0.xyz = r0.xyz;
  r1.xyz = r1.xyz;
  r0.xyz = r0.xyz;
  r1.xyz = r1.xyz;
  r0.xyz = r0.xyz;
  r1.xyz = r1.xyz;
  r0.xyz = r0.xyz;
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
  // Contact shadows darken RGB only; native output alpha stays as written.
  ApplyBendShadow(v0.xy, 1u, g_DepthTexture, o0.rgb, o1.rgb);
  return;
}