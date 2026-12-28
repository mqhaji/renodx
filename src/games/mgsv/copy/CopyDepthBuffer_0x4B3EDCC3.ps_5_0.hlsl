// Port of the depth buffer copy, after the game's source.
#include "../rendering/game_shader_common.hlsli"

Texture2D<float4> inTexture : register(t0);

void main(
    float2 clip_position : TEXCOORD0,
    out float4 output : SV_Target0,
    out float depth : SV_Depth) {
  depth = inTexture.Sample(g_samplerPoint_Wrap, ViewToTextureCoordinate(ClipToTextureCoordinate(clip_position))).x;
  output = float4(0.0, 0.0, 0.0, 1.0);
}
