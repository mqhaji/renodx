#ifndef SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_

#include "./psychov/test37.hlsli"

// RenoDX (PsychoV-37): original PsychoV Test37 (Weighted Opponent log-cone
// response with folded Log 1-Step BT.2020 gamut compression). Takes the scene
// in BT.709 without the RRT and returns BT.709 relative to Game Brightness.
namespace psychov {
struct Config {
  float peak;
  float exposure;
  float highlights;
  float shadows;
  float contrast;
  float saturation;
  float cone_response_exponent;
  float anchor_in;
  float anchor_out;
};

float3 ApplyToneMap(float3 bt709, Config config) {
  return renodx::tonemap::psychov::psychotm_test37(
      bt709, config.peak, config.exposure,
      config.highlights, config.shadows,
      max(config.contrast, 1e-4f), config.saturation,
      config.cone_response_exponent,
      config.anchor_in.xxx, config.anchor_out.xxx,
      1.f, 1);  // fit to BT.2020; remaining params use stock Test37 defaults
}
}  // namespace psychov

#endif  // SRC_GAMES_GTA6_TONEMAP_PSYCHOV_HLSLI_
