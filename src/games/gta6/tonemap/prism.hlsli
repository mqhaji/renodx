#ifndef SRC_GAMES_GTA6_TONEMAP_PRISM_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_PRISM_HLSLI_

#include "../prism.hlsl"
#include "./vanilla_plus.hlsli"

// RenoDX (Prism): Prism's tone map in its High Integration primaries, shaped after
// Vanilla+ by default, with the grading sliders on top. It takes the RRT's
// input and returns Vanilla+'s units, where 48 shows at Game Brightness.
namespace prism {
static const float3x3 AP1_TO_PRISM_MAT = mul(PRISM_HIGH_INTEGRATION_INSET, renodx::color::AP1_TO_BT709_MAT);
static const float3x3 PRISM_TO_AP1_MAT = mul(renodx::color::BT709_TO_AP1_MAT, PRISM_HIGH_INTEGRATION_OUTSET);

// Mid grey at Vanilla+'s value, with 0.94 of its log-log slope there.
static const float MID_Y = (vanilla_plus::SDR_MID - vanilla_plus::SDR_BLACK) * vanilla_plus::SDR_WHITE / (vanilla_plus::SDR_WHITE - vanilla_plus::SDR_BLACK);
static const float CONTRAST = 1.5565f * 0.94f;

// Shadows fitted to Vanilla+ in PQ over Game Brightness 100-300 and peaks
// 400-10000; softness and highlight definition tuned by eye. The sliders
// offset or scale these.
static const float SHADOW_BRIGHTNESS = 0.53f;
static const float SHADOW_SOFTNESS = 0.9f;
static const float HIGHLIGHT_DEFINITION = 0.9f;
static const float SHOULDER_STRENGTH = 24.f;
// Highlight intensity rises with log2(peak / Game Brightness), as Vanilla+'s upper
// midtones do; 1 at about 5.7 times Game Brightness.
static const float2 HIGHLIGHT_INTENSITY = float2(0.52f, 0.2f);

renodx::tonemap::prism::Config CreateConfig(float peak_nits, float diffuse_white_nits, float surround_gamma) {
  float peak_y = vanilla_plus::ComputeY(peak_nits, diffuse_white_nits, surround_gamma);
  renodx::tonemap::prism::Config config = renodx::tonemap::prism::config::CreateResolved(
      peak_y, 0.18f, MID_Y,
      PRISM_HIGH_INTEGRATION_INSET, PRISM_HIGH_INTEGRATION_OUTSET, PRISM_HIGH_INTEGRATION_INSET_TO_XYZ);
  config.contrast_function = renodx::tonemap::prism::CONTRAST_FUNCTION_ANCHORED;
  config.contrast = CONTRAST * max(RENODX_TONE_MAP_CONTRAST, 0.01f);  // Prism's anchored contrast is NaN at black at 0
  config.highlight_intensity = HIGHLIGHT_INTENSITY.x + HIGHLIGHT_INTENSITY.y * log2(peak_y / vanilla_plus::SDR_WHITE) + RENODX_TONE_MAP_HIGHLIGHT_INTENSITY - 1.f;
  config.highlight_definition = HIGHLIGHT_DEFINITION * RENODX_TONE_MAP_HIGHLIGHT_DEFINITION;
  config.shadow_brightness = SHADOW_BRIGHTNESS + RENODX_TONE_MAP_SHADOW_BRIGHTNESS - 1.f;
  config.shadow_softness = SHADOW_SOFTNESS + RENODX_TONE_MAP_SHADOW_SOFTNESS - 1.f;
  config.saturation = RENODX_TONE_MAP_SATURATION;
  config.highlight_saturation = RENODX_TONE_MAP_HIGHLIGHT_SATURATION;
  config.blowout = RENODX_TONE_MAP_BLOWOUT;
  config.deep_shadow = 0.1f * pow(RENODX_TONE_MAP_DEEP_SHADOW, 10.f);
  config.shoulder_mode = renodx::tonemap::prism::SHOUDER_CINFINITY_ROLLOFF;
  config.cinfinite_rolloff_compression_strength = SHOULDER_STRENGTH;
  config.output_gamut_mode = renodx::tonemap::prism::GAMUT_CLIP_BT2020;  // the output pass encodes BT.2020

  // The peak lands at the LUT's top input, graded with the sliders so it stays there.
  config.tone_map_white_clip = renodx::tonemap::prism::ApplyTonalGradingRaw((0.18f * exp2(vanilla_plus::LUT_TOP_STOP)).xxx, config).x;
  return config;
}
}  // namespace prism

#endif  // SRC_GAMES_GTA6_TONEMAP_PRISM_HLSLI_
