// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_POLY_VS_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_POLY_VS_HLSLI_

// Shared vertex shader for Prim_Poly_FastDraw_DL(_VF) and Prim_Poly_Softblend_DL(_VF).
// Evaluates EV against CUSTOM_TRUE_EXPOSURE so day/night flare brightness does not
// shift under post-scene exposure, while keeping output screen-relative.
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
  float2 texcoord0 : TEXCOORD0;
  float4 texcoord1 : TEXCOORD1;
  float4 texcoord2 : TEXCOORD2;
};

VSOut main(
    float4 v_position : POSITION0,
    float4 v_color : COLOR0,
    float2 v_texcoord : TEXCOORD0) {
  VSOut o;
  const float4 position = float4(v_position.xyz, 1.0);
  const float3 world_position = float3(
      dot(position, g_vsObject.m_world[0]),
      dot(position, g_vsObject.m_world[1]),
      dot(position, g_vsObject.m_world[2]));
  const float3 toward_vertex = normalize(world_position - g_vsScene.m_eyepos.xyz);
  const float4 offset_position = float4(world_position + toward_vertex * g_vsObject.m_localParam[3].w, 1.0);
  float4 clip_position = float4(
      dot(offset_position, g_vsScene.m_projectionView[0]),
      dot(offset_position, g_vsScene.m_projectionView[1]),
      dot(offset_position, g_vsScene.m_projectionView[2]),
      dot(offset_position, g_vsScene.m_projectionView[3]));

  const float fade_near = abs(g_vsObject.m_localParam[3].y);
  const float fade_far = abs(g_vsObject.m_localParam[3].z);
  float fade = saturate((clip_position.w - fade_near) / max(fade_far - fade_near, 0.001));
  if (clip_position.w < fade_near) fade = 0.0;
  if (fade_far < clip_position.w) fade = 1.0;
  if (g_vsObject.m_localParam[3].z < 0.0) fade = 1.0;
  if (g_vsObject.m_localParam[3].x < 0.0 && fade <= 0.0) clip_position.xyz = 0.0;

  const float exposure = CUSTOM_TRUE_EXPOSURE(g_vsScene.m_exposure.z);
  const float4 params = g_vsMaterial.m_materials[0];
  const float ev = -log2(exposure);
  const float blend = saturate((ev - params.x) / (params.y - params.x));
  const float luminance = lerp(max(params.z, 0.0), max(params.w, 0.0), blend);

  const float4 color = float4(luminance * v_color.rgb, v_color.a * fade);
  const float4 view_params = float4(g_vsScene.m_exposure.z / exposure, 1.0, clip_position.w, g_vsObject.m_localParam[3].y < 0.0 ? 1.0 : 0.0);

  o.pos = clip_position;
  o.texcoord0 = v_texcoord;
#ifdef SWAP_TEXCOORD_1_2
  o.texcoord1 = view_params;
  o.texcoord2 = color;
#else
  o.texcoord1 = color;
  o.texcoord2 = view_params;
#endif
  return o;
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_EMISSIVE_PARTICLE_POLY_VS_HLSLI_
