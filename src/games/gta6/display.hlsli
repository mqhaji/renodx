#ifndef SRC_GAMES_GTA6_DISPLAY_HLSLI_
#define SRC_GAMES_GTA6_DISPLAY_HLSLI_

#include "./common.hlsli"

// Display block: the display primaries and range. It sits at PARAM_DISPLAY in
// the tone-map parameters and at the start of the output pass's buffer.
static const uint DISPLAY_XYZ_TO_DISPLAY = 0;  // float3x3
static const uint DISPLAY_TO_XYZ = 36;         // float3x3, scRGB output
static const uint DISPLAY_BLACK = 72;          // nits at 0 (ACES Y_2_linCV)
static const uint DISPLAY_WHITE = 76;          // nits at 1

// Encoding block: how EncodeForDisplay writes the display values. It sits at
// PARAM_ENCODING in the tone-map parameters and at 80 in the output pass's buffer.
static const uint ENCODING_GAMMA = 0;   // SDR: 1.6 + 0.0533 * brightness (2.4 at 15)
static const uint ENCODING_OFFSET = 4;  // moncurve offset (sRGB: 0.055)
static const uint ENCODING_MODE = 8;    // ENCODING_MODE_*, else linear
                                        // (game: BT.1886 in SDR, linear in HDR, PQ in the output pass)
static const uint ENCODING_USE_D60_TO_D65 = 12;

static const uint ENCODING_MODE_BT1886 = 0;
static const uint ENCODING_MODE_MONCURVE = 1;
static const uint ENCODING_MODE_SCRGB = 2;
static const uint ENCODING_MODE_PQ = 3;

// The ACES ODT's last steps: AP1 -> XYZ (optionally D60 -> D65) -> display
// primaries, then the display encoding. `rgb` maps black..white to 0..1.
// `display` and `encoding` are the offsets of those blocks in `params`.
float3 EncodeForDisplay(float3 rgb, SlotBuffer params, uint display, uint encoding) {
  float3 xyz = mul(renodx::color::AP1_TO_XYZ_MAT, rgb);
  if (params.Uint(encoding + ENCODING_USE_D60_TO_D65) != 0) {
    xyz = mul(renodx::color::D60_TO_D65_MAT, xyz);
  }
  float3 output = mul(params.Float3x3(display + DISPLAY_XYZ_TO_DISPLAY), xyz);

  uint mode = params.Uint(encoding + ENCODING_MODE);
  float gamma = params.Float(encoding + ENCODING_GAMMA);
  if (mode <= ENCODING_MODE_MONCURVE) {
    output = clamp(output, 0.f, 1.f);
    if (mode == ENCODING_MODE_BT1886) {
      // ACES bt1886_r with white 1 and black 0.
      output = pow(output, 1.f / gamma);
    } else {
      // ACES moncurve_r: a power curve with a linear toe (sRGB: 2.4, 0.055).
      float offset = params.Float(encoding + ENCODING_OFFSET);
      float cutoff = pow(offset * gamma / ((offset + 1.f) * (gamma - 1.f)), gamma);
      float slope = pow((gamma - 1.f) / offset, gamma - 1.f) * pow((offset + 1.f) / gamma, gamma);
      output = select(output < cutoff, output * slope, (offset + 1.f) * pow(output, 1.f / gamma) - offset);
    }
  } else if (mode == ENCODING_MODE_SCRGB) {
    // scRGB: back to nits, to BT.709, 80 nits (or the white, if lower) = 1.
    float black = params.Float(display + DISPLAY_BLACK);
    float white = params.Float(display + DISPLAY_WHITE);
    float3 nits = max(0.f, output * (white - black) + black);
    output = mul(renodx::color::XYZ_TO_BT709_MAT, mul(params.Float3x3(display + DISPLAY_TO_XYZ), nits)) / min(80.f, white);
  } else if (mode == ENCODING_MODE_PQ) {
    output = renodx::color::pq::Encode(max(0.f, output), 1.f);
  }
  return output;
}

#endif  // SRC_GAMES_GTA6_DISPLAY_HLSLI_
