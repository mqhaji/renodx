// Port of the native gamma control pass that writes the final image. The mod tone maps the scene,
// adds film grain, scales it to Game Brightness and encodes it for the swap chain. The UI layer goes
// to two more outputs, its color and the share of the scene it leaves, which the blend at Present
// puts over the scene after ReShade's effects
// (presentation/output/ui_compose.hpp).
#include "../../tonemap/tonemap.hlsli"
#include "swap_chain_encoding.hlsli"

// ---- Created with 3Dmigoto v1.4.1 on Tue Feb 17 09:33:22 2026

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

SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inImage : register(t0);
// The UI layer (presentation/output/ui_layer.hpp): the UI's color, and in alpha
// how much of the scene shows through it. Without UI it holds color 0 and alpha
// 1. An image without a layer has none bound.
Texture2D<float4> ui_layer : register(t1);
// The layer's tint: per-channel factors from UI that multiplies the scene. 1 without such UI;
// bound with the layer.
Texture2D<float4> ui_tint : register(t2);

void main(
    float4 position: SV_Position0,
    float2 texcoord: TEXCOORD0,
    out float4 image: SV_Target0,
    out float4 ui_color: SV_Target1,
    out float4 ui_share: SV_Target2) {
  const float2 uv = g_psSystem.m_renderBuffer.zw * (g_psSystem.m_renderInfo.xy * texcoord);
  float4 scene = inImage.Sample(g_samplerLinear_Clamp_s, uv);

  // The image holds the scene sRGB-encoded and not yet tone mapped, with what the game draws into it
  // after post-processing (target markers, overlay models), so those are tone mapped with it.
  float3 linear_scene = ApplyFinalTonemap(renodx::color::srgb::DecodeSafe(scene.rgb));
  // Here and not in the FXAA port, which some engine modifications turn off.
  if (CUSTOM_FILM_GRAIN_STRENGTH != 0.f) {
    linear_scene = renodx::effects::ApplyFilmGrain(linear_scene, uv, CUSTOM_FILM_GRAIN_RANDOM, CUSTOM_FILM_GRAIN_STRENGTH * 0.03f, 1.f);
  }
  // The encode below takes UI Brightness as white.
  linear_scene *= RENODX_DIFFUSE_WHITE_NITS / RENODX_GRAPHICS_WHITE_NITS;
  // Encoded again as the game's image was, for the UI blend.
  if (RENODX_GAMMA_CORRECTION) {
    scene.rgb = renodx::color::gamma::EncodeSafe(linear_scene);
  } else {
    scene.rgb = renodx::color::srgb::EncodeSafe(linear_scene);
  }

  image = float4(EncodeForSwapChain(scene.rgb), saturate(scene.a));

  // The blend at Present computes ui_color + ui_share x scene on the scene's values above, which are
  // encoded as the game's were when it blended its UI. An unbound layer reads as alpha 0, which would
  // hide the scene, so without one the outputs leave the scene as it is.
  ui_color = float4(0.f, 0.f, 0.f, 1.f);
  ui_share = 1.f;
  float2 ui_size;
  ui_layer.GetDimensions(ui_size.x, ui_size.y);
  if (ui_size.x != 0.f) {
    const float4 ui = ui_layer.SampleLevel(g_samplerLinear_Clamp_s, uv, 0.f);
    ui_color.rgb = ui.rgb;
    ui_share.rgb = ui.a * ui_tint.SampleLevel(g_samplerLinear_Clamp_s, uv, 0.f).rgb;
  }
}
