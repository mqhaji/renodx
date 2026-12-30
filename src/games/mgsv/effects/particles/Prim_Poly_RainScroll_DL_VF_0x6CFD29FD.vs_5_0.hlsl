// SPDX-License-Identifier: MIT
// Port of Prim_Poly_RainScroll_DL_VF_vs (0x6CFD29FD, twin 0x20F27954):
// evaluates EV and reciprocal exposure against CUSTOM_TRUE_EXPOSURE so the
// unported pixel shader outputs in post-scene exposure space.
#include "../../shared.h"

struct VSScene {
  float4 m_projectionView[4];
  float4 m_projection[4];
  float4 m_view[4];
  float4 m_shadowProjection[4];
  float4 m_shadowProjection2[4];
  float4 m_eyepos;
  float4 m_projectionParam;
  float4 m_viewportSize;
  float4 m_exposure;
  float4 m_fogParam[3];
  float4 m_fogColor;
  float4 m_cameraCenterOffset;
  float4 m_shadowMapResolutions;
};
cbuffer cVSScene : register(b2) {
  VSScene g_vsScene : packoffset(c0);
};

struct VSObject {
  float4 m_viewWorld[4];
  float4 m_world[4];
  float4 m_useWeightCount;
  float4 m_localParam[4];
};
cbuffer cVSObject : register(b5) {
  VSObject g_vsObject : packoffset(c0);
};

struct VSMaterial {
  float4 m_materials[8];
};
cbuffer cVSMaterial : register(b4) {
  VSMaterial g_vsMaterial : packoffset(c0);
};

struct VSOut {
  float4 pos : SV_Position;
  float3 texcoord0 : TEXCOORD0;
  float3 texcoord1 : TEXCOORD1;
  float4 texcoord2 : TEXCOORD2;
  float4 texcoord3 : TEXCOORD3;
  float4 texcoord4 : TEXCOORD4;
};

VSOut main(
    float4 v_position : POSITION0,
    float4 v_color : COLOR0,
    float2 v_texcoord0 : TEXCOORD0,
    float4 v_texcoord1 : TEXCOORD1) {
  VSOut o;
  const float4 position = float4(v_position.xyz, 1.0);
  const float4 view_position = float4(
      dot(position, g_vsObject.m_viewWorld[0]),
      dot(position, g_vsObject.m_viewWorld[1]),
      g_vsObject.m_localParam[3].w + dot(position, g_vsObject.m_viewWorld[2]),
      dot(position, g_vsObject.m_viewWorld[3]));
  const float4 clip_position = float4(
      dot(view_position, g_vsScene.m_projection[0]),
      dot(view_position, g_vsScene.m_projection[1]),
      dot(view_position, g_vsScene.m_projection[2]),
      dot(view_position, g_vsScene.m_projection[3]));

  const float exposure = CUSTOM_TRUE_EXPOSURE(g_vsScene.m_exposure.z);
  const float4 params = g_vsMaterial.m_materials[0];
  const float min_luminance = max(params.z, 0.0);
  const float max_luminance = max(params.w, 0.0);
  const float ev = -log2(exposure);
  const float blend = saturate((ev - params.x) / (params.y - params.x));
  const float luminance = lerp(min_luminance, max_luminance, blend) / exposure;

  const float fade_near = abs(g_vsObject.m_localParam[3].y);
  const float fade_far = abs(g_vsObject.m_localParam[3].z);
  float fade = saturate((clip_position.w - fade_near) / max(fade_far - fade_near, 0.001));
  if (clip_position.w < fade_near) fade = 0.0;
  if (fade_far < clip_position.w) fade = 1.0;
  if (g_vsObject.m_localParam[3].z < 0.0) fade = 1.0;

  o.pos = clip_position;
  o.texcoord2 = v_color * float4(luminance.xxx, 1.0);
  o.texcoord2.w *= fade;
  o.texcoord0 = float3(v_texcoord0, v_texcoord1.x);
  o.texcoord1 = float3(v_position.x * 2.0 - 1.0, v_position.y * -2.0 + 1.0, clip_position.w);
  o.texcoord3 = float4(
      sin(g_vsMaterial.m_materials[3].z),
      cos(g_vsMaterial.m_materials[3].z),
      sin(g_vsMaterial.m_materials[3].w),
      cos(g_vsMaterial.m_materials[3].w));
  o.texcoord4 = float4(
      1.0 / g_vsScene.m_viewportSize.xy,
      sin(g_vsMaterial.m_materials[2].z),
      cos(g_vsMaterial.m_materials[2].z));
  return o;
}
