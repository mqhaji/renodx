#ifndef SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_

#include "../customtest35.hlsli"
#include "./prism.hlsli"

// RenoDX (PsychoV): PsychoV with Prism's settings and shoulder. It takes the
// scene in BT.709 without the RRT and returns BT.709 relative to Game
// Brightness, fitted to BT.2020 by contrast trade. It skips dark -> dim
// surround, so mid grey and contrast carry the surround power.
namespace psychov {
float3 ApplyToneMap(float3 bt709, renodx::tonemap::prism::Config grade, float peak, float surround_gamma) {
  float mid = pow(vanilla_plus::MID_Y / vanilla_plus::SDR_WHITE, surround_gamma);
  float contrast = grade.contrast * surround_gamma;
  float shadow_contrast = 2.f - grade.shadow_softness;  // Prism's softness mirrored about 1

  // The peak lands at the LUT's top input, graded the same way.
  float3 unused_slope;
  float clip = mid * renodx::tonemap::psychov::custom_psycho35_ApplyAnchoredTonalGrading(exp2(vanilla_plus::LUT_TOP_STOP).xxx, contrast, grade.deep_shadow, grade.highlight_definition, shadow_contrast, grade.highlight_intensity, grade.shadow_brightness, unused_slope).x;

  return renodx::tonemap::psychov::custom_psychotm_test35(
      bt709, peak, 1.f,
      grade.highlight_intensity, grade.shadow_brightness, contrast, grade.deep_shadow,
      grade.highlight_definition, shadow_contrast,
      grade.saturation, grade.highlight_saturation, grade.blowout,
      0.18f, mid, 0.f,
      1.f, 1,  // fit to BT.2020
      grade.cinfinite_rolloff_compression_strength, clip,
      false, false, 4);  // contrast trade: unchanged to 95% of each face, then a soft knee
}
}  // namespace psychov

#endif  // SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
