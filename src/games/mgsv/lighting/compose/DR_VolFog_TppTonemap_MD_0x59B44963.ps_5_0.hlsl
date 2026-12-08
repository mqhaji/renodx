#include "specular_composition.hlsli"
#include "../../tonemap/tonemap.hlsli"
#include "../../atmosphere/fog/fog_read.hlsli"

// Port of the game's DR_VolFog_TppTonemap_MD deferred composition: albedo *
// diffuse plus specular, times AO, then volumetric fog and the game's TPP tone
// curve (ApplyTppTonemap).
// Mod edits are marked below. With enhanced indirect lighting, AO applies
// only to environment specular, and SV_Target1 exports the environment light
// that enhanced reflections replace (specular_composition.hlsli).
// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:26 2026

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

SamplerState g_samplerPoint_Wrap_s : register(s8);
SamplerState g_samplerPoint_Clamp_s : register(s9);
SamplerState g_samplerLinear_Wrap_s : register(s10);
SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inAlbedo : register(t8);
Texture2D<float4> inLightDiffuse : register(t9);
Texture2D<float4> inLightSpecular : register(t10);
Texture2D<float4> inDepth : register(t11);
Texture2D<float4> g_tex_fog : register(t12);
Texture2D<float4> inOcclusion : register(t13);
Texture2D<float4> inMesh : register(t15);

// 3Dmigoto declarations
#define cmp -

void main(
    float4 v0 : SV_Position0,
    float2 v1 : TEXCOORD0,
    out float4 o0 : SV_Target0, out float4 reflection_environment : SV_Target1) {
  float4 r0, r1, r2, r3, r4, r5, r6;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xy = float2(-0.5, -0.5) + v0.xy;
  r0.xy = r0.xy;
  r0.xy = r0.xy;
  r0.zw = float2(0.49609375, 0.49609375) + r0.xy;
  r0.zw = g_psSystem.m_renderBuffer.zw * r0.zw;
  r0.zw = r0.zw;
  r0.zw = r0.zw;
  r0.zw = r0.zw;
  r0.zw = r0.zw;
  r1.xy = g_psScene.m_projectionParam.zw;
  r1.z = inDepth.Sample(g_samplerPoint_Clamp_s, r0.zw).x;
  r1.z = r1.z;
  r1.z = r1.z;
  r1.xy = r1.xy;
  r1.y = -r1.y;
  r1.y = r1.z + r1.y;
  r1.x = r1.x / r1.y;
  r1.x = r1.x;
  r1.x = r1.x;
  r1.x = r1.x;
  r1.x = r1.x;
  r1.yzw = inLightSpecular.Sample(g_samplerPoint_Wrap_s, r0.zw).xyz;
  r1.yzw = r1.yzw;
  r1.yzw = r1.yzw;
  r1.yzw = r1.yzw;
  r1.yzw = r1.yzw;
  r1.yzw = r1.yzw;
  r2.xyz = inLightDiffuse.Sample(g_samplerPoint_Wrap_s, r0.zw).xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r2.xyz = r2.xyz;
  r1.yzw = r1.yzw;
  r2.xyz = r2.xyz;
  r1.yzw = r1.yzw;
  r3.xyz = inAlbedo.Sample(g_samplerLinear_Wrap_s, r0.zw).xyz;
  r3.xyz = r3.xyz;
  const float2 specular_uv = r0.zw;
  r0.z = inOcclusion.Sample(g_samplerLinear_Wrap_s, r0.zw).x;
  const float3 specular_correction = GetEnvironmentSpecularCorrection(specular_uv, inDepth, r0.z, r1.yzw, r3.xyz, r2.xyz, reflection_environment);
  r4.xyz = r0.zzz;
  r2.xyz = r3.xyz * r2.xyz;
  // Mod edit: with enhanced indirect lighting, native AO darkens only the
  // environment part of specular; diffuse already has GT-VBGI's ambient AO.
  // See GetEnvironmentSpecularCorrection.
  if (UsesEnhancedIndirectLighting()) {
    r1.yzw = r2.xyz + r1.yzw * r4.xyz;
  } else {
    r1.yzw = r2.xyz + r1.yzw;
    r1.yzw = r1.yzw * r4.xyz;
  }
  if (UsesEnhancedIndirectLighting()) {
    r1.yzw += specular_correction;
  }
  r1.yzw = r1.yzw;
  r1.yzw = r1.yzw;
  r2.xyzw = v1.xyxy;
  r1.x = r1.x;
  r1.yzw = r1.yzw;
  r2.xyzw = r2.xyzw;
  r1.x = r1.x;
  r2.xyzw = r2.xyzw;
  r1.x = r1.x;
  r2.xyzw = r2.xyzw;
  r1.x = r1.x;
  r1.x = r1.x;
  r0.z = g_psScene.m_fogParam[1].x;
  r0.w = log2(r1.x);
  r0.z = r0.z * r0.w;
  r0.z = r0.z;
  r0.z = max(0, r0.z);
  r0.z = min(1, r0.z);
  r0.z = 127 * r0.z;
  r2.xyzw = float4(0.0146484375, 0.123046875, 0.0146484375, 0.123046875) * r2.xyzw;
  r2.xyzw = float4(0.015625, 0.125, 0.015625, 0.125) + r2.xyzw;
  r0.w = 1 + r0.z;
  r0.w = max(0, r0.w);
  r3.w = min(127, r0.w);
  r3.y = r0.z;
  r3.xy = floor(r3.yw);
  r3.xy = r3.xy / float2(32, 32);
  r3.zw = frac(r3.xy);
  r4.xz = float2(32, 32) * r3.zw;
  r4.yw = floor(r3.xy);
  r3.xyzw = float4(0.03125, 0.25, 0.03125, 0.25) * r4.xyzw;
  r2.xyzw = r3.xyzw + r2.xyzw;
  r3.xyzw = frac(r0.zzzz);
  r4.xyzw = FogVolumeSample(g_tex_fog, g_samplerLinear_Clamp_s, r2.xy).xyzw;
  r2.xyzw = FogVolumeSample(g_tex_fog, g_samplerLinear_Clamp_s, r2.zw).xyzw;
  r5.xyzw = -r3.xyzw;
  r5.xyzw = float4(1, 1, 1, 1) + r5.xyzw;
  r4.xyzw = r5.xyzw * r4.xyzw;
  r2.xyzw = r3.xyzw * r2.xyzw;
  r2.xyzw = r4.xyzw + r2.xyzw;
  r0.z = g_psScene.m_fogParam[1].y;
  r2.xyz = r2.xyz * r0.zzz;
  r2.xyz = r2.xyz;
  r2.w = r2.w;
  r2.xyzw = r2.xyzw;
  r2.xyzw = r2.xyzw;
  // Mod edit: apply the same fog transmission to the exported environment;
  // its alpha becomes that transmission.
  if (reflection_environment.a >= 0.0) reflection_environment *= saturate(r2.w);
  r1.xyz = r2.www * r1.yzw;
  r1.xyz = r1.xyz + r2.xyz;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r1.xyz = r1.xyz;
  r0.z = dot(r1.xyz, float3(0.212500006, 0.715399981, 0.0720999986));
  r0.z = 0.03125 * r0.z;
  r0.w = max(0.001953125, r0.z);
  r0.w = rsqrt(r0.w);
  r2.w = r0.z * r0.w;

  r1.rgb = ApplyTppTonemap(r1.rgb, g_psMaterial.m_materials[0].xyz);

  // Mod edit: the game's 8x8 dither is kept only without temporal
  // reconstruction, which would take its fixed pattern for detail. The target
  // is float, so nothing bands without it.
  r0.xy = frac(0.125 * r0.xy);
  r2.xyz = r1.xyz +
           (CUSTOM_RECONSTRUCTION_MODE == 0.0
                ? (inMesh.Sample(g_samplerPoint_Wrap_s, r0.xy).x - 0.5) / 128
                : 0.0);
  r2.xyz = r2.xyz;
  r2.w = r2.w;
  o0.xyzw = r2.xyzw;

#if FIX_UNORM_SRGB
  // Mod edit: the FP16 scene target has no sRGB view, so encode here as the
  // game's sRGB view did.
  o0.rgb = renodx::color::srgb::Encode(max(0, o0.rgb));
#endif

  return;
}
