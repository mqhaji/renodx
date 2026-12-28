// Port of the subtitles, after the game's source (ComputeColor2): white letters
// with a black border, from a texture that holds the letters in alpha. The mod
// clamps the output, which away from the letters is not a number: the game's
// 8-bit target stores that as 0, a float target keeps it.
#include "../rendering/game_shader_common.hlsli"

Texture2D<float4> inTexture : register(t8);

void main(
    float2 uv : TEXCOORD0,
    float4 color : COLOR0,
    float4 mask : COLOR1,
    out float4 output : SV_Target0) {
  const float letter = max(inTexture.Sample(g_samplerLinear_Wrap, uv).a, mask.a);

  // The border: the letters around the pixel, 1.2 pixels away.
  // m_localParam[2]: the smallest and largest offset.
  const float2 right = ddx(uv);
  const float2 down = ddy(uv);
  const float2 least = g_psObject.m_localParam[2].xy;
  const float2 most = g_psObject.m_localParam[2].zw;
  const float4 around = float4(
      inTexture.Sample(g_samplerLinear_Wrap, uv + clamp(-down * 1.2, least, most)).a,
      inTexture.Sample(g_samplerLinear_Wrap, uv + clamp(-right * 1.2, least, most)).a,
      inTexture.Sample(g_samplerLinear_Wrap, uv + clamp(right * 1.2, least, most)).a,
      inTexture.Sample(g_samplerLinear_Wrap, uv + clamp(down * 1.2, least, most)).a);
  float count = 0.0;
  if (around.x > 0.0) count += 1.0;
  if (around.y > 0.0) count += 1.0;
  if (around.z > 0.0) count += 1.0;
  if (around.w > 0.0) count += 1.0;
  float border = around.x + around.y + around.z + around.w;
  const float covered = step(0.0001, letter + border);
  border = pow(abs(border / count), 0.4);

  output = saturate(float4(letter.xxx, letter > 0.0 ? 1.0 : border) * covered);
}
