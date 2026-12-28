// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_LOCAL_REFLECTION_COMPOSITE_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_LOCAL_REFLECTION_COMPOSITE_HLSLI_

// The game's draws that put its screen-space reflections in the scene, after the
// source embedded in them. A shader's file defines its variant:
//   REFLECTION_ADD_BUFFER   LocalReflectionAddBuffer: blurred by roughness and
//                           blended by the trace's alpha. Without it,
//                           LocalReflectionComposite: added to the scene
//
// Mod edits are marked below. With an enhanced result bound for the view, the
// mod composes that in place of the game's reflection (composition.hlsli).

#include "../../rendering/game_shader_common.hlsli"
#include "composition.hlsli"

Texture2D<float4> inColorImage : register(t0);
Texture2D<float4> inRefMapImage : register(t1);  // The trace (local_reflection.hlsli); its mips are blurred.
Texture2D<float4> inMaterialImage : register(t2);

void main(float4 position : SV_Position0, out float4 color : SV_Target0) {
  const float2 pixel = position.xy - 0.5;
  // The game reads just short of the pixel's center.
  const float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psSystem.m_renderBuffer.zw;
  color.a = 1.0;

  // Mod edit: the enhanced result, for general surfaces and the sortie floor
  // alike. ComposeReflections takes extended sRGB, which the FP16 target holds; a
  // game sRGB view has decoded it.
  if (CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING) {
    const ReflectionResult result = LoadReflectionResult(uv);
    if (result.replaces_native) {
      color.rgb = inColorImage.Sample(g_samplerLinear_Wrap, uv).rgb;
#if !FIX_UNORM_SRGB
      color.rgb = renodx::color::srgb::Encode(max(color.rgb, 0.0));
#endif
      color.rgb = ComposeReflections(color.rgb, result);
      return;
    }
  }

#ifdef REFLECTION_ADD_BUFFER
  // m_localParam[3]: the reflection's strength (x) and a bias on roughness (y).
  const float2 material = inMaterialImage.Sample(g_samplerPoint_Wrap, uv).xy;
  const float4 reflection = inRefMapImage.SampleLevel(g_samplerLinear_Wrap, uv, saturate(material.x + g_psObject.m_localParam[3].y) * 5.0);
#endif
  float3 scene = inColorImage.Sample(g_samplerLinear_Wrap, uv).rgb;
#if FIX_UNORM_SRGB
  // Mod edit: decode the FP16 target's extended sRGB, as the game's view did.
  scene = renodx::color::srgb::Decode(max(scene, 0.0));
#endif
#ifdef REFLECTION_ADD_BUFFER
  const float3 light = reflection.rgb * material.y * g_psObject.m_localParam[3].x;
  const float share = reflection.a * material.y * g_psObject.m_localParam[3].x;
  scene = scene * (1 - share) + light * share;
#else
  const float specular = inMaterialImage.Sample(g_samplerLinear_Wrap, uv).y;
  scene += inRefMapImage.Sample(g_samplerLinear_Wrap, uv).rgb * specular;
#endif
  color.rgb = GammaCorrection(scene);
}

#endif  // SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_LOCAL_REFLECTION_COMPOSITE_HLSLI_
