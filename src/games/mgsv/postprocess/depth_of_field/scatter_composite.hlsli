// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_SCATTER_COMPOSITE_HLSLI_
#define SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_SCATTER_COMPOSITE_HLSLI_

// The port of the scatter depth of field's composites, after the game's source
// (DOF_ScatterComposite): puts together the sprites drawn for large blurs and a
// gathered blur for what they leave open, for one side of the focus.
//
// FAR_PASS: what is behind the focus. Without it, what is in front, over the far
// composite's image.

#include "../../rendering/game_shader_common.hlsli"

Texture2D<float4> scene : register(t0);  // Alpha: the blur's radius in pixels, negative in front of the focus.
// The blur drawn as sprites at three sizes. Alpha: their cover.
Texture2D<float4> sprites_1 : register(t1);
Texture2D<float4> sprites_2 : register(t2);
Texture2D<float4> sprites_3 : register(t3);
#ifdef FAR_PASS
Texture2D<float4> masks : register(t4);  // The second bake's masks.
#else
Texture2D<float4> far_layer : register(t6);
#endif

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0) {
  const float2 uv = ViewToTextureCoordinate(texcoord);
  const float2 view_share = g_psSystem.m_renderInfo.xy * g_psSystem.m_renderBuffer.zw;  // Of the render target.
  const float4 center = scene.Sample(g_samplerLinear_Clamp, uv);
  float4 sprites = sprites_1.Sample(g_samplerLinear_Clamp, uv) + sprites_2.Sample(g_samplerLinear_Clamp, uv) + sprites_3.Sample(g_samplerLinear_Clamp, uv);

  // m_localParam[3].xy: the smallest and largest radius of the gathered blur.
  // [2]: the largest radius of all, behind the focus in z and in front in w.
  const float smallest = g_psObject.m_localParam[3].x;
  const float largest = g_psObject.m_localParam[3].y;
  const float radius = clamp(center.a, -g_psObject.m_localParam[2].w, g_psObject.m_localParam[2].z);
#ifdef FAR_PASS
  const float blur = saturate((radius - smallest) / ((largest - smallest) * 0.5));
  const float gather_radius = max((min(2.0, radius) * 0.5 - 0.5) * 2.0, 0.0);
#else
  const float blur = saturate((-radius - smallest) / ((largest - smallest) * 0.5));
  const float gather_radius = min((max(-2.0, radius) * 0.5 + 0.5) * 2.0, 0.0);
#endif

  // Four samples around the pixel, at 30, 120, 210 and 300 degrees, of those on
  // the same side of the focus.
  static const float2 DIRECTIONS[4] = {float2(0.8660254, 0.5), float2(-0.5, 0.8660254), float2(-0.8660254, -0.5), float2(0.5, -0.8660254)};
  float3 around = 0.0;
  [unroll]
  for (uint i = 0u; i < 4u; ++i) {
    const float4 neighbor = scene.Sample(g_samplerLinear_Clamp, uv + (DIRECTIONS[i] * gather_radius) * (g_psSystem.m_renderBuffer.zw * view_share));
#ifdef FAR_PASS
    around += neighbor.rgb * step(0.0, neighbor.a);
#else
    around += neighbor.rgb * step(neighbor.a, 0.0);
#endif
  }
  const float3 gathered = (center.rgb + around) / 5.0;

  // The gathered blur fills what the sprites leave open.
#ifdef FAR_PASS
  const float4 mask = masks.Sample(g_samplerLinear_Clamp, uv);
  const float gather_share = mask.x + mask.z;
#else
  const float gather_share = saturate(1.0 - (-radius - largest) / ((largest - smallest) * 0.5));
#endif
  sprites /= max(sprites.a, 1.0);
  const float gather_cover = saturate(blur * gather_share - sprites.a);
  float3 color = gathered * gather_cover + sprites.rgb;
  float cover = saturate(sprites.a + gather_cover);
  // Where both leave a part open, the far pass spreads its color over it and the
  // near one shows the far image.
  const float open = saturate(blur - cover);
#ifdef FAR_PASS
  color += color * open / max(cover, 0.0001);
#else
  color += far_layer.Sample(g_samplerLinear_Clamp, uv).rgb * open;
#endif
  cover = saturate(cover + open);
  // Float targets allow negative values, which show up as black dots.
  output = max(0.0, float4(color, cover));
}

#endif  // SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_SCATTER_COMPOSITE_HLSLI_
