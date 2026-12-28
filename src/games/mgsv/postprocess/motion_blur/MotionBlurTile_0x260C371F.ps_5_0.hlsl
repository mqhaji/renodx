// Port of MotionBlurTile, after the game's source: keeps the longest of four
// motions around each pixel of a smaller tile image. Its first pass reads the
// combined motion image in either form (rendering/motion.hlsli); its later passes
// read its own 8-bit tile images, which are always in the game's form.
#include "../../rendering/game_shader_common.hlsli"
#include "../../rendering/motion.hlsli"

Texture2D<float4> inVelocity : register(t0);

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0) {
  // m_localParam[0] holds the source pixel size in xy and the largest UV to
  // sample in zw.
  const float2 uv = ViewToTextureCoordinate(texcoord);
  const float2 offset = 0.25 * g_psObject.m_localParam[0].xy;
  const float2 clamp_uv = g_psObject.m_localParam[0].zw;
  const float2 offsets[4] = {float2(-offset.x, -offset.y), float2(offset.x, -offset.y), float2(-offset.x, offset.y), float2(offset.x, offset.y)};

  // Longest motion first; a later sample replaces it only if strictly longer.
  float2 longest = 0.0;
  float longest_squared = 0.0;
  [unroll]
  for (int i = 0; i < 4; ++i) {
    const float2 velocity = MotionBlurVelocity(inVelocity.Sample(g_samplerPoint_Clamp, min(uv + offsets[i], clamp_uv)));
    const float velocity_squared = dot(velocity, velocity);
    if (velocity_squared > longest_squared) {
      longest = velocity;
      longest_squared = velocity_squared;
    }
  }
  output = float4(0.0, 0.0, 0.5 + 0.5 * longest);
}
