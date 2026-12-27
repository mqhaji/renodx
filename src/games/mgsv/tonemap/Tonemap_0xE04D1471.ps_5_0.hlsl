// Port of the native final tonemap pass: bloom and color LUT. The mod adds the enhanced
// bloom mode and carries the SDR LUT's grade to HDR; GammaControl applies the final tone map.
#include "../postprocess/bloom/bloom.hlsli"
#include "tonemap.hlsli"

// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:33 2026

// clang-format off
cbuffer cPSSystem : register(b0)
{
  struct
  {
    float4 m_param;
    float4 m_renderInfo;
    float4 m_renderBuffer;
    float4 m_dominantLightDir;
  } g_psSystem : packoffset(c0);
}
// clang-format on

SamplerState g_samplerPoint_Wrap_s : register(s8);
SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inImage : register(t0);
Texture2D<float4> inColorLUT : register(t6);
Texture2D<float4> inBloom : register(t7);

// 3Dmigoto declarations
#define cmp -

void main(
    float2 v0: TEXCOORD0,
    float4 v1: SV_Position0,
    out float4 o0: SV_Target0) {
  float4 r0, r1, r2;

  r0.xy = float2(-0.5, -0.5) + v1.xy;
  r0.zw = g_psSystem.m_renderBuffer.zw;
  r1.xy = float2(0.5, 0.5) * r0.zw;
  r0.xy = r0.xy * r0.zw;
  r0.xy = r0.xy + r1.xy;
  r1.xy = v0.xy;
  r1.z = -r1.y;
  r0.zw = float2(0.5, 0.5) * r1.xz;
  r0.zw = float2(0.5, 0.5) + r0.zw;
  r1.xyz = inImage.Sample(g_samplerPoint_Wrap_s, r0.xy).xyz;

  // Each mode reads only its own bloom representation; the scene leaves either branch in linear.
  float3 scene = r1.rgb;
  [branch]
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    [branch]  // Zero strength also skips the four reconstruction samples.
    if (CUSTOM_BLOOM_STRENGTH != 0.f) {
      const float3 bloom = SampleEnhancedBloom(inBloom, g_samplerLinear_Clamp_s, r0.zw);
      scene = renodx::color::srgb::EncodeSafe(
          lerp(renodx::color::srgb::DecodeSafe(scene), bloom, CUSTOM_BLOOM_STRENGTH * 0.1f));
    }
    scene *= scene;
  } else {
    // The native bloom blends toward white and expects SDR input, so with RenoDX tone mapping each channel is
    // compressed into SDR for the blend and expanded again after.
    const float3 bloom = inBloom.Sample(g_samplerLinear_Clamp_s, r0.zw + 2.f * g_psSystem.m_renderBuffer.zw).rgb;
    scene *= scene;
    float3 scale = 1.f;
    if (RENODX_TONE_MAP_TYPE != 0.f) {
      const float3 compressed = ApplyAnchoredCInfinityShoulder(scene, 1.f, 0.5f, 2.f);
      scale = renodx::math::DivideSafe(compressed, scene, 1.f);
      scene = compressed;
    }
    scene = lerp(scene, lerp(scene, 1.f, min(0.5f, bloom)), CUSTOM_BLOOM_STRENGTH) / scale;
  }

  // Stays sRGB-encoded and untonemapped: GammaControl tone maps the finished image.
  r0.rgb = Sample2DLUTWithScaling(scene, inColorLUT, g_samplerLinear_Clamp_s);

  // FXAA reads this brightness and leaves zero; with reconstruction it does not run (engine/fxaa.hpp).
  o0.w = (CUSTOM_RECONSTRUCTION_MODE == 0.f) ? dot(r0.xyz, float3(0.298999995, 0.587000012, 0.114)) : 0.f;
  o0.xyz = r0.xyz;
  return;
}
