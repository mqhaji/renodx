// Port of the tonemap pass that grades with a matrix and a curve per channel,
// after the game's source. The mod adds Enhanced bloom and the bloom strength
// setting; the output stays SDR.
#include "../postprocess/bloom/bloom.hlsli"
#include "../rendering/game_shader_common.hlsli"
#include "tonemap.hlsli"

Texture2D<float4> inImage : register(t0);     // The scene, sRGB-encoded.
Texture2D<float4> inColorLUT : register(t6);  // The curves, 128 texels wide.
Texture2D<float4> inBloom : register(t7);
Texture2D<float4> inFftBloom : register(t8);

void main(
    float2 clip_position : TEXCOORD0,
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  const float2 bloom_uv = ClipToTextureCoordinate(clip_position);
  float3 scene = inImage.Sample(g_samplerPoint_Wrap, position.xy * g_psSystem.m_renderBuffer.zw).rgb;

  // Each mode reads only its bloom representation. The game takes the encoded
  // color's square for linear light, and its root to encode it again.
  [branch]
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    scene = BlendEnhancedBloom(scene, inBloom, inFftBloom, g_samplerLinear_Clamp, bloom_uv);
    scene *= scene;
  } else {
    scene *= scene;
    [branch]
    if (CUSTOM_BLOOM_STRENGTH != 0.f) {
      const float3 bloom = min(inBloom.Sample(g_samplerLinear_Clamp, bloom_uv + 2.0 * g_psSystem.m_renderBuffer.zw).rgb, 0.5);
      scene = lerp(scene, (scene + bloom) - (scene * bloom), CUSTOM_BLOOM_STRENGTH);
    }
  }
  scene = saturate(scene);
  scene *= rsqrt(max(scene, 0.5 / 256.0));

  // Here the shadow projection holds the color matrix, with the vector on the left.
  const float3 color = mul(float4(scene * g_psMaterial.m_materials[0].xyz, 0.0), g_psScene.m_shadowProjection).xyz;
  const float lut_scale = 127.0 / 128.0;
  const float lut_offset = 0.5 / 128.0;
  output.r = inColorLUT.Sample(g_samplerLinear_Clamp, lut_scale * color.r + lut_offset).r;
  output.g = inColorLUT.Sample(g_samplerLinear_Clamp, lut_scale * color.g + lut_offset).g;
  output.b = inColorLUT.Sample(g_samplerLinear_Clamp, lut_scale * color.b + lut_offset).b;
  output.a = dot(output.rgb, float3(0.299, 0.587, 0.114));  // For FXAA.
}
