// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_FORWARD_AUTO_EMISSIVE_VS_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_FORWARD_AUTO_EMISSIVE_VS_HLSLI_

// Shared vertex shader for fox3dfw_constant_*auto* emissive models.
// Evaluates EV and reciprocal exposure against CUSTOM_TRUE_EXPOSURE so the
// unported pixel shaders output in post-scene exposure space.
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

cbuffer VSBones_cb : register(b6) {
  float4 VSBones[96];
};

struct VSOut {
#ifdef POSITION_FIRST
  float4 pos : SV_Position;
  float3 texcoord0 : TEXCOORD0;
  float3 texcoord1 : TEXCOORD1;
#else
  float3 texcoord0 : TEXCOORD0;
  float3 texcoord1 : TEXCOORD1;
  float4 pos : SV_Position;
#endif
};

VSOut main(
    float4 v_position : POSITION0,
    float4 v_normal : NORMAL0,
    float4 v_color : COLOR0,
    float4 v_tangent : TANGENT0,
    uint4 v_blendindices : BLENDINDICES0,
    float4 v_blendweight : BLENDWEIGHT0,
    float2 v_texcoord : TEXCOORD0) {
  VSOut o;
  float4 position = v_position;
  if (g_vsObject.m_useWeightCount.x != 0.0) {
    uint index = v_blendindices.x * 3u;
    float4 row0 = v_blendweight.x * VSBones[index];
    float4 row1 = v_blendweight.x * VSBones[index + 1u];
    float4 row2 = v_blendweight.x * VSBones[index + 2u];
    index = v_blendindices.y * 3u;
    row0 += v_blendweight.y * VSBones[index];
    row1 += v_blendweight.y * VSBones[index + 1u];
    row2 += v_blendweight.y * VSBones[index + 2u];
    index = v_blendindices.z * 3u;
    row0 += v_blendweight.z * VSBones[index];
    row1 += v_blendweight.z * VSBones[index + 1u];
    row2 += v_blendweight.z * VSBones[index + 2u];
    index = v_blendindices.w * 3u;
    row0 += v_blendweight.w * VSBones[index];
    row1 += v_blendweight.w * VSBones[index + 1u];
    row2 += v_blendweight.w * VSBones[index + 2u];
    position.x = dot(v_position, row0);
    position.y = dot(v_position, row1);
    position.z = dot(v_position, row2);
  }
  const float4 view_position = float4(
      dot(position, g_vsObject.m_viewWorld[0]),
      dot(position, g_vsObject.m_viewWorld[1]),
      dot(position, g_vsObject.m_viewWorld[2]),
      dot(position, g_vsObject.m_viewWorld[3]));
  const float4 clip_position = float4(
      dot(view_position, g_vsScene.m_projection[0]),
      dot(view_position, g_vsScene.m_projection[1]),
      dot(view_position, g_vsScene.m_projection[2]),
      dot(view_position, g_vsScene.m_projection[3]));

  const float exposure = CUSTOM_TRUE_EXPOSURE(g_vsScene.m_exposure.z);
  const float ev = -log2(exposure);
  const float blend = saturate((ev - g_vsMaterial.m_materials[1].z) / (g_vsMaterial.m_materials[1].w - g_vsMaterial.m_materials[1].z));
  const float luminance = (g_vsMaterial.m_materials[1].x + blend * (g_vsMaterial.m_materials[1].y - g_vsMaterial.m_materials[1].x)) / exposure;

  o.pos = clip_position;
  o.texcoord0 = float3(v_texcoord, luminance);
  o.texcoord1 = float3(clip_position.w * g_vsScene.m_fogParam[0].x + g_vsScene.m_fogParam[0].y, clip_position.w, g_vsObject.m_useWeightCount.w);
  return o;
}

#endif  // SRC_GAMES_MGSV_LIGHTING_FORWARD_AUTO_EMISSIVE_VS_HLSLI_
