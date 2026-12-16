#ifndef SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_

#include "../customtest35.hlsli"
#include "./prism.hlsli"

// RenoDX (PsychoV): PsychoV with Prism's settings and shoulder. It takes the
// scene in BT.709 without the RRT and returns BT.709 relative to Game
// Brightness, fitted to BT.2020 by contrast trade.
namespace psychov {
float3 ApplyToneMap(float3 bt709, renodx::tonemap::prism::Config grade) {
  return renodx::tonemap::psychov::custom_psychotm_test35(
      bt709, grade.tone_map_peak / vanilla_plus::SDR_WHITE, 1.f,
      grade.highlight_intensity, grade.shadow_brightness, grade.contrast, grade.deep_shadow,
      grade.highlight_definition, 2.f - grade.shadow_softness,  // Prism's softness mirrored about 1
      grade.saturation, grade.highlight_saturation, grade.blowout,
      0.18f, grade.anchor_out.x / vanilla_plus::SDR_WHITE, 0.f,
      1.f, 1,  // fit to BT.2020
      grade.cinfinite_rolloff_compression_strength, grade.tone_map_white_clip / vanilla_plus::SDR_WHITE,
      false, false, 4);  // contrast trade: unchanged to 95% of each face, then a soft knee
}
}  // namespace psychov

#endif  // SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
