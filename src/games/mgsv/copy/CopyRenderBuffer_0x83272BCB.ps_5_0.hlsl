// Port of the image copy that bloom, depth of field and motion blur use, after the
// game's source. The mod clamps negative output, which float targets allow.
#include "../rendering/game_shader_common.hlsli"

Texture2D<float4> inImage : register(t0);

void main(
    float4 position : SV_Position,
    float2 clip_position : TEXCOORD0,
    out float4 output : SV_Target0) {
  // m_localParam[3]: the part of the image to read, its corner in xy and its size in zw.
  const float2 uv = g_psObject.m_localParam[3].xy + ClipToTextureCoordinate(clip_position) * g_psObject.m_localParam[3].zw;
  output = max(0.0, inImage.Sample(g_samplerLinear_Clamp, uv));
}
