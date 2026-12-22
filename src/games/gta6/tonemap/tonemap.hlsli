#ifndef SRC_GAMES_GTA6_TONEMAP_TONEMAP_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_TONEMAP_HLSLI_

#include "../color.hlsli"
#include "../display.hlsli"
#include "./aces.hlsli"
#include "./photocurrent_drt.hlsli"
#include "./psychov.hlsli"
#include "./vanilla_plus.hlsli"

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
// ApplyOdtToneScale.
static const uint PARAM_DISPLAY = 196;
static const uint PARAM_OUTPUT_BLACK = PARAM_DISPLAY + DISPLAY_BLACK;
static const uint PARAM_OUTPUT_WHITE = PARAM_DISPLAY + DISPLAY_WHITE;
static const uint PARAM_OUTPUT_SCALE = 276;          // HDR: always 1
static const uint PARAM_USE_SSTS = 280;              // 0: ACES 1.0 c5 + c9, else ACES 1.1 SSTS
static const uint PARAM_LUMINANCE_ONLY_BLEND = 284;  // 0: per channel, 1: luminance-only tone scale
static const uint PARAM_SURROUND_GAMMA = 288;        // dark -> dim surround power on Y (ACES 0.9811)
static const uint PARAM_ENCODING = 292;
static const uint PARAM_ODT_SATURATION = 308;  // ACES 0.93
static const uint PARAM_USE_DIM_SURROUND = 312;
static const uint PARAM_USE_LUMINANCE_ONLY = 316;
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
static const uint ODT_C9 = 0;                // ACES 1.0 c9 from the parameters
static const uint ODT_SSTS = 1;              // ACES 1.1 SSTS from the parameters
static const uint ODT_C9_48_NITS = 2;        // the stock 48-nit c9 of the SDR presets
static const uint ODT_VANILLA_PLUS = 3;      // RenoDX: SDR's c9 to Peak Brightness, without the black crush
static const uint ODT_PHOTOCURRENT_DRT = 4;  // RenoDX: PhotocurrentDRT on the scene, shaped after Vanilla+
static const uint ODT_PSYCHOV = 5;           // RenoDX: original PsychoV test37 on the scene, anchored to Vanilla+'s mid grey and slope

// PhotocurrentDRT defaults fitted to Vanilla+.
static const float PHOTOCURRENT_DRT_CONTRAST = vanilla_plus::MID_SLOPE * 0.94f;
static const float PHOTOCURRENT_DRT_SHADOW_BRIGHTNESS = 0.53f;
static const float PHOTOCURRENT_DRT_SHADOW_SOFTNESS = 0.9f;
static const float PHOTOCURRENT_DRT_HIGHLIGHT_DEFINITION = 0.9f;
static const float PHOTOCURRENT_DRT_SHOULDER_STRENGTH = 1.5f;
static const float PHOTOCURRENT_DRT_HIGHLIGHT_INTENSITY = 0.52f;
static const float PHOTOCURRENT_DRT_RRT_SATURATION = 0.96f;

// The tone map's values that depend on the display rather than the grade.
struct ToneMapConfig {
  uint odt;                 // ODT_*
  float black;              // nits at 0 (ACES Y_2_linCV)
  float white;              // nits at 1
  float reference_nits;     // the chroma boost's mid grey
  float chroma_nits_scale;  // converts the tone scale's nits to the nits the chroma boost works in
  bool use_dim_surround;
  vanilla_plus::Curve vanilla_plus_curve;            // ODT_VANILLA_PLUS only
  photocurrent_drt::Config photocurrent_drt_config;  // ODT_PHOTOCURRENT_DRT only
  psychov::Config psychov_config;                    // ODT_PSYCHOV only
};

float ApplyOdtToneScale(float x, ToneMapConfig config, SlotBuffer params) {
  if (config.odt == ODT_C9_48_NITS) return SegmentedSplineC9Fwd48Nits(x, C9_48_NITS_COEFS_HIGH, C9_48_NITS_LOG_MAX_X, C9_48_NITS_SLOPE_HIGH);

  if (config.odt == ODT_VANILLA_PLUS) return vanilla_plus::ApplyToneScale(x, config.vanilla_plus_curve);

  float2 min_point, max_point, slopes;
  float mid_x, segments;
  uint coefs_low, coefs_high;
  if (config.odt == ODT_SSTS) {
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
    bool is_below_mid = log_x < log_mid_x;
    float knot_coord = is_below_mid ? segments * (log_x - log_min_x) / (log_mid_x - log_min_x)
                                    : segments * (log_x - log_mid_x) / (log_max_x - log_mid_x);
    int j = int(knot_coord);
    float t = knot_coord - j;
    float3 cf = params.Float3((is_below_mid ? coefs_low : coefs_high) + j * 4);
    log_y = dot(float3(t * t, t, 1.f), mul(renodx::tonemap::aces::M, cf));
  } else {
    log_y = slopes.y * log_x + (log10(max_point.y) - slopes.y * log_max_x);
  }
  return pow(10.f, log_y);
}

// The game's values, from the tone-map parameters.
ToneMapConfig LoadToneMapConfig(SlotBuffer params, uint odt, float chroma_nits_scale) {
  ToneMapConfig config;
  config.odt = odt;
  config.black = params.Float(PARAM_OUTPUT_BLACK);
  config.white = params.Float(PARAM_OUTPUT_WHITE);
  config.reference_nits = params.Float(PARAM_REFERENCE_NITS);
  config.chroma_nits_scale = chroma_nits_scale;
  config.use_dim_surround = params.Uint(PARAM_USE_DIM_SURROUND) != 0;
  return config;
}

// ACES RRT and ODT tone scale with the game's glow, red modifier, luminance
// mode and chroma boost; PhotocurrentDRT and PsychoV replace the RRT and tone
// scale. AP0 in, AP1 nits out.
float3 ApplyToneMap(float3 aces, ToneMapConfig config, SlotBuffer params) {
  // ACES 1.0 RRT constants.
  static const float RRT_GLOW_GAIN = 0.05f;
  static const float RRT_GLOW_MID = 0.08f;
  static const float RRT_RED_SCALE = 0.82f;
  static const float RRT_RED_PIVOT = 0.03f;
  static const float RRT_RED_HUE = 0.f;
  static const float RRT_RED_WIDTH = 135.f;

  float3 tonemapped;
  if (config.odt == ODT_PHOTOCURRENT_DRT) {
    tonemapped = vanilla_plus::SDR_WHITE * photocurrent_drt::ApplyAP1(mul(renodx::color::AP0_TO_AP1_MAT, aces), config.photocurrent_drt_config);
  } else if (config.odt == ODT_PSYCHOV) {
    static const float3x3 AP0_TO_BT709_MAT = mul(renodx::color::AP1_TO_BT709_MAT, renodx::color::AP0_TO_AP1_MAT);
    float3 bt709 = mul(AP0_TO_BT709_MAT, aces);
    tonemapped = mul(renodx::color::BT709_TO_AP1_MAT, vanilla_plus::SDR_WHITE * psychov::ApplyToneMap(bt709, config.psychov_config));
  } else {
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

    // ACES 1.0 applies the RRT tone scale here; the SSTS and Vanilla+ take its input.
    if (config.odt == ODT_C9 || config.odt == ODT_C9_48_NITS) {
      rgb = float3(SegmentedSplineC5Fwd(rgb.r), SegmentedSplineC5Fwd(rgb.g), SegmentedSplineC5Fwd(rgb.b));
    }
    // RRT output (OCES) is AP0; the ODT converts it back to AP1.
    rgb = mul(renodx::color::AP0_TO_AP1_MAT, mul(renodx::color::AP1_TO_AP0_MAT, rgb));

    // --- ODT tone scale, per channel or blended toward a luminance tone scale ---
    tonemapped = float3(
        ApplyOdtToneScale(rgb.r, config, params),
        ApplyOdtToneScale(rgb.g, config, params),
        ApplyOdtToneScale(rgb.b, config, params));

    if (params.Uint(PARAM_USE_LUMINANCE_ONLY) != 0) {
      float y = renodx::color::y::from::AP1(rgb);
      float3 luminance_scaled = rgb * (ApplyOdtToneScale(y, config, params) / y);
      tonemapped = lerp(tonemapped, luminance_scaled, params.Float(PARAM_LUMINANCE_ONLY_BLEND));
      tonemapped = max(config.black, tonemapped);
    }
  }

  // --- Chroma boost in ICtCp (BT.2020, PQ), masked by luminance and chroma ---
  float chroma_boost = params.Float(PARAM_CHROMA_BOOST);
  if (!(chroma_boost <= 0.f)) {
    float2 chroma_range = params.Float2(PARAM_CHROMA_RANGE);
    float2 shadow_range = params.Float2(PARAM_SHADOW_RANGE);
    float2 highlight_range = params.Float2(PARAM_HIGHLIGHT_RANGE);
    float reference_nits = config.reference_nits;
    float chroma_nits_scale = config.chroma_nits_scale;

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
float3 ApplyOdtSurroundAndSaturation(float3 rgb, ToneMapConfig config, SlotBuffer params) {
  if (config.use_dim_surround) {
    float3 xy_y = renodx::tonemap::aces::XYZToXyY(mul(renodx::color::AP1_TO_XYZ_MAT, rgb));
    xy_y.z = pow(max(0.f, xy_y.z), params.Float(PARAM_SURROUND_GAMMA));
    rgb = mul(renodx::color::XYZ_TO_AP1_MAT, renodx::tonemap::aces::XyYToXYZ(xy_y));
  }
  return lerp(renodx::color::y::from::AP1(rgb).xxx, rgb, params.Float(PARAM_ODT_SATURATION));
}

// The display-referred tone map of the SDR LUT builders: tone scale, then
// black..white -> 0..1 (ACES Y_2_linCV), surround and saturation.
float3 ToneMapToLinearCv(float3 aces, ToneMapConfig config, SlotBuffer params) {
  float3 tonemapped = ApplyToneMap(aces, config, params);
  return ApplyOdtSurroundAndSaturation((tonemapped - config.black) / (config.white - config.black), config, params);
}

// What the TonemapOnly LUT builders and the calibration page write for the
// output pass: linear AP1 nits, times the output scale.
// The other tone mappers run the SDR tone map and write AP1 nits with white at
// Game Brightness: SDR's image, clipped to BT.709 as its display encode does,
// or Vanilla+'s, PhotocurrentDRT's or PsychoV's tone scale.
float3 ToneMapForOutput(float3 aces, SlotBuffer params) {
  if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA) {
    bool use_sdr = RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_SDR;
    bool use_photocurrent_drt = RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_PHOTOCURRENT_DRT;
    bool use_psychov = RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_PSYCHOV;
    ToneMapConfig config;
    config.odt = use_sdr ? ODT_C9_48_NITS : ODT_VANILLA_PLUS;
    config.black = use_sdr ? 0.02f : 0.f;  // Vanilla+'s curve holds its own black
    config.white = 48.f;
    config.reference_nits = 4.8f;
    config.chroma_nits_scale = 100.f / 48.f;  // the 48-nit cinema range read as 100 nits
    config.use_dim_surround = true;
    if (use_photocurrent_drt) {
      config.odt = ODT_PHOTOCURRENT_DRT;
      float surround_gamma = params.Float(PARAM_SURROUND_GAMMA);
      photocurrent_drt::Config drt = photocurrent_drt::CreateConfig();
      drt.anchor_out = pow(vanilla_plus::MID_Y / vanilla_plus::SDR_WHITE, surround_gamma);
      drt.peak = max(RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS, drt.anchor_out + 1e-6f);
      drt.exposure = RENODX_TONE_MAP_EXPOSURE;
      drt.contrast = PHOTOCURRENT_DRT_CONTRAST * surround_gamma * RENODX_TONE_MAP_CONTRAST;
      drt.flare = pow(RENODX_TONE_MAP_DEEP_SHADOW, 5.f);
      drt.highlight_contrast = PHOTOCURRENT_DRT_HIGHLIGHT_DEFINITION * RENODX_TONE_MAP_HIGHLIGHT_DEFINITION;
      drt.shadow_contrast = 2.f - (PHOTOCURRENT_DRT_SHADOW_SOFTNESS + RENODX_TONE_MAP_SHADOW_SOFTNESS - 1.f);
      drt.highlights = PHOTOCURRENT_DRT_HIGHLIGHT_INTENSITY + RENODX_TONE_MAP_HIGHLIGHT_INTENSITY - 1.f;
      drt.shadows = PHOTOCURRENT_DRT_SHADOW_BRIGHTNESS + RENODX_TONE_MAP_SHADOW_BRIGHTNESS - 1.f;
      drt.saturation = PHOTOCURRENT_DRT_RRT_SATURATION * params.Float(PARAM_ODT_SATURATION) * RENODX_TONE_MAP_SATURATION;
      drt.blowout = RENODX_TONE_MAP_BLOWOUT;
      drt.shoulder_strength = PHOTOCURRENT_DRT_SHOULDER_STRENGTH;
      float top_graded = photocurrent_drt::ApplyAnchoredTonalGrading(
                             exp2(vanilla_plus::LUT_TOP_STOP).xxx,
                             drt.contrast, drt.flare,
                             drt.highlight_contrast, drt.shadow_contrast,
                             drt.highlights, drt.shadows).x;
      drt.white_clip = max(top_graded * drt.anchor_out, drt.anchor_out + 1e-6f);
      if (RENODX_TONE_MAP_GAMUT_TARGET == TONE_MAP_GAMUT_TARGET_DCI_P3) {
        drt.gamut_to_xyz = photocurrent_drt::GAMUT_DCI_P3;
      } else if (RENODX_TONE_MAP_GAMUT_TARGET == TONE_MAP_GAMUT_TARGET_BT2020 || RENODX_DISPLAY_RED_PRIMARY.y <= 0.f) {
        drt.gamut_to_xyz = photocurrent_drt::GAMUT_BT2020;
      } else {
        drt.gamut_to_xyz = photocurrent_drt::CreateGamutFromPrimaries(
            RENODX_DISPLAY_RED_PRIMARY, RENODX_DISPLAY_GREEN_PRIMARY, RENODX_DISPLAY_BLUE_PRIMARY);
      }
      config.photocurrent_drt_config = drt;
    } else if (use_psychov) {
      config.odt = ODT_PSYCHOV;
      float surround_gamma = params.Float(PARAM_SURROUND_GAMMA);
      psychov::Config pv;
      pv.anchor_in = QUASI_LOG_GREY;
      pv.anchor_out = pow(vanilla_plus::MID_Y / vanilla_plus::SDR_WHITE, surround_gamma);
      pv.peak = max(RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS, pv.anchor_out + 1e-6f);
      pv.exposure = RENODX_TONE_MAP_EXPOSURE;
      pv.highlights = RENODX_TONE_MAP_HIGHLIGHT_INTENSITY;
      pv.shadows = RENODX_TONE_MAP_SHADOW_BRIGHTNESS;
      pv.contrast = RENODX_TONE_MAP_CONTRAST;
      pv.saturation = RENODX_TONE_MAP_SATURATION;
      pv.cone_response_exponent = vanilla_plus::MID_SLOPE * surround_gamma;
      config.psychov_config = pv;
    } else {
      if (RENODX_TONE_MAP_EXPOSURE != 1.f) aces *= RENODX_TONE_MAP_EXPOSURE;
      if (!use_sdr) {
        config.vanilla_plus_curve = vanilla_plus::CreateCurve(RENODX_PEAK_WHITE_NITS, RENODX_DIFFUSE_WHITE_NITS, params.Float(PARAM_SURROUND_GAMMA));
      }
    }
    // PhotocurrentDRT and PsychoV carry the surround and saturation steps themselves.
    float3 linear_cv = use_photocurrent_drt || use_psychov ? ApplyToneMap(aces, config, params) / config.white
                                                           : ToneMapToLinearCv(aces, config, params);
    if (use_sdr) {
      float3 xyz = mul(renodx::color::D60_TO_D65_MAT, mul(renodx::color::AP1_TO_XYZ_MAT, linear_cv));
      float3 bt709 = mul(params.Float3x3(PARAM_DISPLAY + DISPLAY_XYZ_TO_DISPLAY), xyz);
      linear_cv = mul(renodx::color::BT709_TO_AP1_MAT, saturate(bt709));
    }
    return linear_cv * RENODX_DIFFUSE_WHITE_NITS;
  }

  if (RENODX_TONE_MAP_EXPOSURE != 1.f) aces *= RENODX_TONE_MAP_EXPOSURE;
  ToneMapConfig config = LoadToneMapConfig(params, params.Uint(PARAM_USE_SSTS) != 0 ? ODT_SSTS : ODT_C9, 1.f);
  float3 tonemapped = ApplyToneMap(aces, config, params);
  return ApplyOdtSurroundAndSaturation(tonemapped * params.Float(PARAM_OUTPUT_SCALE), config, params);
}

#endif  // SRC_GAMES_GTA6_TONEMAP_TONEMAP_HLSLI_
