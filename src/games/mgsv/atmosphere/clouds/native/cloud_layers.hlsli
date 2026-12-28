// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_NATIVE_CLOUD_LAYERS_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_NATIVE_CLOUD_LAYERS_HLSLI_

// The game's older clouds (Prim_TppSkyCld3.shdr): painted layers on a dome and
// two cylinders, which the draw blends into one color over the sky's. One source
// for eight shaders. A shader's file defines its variant:
//   DOME_ONLY       the dome without the two cylinders
//   ONE_CHANNEL     textures that hold gray, in green
//   GAMMA_SPACE     works on the textures' sRGB values, without decoding them
//
// Mod edits: ApplyTppTonemap skips the game's curve when RenoDX tone mapping is on,
// and the fog volume is read smoothly.

#include "../../../rendering/game_shader_common.hlsli"
#include "../../../tonemap/tonemap.hlsli"
#include "../../fog/fog_read.hlsli"

Texture2D<float4> inDomeTexture : register(t0);
Texture2D<float4> inLowCylinderTexture : register(t1);
Texture2D<float4> inMidCylinderTexture : register(t2);
Texture2D<float4> g_tex_fog : register(t12);

float4 FetchCloudLayer(Texture2D<float4> layer, float2 uv) {
  float4 color = layer.Sample(g_samplerLinear_Wrap, uv);
#ifdef ONE_CHANNEL
  color = color.yyyw;
#endif
#ifndef GAMMA_SPACE
  color.rgb = GammaDecode(color.rgb);
#endif
  return color;
}

void main(
    float4 sky_color : COLOR0,
    float4 attribute1 : TEXCOORD1,  // xy, xz: the low and the middle cylinder's coordinates. w: the dome's opacity.
    float4 attribute2 : TEXCOORD2,  // x: the middle cylinder's opacity. zw: the dome's coordinates.
    float3 info : TEXCOORD3,        // x: share of the light's color. y: what the light adds to brightness. z: view depth.
    float4 position : SV_Position,
    out float4 output : SV_Target0,
    out float4 output_sub : SV_Target1) {
  const float4 scroll = g_psMaterial.m_materials[1];  // xy: the dome's. z, w: the cylinders'.
  const float3 light_color = g_psMaterial.m_materials[4].xyz;

  // NComputeCloudColor
  const float dome_opacity = attribute1.w;
  float4 cloud = FetchCloudLayer(inDomeTexture, attribute2.zw + scroll.xy) * dome_opacity;
#ifndef DOME_ONLY
  cloud += FetchCloudLayer(inLowCylinderTexture, attribute1.xy + float2(scroll.z, 0.0)) * (1.0 - dome_opacity);
  const float4 middle = FetchCloudLayer(inMidCylinderTexture, attribute1.xz + float2(scroll.w, 0.0)) * attribute2.x;
  cloud.rgb = cloud.rgb * (1.0 - middle.a) + middle.rgb * middle.a;
  cloud.a += middle.a;
#endif
  cloud.rgb = light_color * info.x + cloud.rgb * (1.0 - info.x);

  const float cover = min(1.0, cloud.a);
  const float luminance = g_psMaterial.m_materials[0].x * (1.0 + info.y) * g_psScene.m_exposure.z;
  float3 color = sky_color.rgb * (1.0 - cover) + cloud.rgb * luminance * cover;

  const float2 clip_position = (position.xy - 0.5) / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
  float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, info.z, g_psScene.m_fogParam[1].xy, true);
#ifdef GAMMA_SPACE
  fog.rgb = GammaCorrection(fog.rgb);
#endif
  color = color * fog.a + fog.rgb;
  color = ApplyTppTonemap(color, g_psMaterial.m_materials[5].xyz);
#ifndef GAMMA_SPACE
  color = GammaCorrection(color);
#endif
  // The clouds cover the sky draw's color themselves, so alpha is 0.
  output = float4(color, 0.0);
  output_sub = output;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_NATIVE_CLOUD_LAYERS_HLSLI_
