#ifndef SRC_GAMES_GTA6_UI_BLUR_HLSLI_
#define SRC_GAMES_GTA6_UI_BLUR_HLSLI_

// The tone map that turns the HDR frame into the UI blur's SDR copies
// (PS_PassthroughCopyWithTonemapping, PS_GaussianPyramidAnalysisWithTonemapping),
// as the weapon wheel draws them. The game grades the frame, rolls its
// luminance off toward a white, and encodes white to 1 with a power.

#include "../common.hlsli"

// Parameter buffer: byte offsets.
static const uint BLUR_TONE_MAP = 32;  // x: knee (fraction of white), y: shoulder, z: white, w: gamma
static const uint BLUR_GRADE = 48;     // y: scale, z: contrast, w: pivot

// The game's AP1 -> XYZ -> BT.709 (no white-point adaptation), to its last
// bits; renodx::color's differ in the last place.
static const float3x3 BLUR_AP1_TO_XYZ_MAT = float3x3(
    0.66245413f, 0.13400421f, 0.15618768f,
    0.27222872f, 0.67408168f, 0.05368952f,
    -0.00557466f, 0.00406073f, 1.01033902f);
static const float3x3 BLUR_XYZ_TO_BT709_MAT = float3x3(
    3.24096942f, -1.53738296f, -0.49861076f,
    -0.96924388f, 1.87596786f, 0.0415551f,
    0.05563002f, -0.20397684f, 1.05697131f);

// RenoDX's tone mappers already give SDR's tone scale with white at Game
// Brightness, so their frame is clipped there as SDR's unorm frame is.
float3 ToneMapForUiBlur(float3 ap1, SlotBuffer params) {
  float4 tone_map = params.Float4(BLUR_TONE_MAP);
  if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA) {
    return pow(saturate(mul(renodx::color::AP1_TO_BT709_MAT, ap1) / RENODX_DIFFUSE_WHITE_NITS), 1.f / tone_map.w);
  }

  float4 grade = params.Float4(BLUR_GRADE);
  float3 color = max(0.f, mad(grade.z, mad(grade.y, ap1, -grade.w), grade.w));
  // AP1 luminance, summed in the game's order.
  float3 weights = BLUR_AP1_TO_XYZ_MAT[1];
  float luminance = mad(weights.b, color.b, mad(weights.r, color.r, weights.g * color.g));
  float knee = tone_map.z * tone_map.x;
  float over = max(0.f, luminance - knee);
  float mapped = mad(over, 1.f / mad(over * (1.f / max(1e-6f, tone_map.z - knee)), tone_map.y, 1.f), min(luminance, knee));
  color *= mapped * (1.f / max(1e-6f, luminance));
  float3 bt709 = mul(BLUR_XYZ_TO_BT709_MAT, mul(BLUR_AP1_TO_XYZ_MAT, color));
  return pow(saturate(bt709 * (1.f / tone_map.z)), 1.f / tone_map.w);
}

#endif  // SRC_GAMES_GTA6_UI_BLUR_HLSLI_
