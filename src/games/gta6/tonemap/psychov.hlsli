#ifndef SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_

#include "../customtest35.hlsli"
#include "./customized.hlsli"

// RenoDX (PsychoV): PsychoV with Customized's settings and shoulder. It takes
// the scene in BT.709 without the RRT and returns BT.709 relative to Game
// Brightness, fitted to BT.2020 by contrast trade.
namespace psychov {
float3 ApplyToneMap(float3 bt709, customized::Config grade) {
  return renodx::tonemap::psychov::custom_psychotm_test35(
      bt709, grade.peak, 1.f,
      grade.highlights, grade.shadows, grade.contrast, grade.flare,
      grade.highlight_contrast, grade.shadow_contrast,
      customized::RRT_SATURATION * grade.saturation, grade.highlight_saturation, grade.dechroma,
      grade.anchor_in, grade.anchor_out, 0.f,
      1.f, 1,  // fit to BT.2020
      grade.shoulder_strength, grade.white_clip,
      false, false, 4);  // contrast trade: unchanged to 95% of each face, then a soft knee
}
}  // namespace psychov

#endif  // SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
