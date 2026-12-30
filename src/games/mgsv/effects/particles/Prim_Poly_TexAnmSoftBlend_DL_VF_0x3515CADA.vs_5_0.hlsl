// SPDX-License-Identifier: MIT
// Port of Prim_Poly_TexAnmSoftBlend_DL_VF_vs (0x3515CADA, twin 0xB5289958):
// evaluates EV against CUSTOM_TRUE_EXPOSURE while keeping output screen-relative.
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
  float3 texcoord1 : TEXCOORD1;
  float4 texcoord2 : TEXCOORD2;
  float4 texcoord3 : TEXCOORD3;
};

VSOut main(
    float4 v_position : POSITION0,
    float4 v_color : COLOR0,
    float2 v_texcoord0 : TEXCOORD0,
    float4 v_texcoord1 : TEXCOORD1,
    float4 v_texcoord2 : TEXCOORD2) {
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

  // CalculateTextureAnimeBlendUV
  const float4 anim = g_vsMaterial.m_materials[1].wxyz;
  const float frame_time = max(anim.y, 1e-4);
  const uint cols = (uint)anim.z;
  const uint rows = (uint)anim.w;
  const uint total_frames = cols * rows;
  const float inv_cols = 1.0 / (float)cols;
  const float inv_rows = 1.0 / (float)rows;
  const float mode_div = anim.x / 10.0;
  const float mode_frac = (mode_div >= -mode_div) ? frac(max(mode_div, -mode_div)) : -frac(max(mode_div, -mode_div));
  const uint clamp_mode = (uint)mode_div;
  const float time_in_frames = v_texcoord1.x / frame_time;
  uint frame0 = (uint)time_in_frames;
  if (((uint)(mode_frac * 10.0)) != 0u) {
    frame0 += (uint)(v_texcoord1.z * (float)total_frames);
  }
  uint frame1 = frame0 + 1u;
  if (clamp_mode != 0u) {
    const uint last = (total_frames > 0u) ? asuint(asint(cols) * asint(rows) - 1) : 0u;
    frame0 = min(last, frame0);
    frame1 = min(last, frame1);
  } else {
    frame0 = frame0 % total_frames;
    frame1 = frame1 % total_frames;
  }
  const float blend_frac = (time_in_frames >= -time_in_frames) ? frac(max(time_in_frames, -time_in_frames)) : -frac(max(time_in_frames, -time_in_frames));

  o.pos = clip_position;
  o.texcoord0 = float2(inv_cols * (float)(frame0 % cols) + v_texcoord0.x, inv_rows * (float)(frame0 / cols) + v_texcoord0.y);
  o.texcoord1 = float3(inv_cols * (float)(frame1 % cols) + v_texcoord0.x, inv_rows * (float)(frame1 / cols) + v_texcoord0.y, blend_frac);
  o.texcoord2 = float4(g_vsScene.m_exposure.z / exposure, 1.0, clip_position.w, g_vsObject.m_localParam[3].y < 0.0 ? 1.0 : 0.0);
  o.texcoord3 = float4(luminance * v_color.rgb, v_color.a * fade);
  return o;
}
