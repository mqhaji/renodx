// SPDX-License-Identifier: MIT
// Port of Tonemap_Lum_Lacc (0x96BE4659): converts geometry luminance from
// post-scene exposure back to true exposure so eye adaptation matches vanilla
// while sky luminance (m_localParam[2].x, already using true exposure) is unchanged.
#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"

Texture2D<float4> inImage : register(t0);
Texture2D<float4> inDepth : register(t1);

float4 main(
    float2 v_texcoord : TEXCOORD0,
    float4 v_pos : SV_Position) : SV_Target0 {
  float2 uv = float2(v_texcoord.x, -v_texcoord.y) * 0.5 + 0.5;
  uv = uv * g_psObject.m_localParam[3].zw + g_psObject.m_localParam[3].xy;
  const float3 color = inImage.Sample(g_samplerPoint_Wrap, uv).xyz;
  const float geometry_luminance = max(dot(color, float3(0.212500006, 0.715399981, 0.0720999986)), 0.0) * CUSTOM_POST_SCENE_EXPOSURE_SCALE;
  const float depth = inDepth.Sample(g_samplerPoint_Wrap, uv * g_psObject.m_localParam[2].zw).x;
  const float luminance = (depth > 0.0 ? geometry_luminance : g_psObject.m_localParam[2].x);
  return float4(luminance.xxx, 1.0);
}
