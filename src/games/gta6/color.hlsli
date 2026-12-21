#ifndef SRC_GAMES_GTA6_COLOR_HLSLI_
#define SRC_GAMES_GTA6_COLOR_HLSLI_

#include "./common.hlsli"

// ACES CTL's rounded Bradford D65 -> D60 matrix, as the game uses it.
// renodx::color::D65_TO_D60_CAT is the unrounded one and shifts results by ~5e-5.
static const float3x3 ACES_D65_TO_D60_CAT = float3x3(
    1.01303f, 0.00610531f, -0.014971f,
    0.00769823f, 0.998165f, -0.00503203f,
    -0.00284131f, 0.00468516f, 0.924507f);

// The game's AP1 -> XYZ -> BT.709 (no white-point adaptation), to its last
// bits; renodx::color's differ in the last place. Used by UI blur copies and
// PS_BlitHDRGameScreenshotToSRGB.
static const float3x3 GAME_AP1_TO_XYZ_MAT = float3x3(
    0.66245413f, 0.13400421f, 0.15618768f,
    0.27222872f, 0.67408168f, 0.05368952f,
    -0.00557466f, 0.00406073f, 1.01033902f);
static const float3x3 GAME_XYZ_TO_BT709_MAT = float3x3(
    3.24096942f, -1.53738296f, -0.49861076f,
    -0.96924388f, 1.87596786f, 0.0415551f,
    0.05563002f, -0.20397684f, 1.05697131f);

// BT.2100 ICtCp with the exact 12-bit matrices (renodx::color::ictcp derives its own).
static const float3x3 BT2020_TO_ICTCP_LMS_MAT = float3x3(
    1688.f / 4096.f, 2146.f / 4096.f, 262.f / 4096.f,
    683.f / 4096.f, 2951.f / 4096.f, 462.f / 4096.f,
    99.f / 4096.f, 309.f / 4096.f, 3688.f / 4096.f);
static const float3x3 ICTCP_LMS_TO_BT2020_MAT = renodx::math::Invert3x3(BT2020_TO_ICTCP_LMS_MAT);

static const float3x3 PQ_LMS_TO_ICTCP_MAT = float3x3(
    2048.f / 4096.f, 2048.f / 4096.f, 0.f,
    6610.f / 4096.f, -13613.f / 4096.f, 7003.f / 4096.f,
    17933.f / 4096.f, -17390.f / 4096.f, -543.f / 4096.f);
static const float3x3 ICTCP_TO_PQ_LMS_MAT = renodx::math::Invert3x3(PQ_LMS_TO_ICTCP_MAT);

// renodx::color::BT709_TO_AP0_MAT uses the unrounded CAT; the game uses ACES_D65_TO_D60_CAT.
namespace ap0 {
namespace from {
float3 BT709(float3 bt709) {
  return mul(renodx::color::XYZ_TO_AP0_MAT, mul(ACES_D65_TO_D60_CAT, mul(renodx::color::BT709_TO_XYZ_MAT, bt709)));
}
}  // namespace from
}  // namespace ap0

#endif  // SRC_GAMES_GTA6_COLOR_HLSLI_
