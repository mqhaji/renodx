// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_SKY_NATIVE_SKY_PRIMITIVE_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_SKY_NATIVE_SKY_PRIMITIVE_HLSLI_

// The game's textured primitives in the sky (Prim_Poly_FastDraw_SSky.shdr). One
// source for two shaders: with VOLUMETRIC_FOG they are seen through the fog.
//
// Mod edits: ApplyTppTonemap skips the game's curve when RenoDX tone mapping is on,
// and the fog volume is read smoothly.

#include "../../../rendering/game_shader_common.hlsli"
#include "../../../tonemap/tonemap.hlsli"
#include "../../fog/fog_read.hlsli"

Texture2D<float4> inTexture : register(t0);
SamplerState inTextureSampler : register(s0);
Texture2D<float4> g_tex_fog : register(t12);

void main(
    float2 base_uv : TEXCOORD0,
    float fog_gain : TEXCOORD3,
    float4 vertex_color : TEXCOORD1,
    float4 params : TEXCOORD2,  // x, y: brightness. z: view depth.
    float4 position : SV_Position,
    out float4 output : SV_Target0,
    out float4 output_sub : SV_Target1) {
  // NComputePrimitiveColorFastDraw. 154.6 decodes to the most a half float holds.
  const float4 base = inTexture.Sample(inTextureSampler, base_uv);
  float4 color = float4(pow(clamp(base.rgb / base.a * vertex_color.rgb * (params.x * params.y), 0.0, 154.6), 2.2), 1.0);

#ifdef VOLUMETRIC_FOG
  const float4 primitive_color = g_psObject.m_localParam[3];  // As in lit_particle.hlsli, its signs choose how it is drawn.
  const float2 clip_position = (position.xy - 0.5) / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
  float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, params.z, g_psScene.m_fogParam[1].xy, true);
  fog.rgb *= fog_gain;
  fog.a = 1.0 - (1.0 - fog.a) * fog_gain;
  color = ApplyVolumetricFog(color, fog, primitive_color.y < 0.0);
  if (primitive_color.z < 0.0) clip(color.a - (0.5 - 1.0 / 255.0));
#endif

  color.rgb = GammaCorrection(ApplyTppTonemap(color.rgb, g_psMaterial.m_materials[0].xyz));
  output = float4(color.rgb * color.a, color.a);
  output_sub = output;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_SKY_NATIVE_SKY_PRIMITIVE_HLSLI_
