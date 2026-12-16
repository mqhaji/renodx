#ifndef SRC_GAMES_GTA6_TONEMAP_TONEMAP_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_TONEMAP_HLSLI_

#include "../color.hlsli"
#include "../display.hlsli"
#include "./aces.hlsli"

// The game's ACES pipeline: the ACES 1.0 RRT with adjustable glow and red
// modifier, then either the ACES 1.0 RRT + ODT splines (c5, c9) or the ACES 1.1
// single-stage tone scale (SSTS), with parameters from the game's buffers.
//
// Values the game sets (SETTINGS.md):
//   SDR: always ACES 1.0 c5 + the 48-nit c9 (0.02, 4.8, 48 nits), dim surround
//     on, ODT saturation 0.93, encoding mode 0 with the brightness gamma.
//   HDR: always the SSTS (min = black level, max = peak, mid = 20-50 nits from
//     paper white), dim surround off, output scale 1, linear output in nits.
//   Never used: encoding modes 1-3, the SSTS in SDR, c9 in HDR.

// Tone-map parameters. The ODT spline parameters (0-195) are listed with
// OdtToneScale.
static const uint PARAM_DISPLAY = 196;
static const uint PARAM_OUTPUT_BLACK = PARAM_DISPLAY + DISPLAY_BLACK;
static const uint PARAM_OUTPUT_WHITE = PARAM_DISPLAY + DISPLAY_WHITE;
static const uint PARAM_OUTPUT_SCALE = 276;     // HDR: always 1
static const uint PARAM_USE_SSTS = 280;         // 0: ACES 1.0 c5 + c9, else ACES 1.1 SSTS
static const uint PARAM_LUMINANCE_BLEND = 284;  // 0: per channel, 1: luminance tone scale
static const uint PARAM_SURROUND_GAMMA = 288;   // dark -> dim surround power on Y (ACES 0.9811)
static const uint PARAM_ENCODING = 292;
static const uint PARAM_ODT_SATURATION = 308;  // ACES 0.93
static const uint PARAM_USE_DIM_SURROUND = 312;
static const uint PARAM_USE_LUMINANCE_MODE = 316;
static const uint PARAM_RED_MODIFIER = 320;     // 1 = ACES
static const uint PARAM_GLOW = 324;             // 1 = ACES
static const uint PARAM_CHROMA_BOOST = 332;     // <= 0 disables
static const uint PARAM_CHROMA_RANGE = 336;     // float2: chroma / I where the boost fades out
static const uint PARAM_SHADOW_RANGE = 344;     // float2: log2(Y / reference) where it fades in
static const uint PARAM_HIGHLIGHT_RANGE = 352;  // float2: log2(Y / reference) where it fades out
static const uint PARAM_REFERENCE_NITS = 360;   // SDR 4.8, HDR mid grey
static const uint PARAM_INTENSITY_FLOOR = 364;  // fraction of the reference's I

// The ODT tone scale (AP1 in, nits out), read from the parameter buffer:
//   ACES 1.0 segmented_spline_c9_fwd: coefsLow[10] @0, coefsHigh[10] @40,
//     minPoint @80, midPoint @88, maxPoint @96, slopeLow @104, slopeHigh @108.
//   ACES 1.1 ssts (TsParams): Min (x, y, slope) @112, Mid @124, Max @136,
//     coefsLow[6] @148, coefsHigh[6] @172.
// Both are quadratic B-splines in log10 space with linear extensions past the
// end points; c9 has 7 segments per side, the SSTS has 3.
float OdtToneScale(float x, bool use_ssts, SlotBuffer params) {
  float2 min_point, max_point, slopes;
  float mid_x, segments;
  uint coefs_low, coefs_high;
  if (use_ssts) {
    float3 min_pt = params.Float3(112);
    float3 max_pt = params.Float3(136);
    min_point = min_pt.xy, max_point = max_pt.xy, slopes = float2(min_pt.z, max_pt.z);
    mid_x = params.Float(124);
    segments = 3.f, coefs_low = 148, coefs_high = 172;
  } else {
    min_point = params.Float2(80);
    max_point = params.Float2(96);
    slopes = params.Float2(104);
    mid_x = params.Float(88);
    segments = 7.f, coefs_low = 0, coefs_high = 40;
  }

  float log_min_x = log10(min_point.x);
  float log_mid_x = log10(mid_x);
  float log_max_x = log10(max_point.x);

  float log_x = AcesLog10(x);
  float log_y;
  if (log_x <= log_min_x) {
    log_y = slopes.x * log_x + (log10(min_point.y) - slopes.x * log_min_x);
  } else if (log_x < log_max_x) {
    bool low = log_x < log_mid_x;
    float knot_coord = low ? segments * (log_x - log_min_x) / (log_mid_x - log_min_x)
                           : segments * (log_x - log_mid_x) / (log_max_x - log_mid_x);
    int j = int(knot_coord);
    float t = knot_coord - j;
    float3 cf = params.Float3((low ? coefs_low : coefs_high) + j * 4);
    log_y = dot(float3(t * t, t, 1.f), mul(renodx::tonemap::aces::M, cf));
  } else {
    log_y = slopes.y * log_x + (log10(max_point.y) - slopes.y * log_max_x);
  }
  return pow(10.f, log_y);
}

// ACES RRT and ODT tone scale with the game's glow, red modifier, luminance
// mode and chroma boost. AP0 in, AP1 nits out. `chroma_nits_scale` converts the
// tone scale's nits to the nits the chroma boost works in.
float3 ApplyToneMap(float3 aces, bool use_ssts, float chroma_nits_scale, SlotBuffer params) {
  // ACES 1.0 RRT constants.
  static const float RRT_GLOW_GAIN = 0.05f;
  static const float RRT_GLOW_MID = 0.08f;
  static const float RRT_RED_SCALE = 0.82f;
  static const float RRT_RED_PIVOT = 0.03f;
  static const float RRT_RED_HUE = 0.f;
  static const float RRT_RED_WIDTH = 135.f;

  // --- ACES 1.0 RRT: glow, red modifier, AP1, RRT saturation ---
  // The game scales the glow and red modifier (1 = ACES).
  float saturation = renodx::tonemap::aces::Rgb2Saturation(aces);
  float glow_gain = RRT_GLOW_GAIN * renodx::tonemap::aces::SigmoidShaper((saturation - 0.4f) / 0.2f);
  float glow = renodx::tonemap::aces::GlowFwd(renodx::tonemap::aces::Rgb2Yc(aces), glow_gain, RRT_GLOW_MID);
  aces *= 1.f + glow * params.Float(PARAM_GLOW);

  float hue = renodx::tonemap::aces::CenterHue(renodx::tonemap::aces::Rgb2Hue(aces), RRT_RED_HUE);
  float hue_weight = CubicBasisShaper(hue, RRT_RED_WIDTH);
  aces.r += hue_weight * saturation * (RRT_RED_PIVOT - aces.r) * (1.f - RRT_RED_SCALE) * params.Float(PARAM_RED_MODIFIER);
  aces = max(aces, 0.f);

  float3 rgb = clamp(mul(renodx::color::AP0_TO_AP1_MAT, aces), 0.f, HALF_MAX);
  rgb = mul(renodx::tonemap::aces::RRT_SAT_MAT, rgb);

  // ACES 1.0 applies the RRT tone scale here; ACES 1.1 leaves it to the SSTS.
  if (!use_ssts) {
    rgb = float3(SegmentedSplineC5Fwd(rgb.r), SegmentedSplineC5Fwd(rgb.g), SegmentedSplineC5Fwd(rgb.b));
  }
  // RRT output (OCES) is AP0; the ODT converts it back to AP1.
  rgb = mul(renodx::color::AP0_TO_AP1_MAT, mul(renodx::color::AP1_TO_AP0_MAT, rgb));

  // --- ODT tone scale, per channel or blended toward a luminance tone scale ---
  float3 tonemapped = float3(
      OdtToneScale(rgb.r, use_ssts, params),
      OdtToneScale(rgb.g, use_ssts, params),
      OdtToneScale(rgb.b, use_ssts, params));

  if (params.Uint(PARAM_USE_LUMINANCE_MODE) != 0) {
    float y = renodx::color::y::from::AP1(rgb);
    float3 luminance_scaled = rgb * (OdtToneScale(y, use_ssts, params) / y);
    tonemapped = lerp(tonemapped, luminance_scaled, params.Float(PARAM_LUMINANCE_BLEND));
    tonemapped = max(params.Float(PARAM_OUTPUT_BLACK), tonemapped);
  }

  // --- Chroma boost in ICtCp (BT.2020, PQ), masked by luminance and chroma ---
  float chroma_boost = params.Float(PARAM_CHROMA_BOOST);
  if (!(chroma_boost <= 0.f)) {
    float2 chroma_range = params.Float2(PARAM_CHROMA_RANGE);
    float2 shadow_range = params.Float2(PARAM_SHADOW_RANGE);
    float2 highlight_range = params.Float2(PARAM_HIGHLIGHT_RANGE);
    float reference_nits = params.Float(PARAM_REFERENCE_NITS);

    float3 lms = max(0.f, mul(BT2020_TO_ICTCP_LMS_MAT, mul(renodx::color::AP1_TO_BT2020_MAT, tonemapped)) * chroma_nits_scale);
    float3 ictcp = mul(PQ_LMS_TO_ICTCP_MAT, renodx::color::pq::Encode(lms, 1.f));

    float log_y = log2(max(1e-8f, renodx::color::y::from::AP1(tonemapped)) / reference_nits);
    float luminance_mask = smoothstep(shadow_range.x, shadow_range.y, log_y)
                           * (1.f - smoothstep(highlight_range.x, highlight_range.y, log_y));

    float intensity_floor = params.Float(PARAM_INTENSITY_FLOOR)
                            * renodx::color::pq::Encode(max(reference_nits * chroma_nits_scale, 0.f), 1.f);
    float chroma = length(ictcp.yz) / max(max(ictcp.x, intensity_floor), 1e-4f);
    float chroma_mask = 1.f - smoothstep(chroma_range.x, chroma_range.y, chroma);

    ictcp.yz *= 1.f + chroma_boost * luminance_mask * chroma_mask;

    float3 pq_lms = saturate(mul(ICTCP_TO_PQ_LMS_MAT, ictcp));
    tonemapped = mul(renodx::color::BT2020_TO_AP1_MAT, mul(ICTCP_LMS_TO_BT2020_MAT, renodx::color::pq::Decode(pq_lms, 1.f)))
                 / chroma_nits_scale;
  }

  return tonemapped;
}

// The ACES ODT steps after the tone scale, with the game's values: dark -> dim
// surround (a power on Y in xyY), then the ODT desaturation around AP1 luminance.
float3 ApplyOdtSurroundAndSaturation(float3 rgb, SlotBuffer params) {
  if (params.Uint(PARAM_USE_DIM_SURROUND) != 0) {
    float3 xy_y = renodx::tonemap::aces::XYZToXyY(mul(renodx::color::AP1_TO_XYZ_MAT, rgb));
    xy_y.z = pow(max(0.f, xy_y.z), params.Float(PARAM_SURROUND_GAMMA));
    rgb = mul(renodx::color::XYZ_TO_AP1_MAT, renodx::tonemap::aces::XyYToXYZ(xy_y));
  }
  return lerp(renodx::color::y::from::AP1(rgb).xxx, rgb, params.Float(PARAM_ODT_SATURATION));
}

// The tone map as the calibration menu shader and the AP1 LUT builders run it:
// linear AP1 nits, times the output scale, for the output pass.
float3 ToneMapToAp1(float3 aces, SlotBuffer params) {
  float3 tonemapped = ApplyToneMap(aces, params.Uint(PARAM_USE_SSTS) != 0, 1.f, params);
  return ApplyOdtSurroundAndSaturation(tonemapped * params.Float(PARAM_OUTPUT_SCALE), params);
}

#endif  // SRC_GAMES_GTA6_TONEMAP_TONEMAP_HLSLI_
