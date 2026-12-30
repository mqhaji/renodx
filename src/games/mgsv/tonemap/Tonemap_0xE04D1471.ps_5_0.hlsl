// Port of the final tonemap pass, after the game's source: bloom and the color
// LUT. The mod adds Enhanced bloom and carries the SDR LUT's grade to HDR;
// GammaControl applies the final tone map.
#include "../postprocess/bloom/bloom.hlsli"
#include "../rendering/game_shader_common.hlsli"
#include "tonemap.hlsli"

Texture2D<float4> inImage : register(t0);  // The scene, sRGB-encoded.
Texture2D<float4> inColorLUT : register(t6);
Texture2D<float4> inBloom : register(t7);
Texture2D<float4> inFftBloom : register(t8);

void main(
    float2 clip_position : TEXCOORD0,
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  const float2 bloom_uv = ClipToTextureCoordinate(clip_position);
  float3 scene = inImage.Sample(g_samplerPoint_Wrap, position.xy * g_psSystem.m_renderBuffer.zw).rgb;

  // Each mode reads only its bloom representation; the scene leaves either branch in linear light, which the game
  // takes to be the square.
  [branch]
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    scene = BlendEnhancedBloom(scene, inBloom, inFftBloom, g_samplerLinear_Clamp, bloom_uv);
    scene *= scene;
  } else {
    // The game's bloom blends toward white and expects SDR input, so with RenoDX tone mapping each channel is
    // compressed into SDR for the blend and expanded again after.
    scene *= scene;
    [branch]
    if (CUSTOM_BLOOM_STRENGTH != 0.f) {
      const float3 bloom = inBloom.Sample(g_samplerLinear_Clamp, bloom_uv + 2.f * g_psSystem.m_renderBuffer.zw).rgb;
      float3 scale = 1.f;
      if (RENODX_TONE_MAP_TYPE != 0.f) {
        const float3 compressed = ApplyAnchoredCInfinityShoulder(scene, 1.f, 0.5f, 2.f);
        scale = renodx::math::DivideSafe(compressed, scene, 1.f);
        scene = compressed;
      }
      scene = lerp(scene, lerp(scene, 1.f, min(0.5f, bloom)), CUSTOM_BLOOM_STRENGTH) / scale;
    }
  }

  // Stays sRGB-encoded and untonemapped: GammaControl tone maps the finished image.
  output.rgb = Sample2DLUTWithScaling(scene, inColorLUT, g_samplerLinear_Clamp);
  // FXAA reads this brightness and leaves zero; with reconstruction it does not run (engine/fxaa.hpp).
  output.a = (CUSTOM_RECONSTRUCTION_MODE == 0.f) ? dot(output.rgb, float3(0.299, 0.587, 0.114)) : 0.f;
}
