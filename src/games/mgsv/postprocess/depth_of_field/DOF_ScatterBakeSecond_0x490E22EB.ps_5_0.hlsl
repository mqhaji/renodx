// Port of the second bake of the scatter depth of field, after the game's source:
// halves the first bake's near and far images again and works out what the blur of
// each size covers. The mod clamps the masks to the 0-1 range that the game's
// image has.
#include "../../rendering/game_shader_common.hlsli"

// The scene in front of and behind the focus. Alpha: the blur's radius in pixels,
// negative in front of the focus.
Texture2D<float4> near_image : register(t0);
Texture2D<float4> far_image : register(t1);
Texture2D<float4> first_masks : register(t2);  // The first bake's masks: far and near in xy, and again in zw for what it draws.

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 near_output : SV_Target0,
    out float4 far_output : SV_Target1,
    out float4 masks : SV_Target2) {
  const float2 uv = ViewToTextureCoordinate(texcoord);
  near_output = near_image.Sample(g_samplerLinear_Clamp, uv);
  far_output = far_image.Sample(g_samplerLinear_Clamp, uv);

  // Colors are averaged, but the blur takes the largest radius of the four
  // texels, of those on its side of the focus if there are any.
  static const float2 CORNERS[4] = {float2(-0.25, 0.25), float2(0.25, 0.25), float2(0.25, -0.25), float2(-0.25, -0.25)};
  float4 near_radii;
  float4 far_radii;
  [unroll]
  for (uint i = 0u; i < 4u; ++i) {
    near_radii[i] = near_image.Sample(g_samplerPoint_Clamp, uv + CORNERS[i] * g_psSystem.m_renderBuffer.zw).a;
  }
  [unroll]
  for (uint j = 0u; j < 4u; ++j) {
    far_radii[j] = far_image.Sample(g_samplerPoint_Clamp, uv + CORNERS[j] * g_psSystem.m_renderBuffer.zw).a;
  }
  float4 in_front = step(near_radii, 0.0);
  float4 behind = step(0.0, far_radii);
  if (dot(in_front, in_front) == 0.0) in_front = 1.0;
  if (dot(behind, behind) == 0.0) behind = 1.0;
  near_radii *= in_front;
  far_radii *= behind;
  near_output.a = min(min(near_radii.x, near_radii.y), min(near_radii.z, near_radii.w));
  far_output.a = max(max(far_radii.x, far_radii.y), max(far_radii.z, far_radii.w));

  // Radii up to largest are this bake's to draw, fading out over the last quarter.
  const float smallest = g_psObject.m_localParam[3].x;
  const float largest = g_psObject.m_localParam[3].y;
  const float range = largest - smallest;
  const float far_share = 1.0 - saturate((far_output.a - smallest) / range * 4.0 - 3.0);
  const float near_share = 1.0 - saturate((-near_output.a - smallest) / range * 4.0 - 3.0);
  const float4 first = first_masks.Sample(g_samplerLinear_Clamp, uv);
  masks.xy = first.xy + first.zw;
  masks.z = (far_output.a <= largest) ? (1.0 - masks.x) * far_share : 0.0;
  masks.w = (-near_output.a <= largest) ? (1.0 - masks.y) * near_share : 0.0;
  masks = saturate(masks);
}
