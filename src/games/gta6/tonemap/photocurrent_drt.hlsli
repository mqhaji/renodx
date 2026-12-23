#ifndef PHOTOCURRENT_DRT_HLSLI_
#define PHOTOCURRENT_DRT_HLSLI_

/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH
#define PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH 1.f
#endif

// Helmholtz-Kohlrausch luminance compensation when Stage 2 compresses OOG
// saturation (0 = constant Yf, 1 = full H-K).
#ifndef PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH
#define PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH 1.f
#endif

// PhotocurrentDRT: Standalone display rendering transform in D65-normalized
// CIE CAM16 M16 cones. Zero external includes; diffuse-white-relative I/O.
//
// Pipeline:
//   1. Per-cone tone scale & artistic grading in M16 (Li et al. 2017,
//      https://doi.org/10.1002/col.22131): engineered C-infinity Unified
//      Log-Normal contrast, highlights, shadows, deep-shadow flare, highlight
//      shoulder, and stops-native blowout anchored at anchor_in -> anchor_out
//      (https://www.desmos.com/calculator/ovt6nff5au), with zero cross-anchor
//      bleed and emergent Bezold-Brucke hue shifts.
//   2. Gamut compression: Stockman-Sharpe 2-deg V*(lambda) Yf-preserving
//      compression (Stockman & Sharpe 2000, https://doi.org/10.1016/S0042-6989(00)00021-3;
//      Sharpe et al. 2005, https://doi.org/10.1167/5.11.3) along M16^(1/3)
//      opponent rays (Abney hue compensation; cf. Mizokami et al. 2006,
//      https://doi.org/10.1167/6.9.12) into an arbitrary D65 target gamut
//      [0, peak]^3 using a q = 32 hull and thresholdless p = 16 / 8 roll-off.
//   3. Helmholtz-Kohlrausch luminance compensation: zero-trig Dim-surround
//      CAM16-HK lightness preservation (Hellwig, Stolitzka & Fairchild 2022,
//      https://doi.org/10.1002/col.22793), headroom-capped to peak.
//
// Contract: inputs and parameters are trusted finite values; adaptation is
// static (no spatial/temporal adaptation). Entry points: ApplyBT709,
// ApplyBT2020, ApplyAP1 (overloaded for both Config and PreparedConfig).
namespace photocurrent_drt {

// ---------------------------------------------------------------------------
// 1. Public color constants and target gamuts
// ---------------------------------------------------------------------------

// CIE CAM16 spectrally sharpened cone matrix M16 and inverse; strictly positive
// on the CIE 1931 spectral locus (Li et al. 2017, https://doi.org/10.1002/col.22131).
static const float3x3 XYZ_TO_M16_MAT = float3x3(
    0.401288f, 0.650173f, -0.051461f,
    -0.250268f, 1.204414f, 0.045854f,
    -0.002079f, 0.048952f, 0.953127f);
static const float3x3 M16_TO_XYZ_MAT = float3x3(
    1.8620679379f, -1.0112545490f, 0.1491867602f,
    0.3875265419f, 0.6214474440f, -0.0089739840f,
    -0.0158414971f, -0.0341229327f, 1.0499644279f);

namespace gamut {

// Built-in D65 target gamut matrices (target RGB -> CIE XYZ).
static const float3x3 BT709 = float3x3(
    0.4123907993f, 0.3575843394f, 0.1804807884f,
    0.2126390059f, 0.7151686788f, 0.0721923154f,
    0.0193308187f, 0.1191947798f, 0.9505321522f);
static const float3x3 DCI_P3 = float3x3(
    0.4865709486f, 0.2656676932f, 0.1982172852f,
    0.2289745641f, 0.6917385218f, 0.0792869141f,
    0.0000000000f, 0.0451133819f, 1.0439443689f);
static const float3x3 BT2020 = float3x3(
    0.6369580483f, 0.1446169036f, 0.1688809752f,
    0.2627002120f, 0.6779980715f, 0.0593017165f,
    0.0000000000f, 0.0280726930f, 1.0609850577f);

}  // namespace gamut

static const float3x3 BT709_TO_M16_MAT = mul(XYZ_TO_M16_MAT, gamut::BT709);
static const float3 WHITE_M16 = mul(BT709_TO_M16_MAT, 1.f.xxx);

namespace internal {

// ---------------------------------------------------------------------------
// 2. Internal matrices, luminance weights, and math helpers
// ---------------------------------------------------------------------------

static const float3x3 XYZ_TO_BT709_MAT = float3x3(
    3.2409699419f, -1.5373831776f, -0.4986107603f,
    -0.9692436363f, 1.8759675015f, 0.0415550574f,
    0.0556300797f, -0.2039769589f, 1.0569715142f);
static const float3x3 XYZ_TO_BT2020_MAT = float3x3(
    1.7166511880f, -0.3556707838f, -0.2533662814f,
    -0.6666843518f, 1.6164812366f, 0.0157685458f,
    0.0176398574f, -0.0427706133f, 0.9421031212f);
static const float3x3 AP1_TO_XYZ_MAT = float3x3(
    0.6624541811f, 0.1340042065f, 0.1561876870f,
    0.2722287168f, 0.6740817658f, 0.0536895174f,
    -0.0055746495f, 0.0040607335f, 1.0103391003f);
static const float3x3 XYZ_TO_AP1_MAT = float3x3(
    1.6410233797f, -0.3248032942f, -0.2364246952f,
    -0.6636628587f, 1.6153315917f, 0.0167563477f,
    0.0117218943f, -0.0082844420f, 0.9883948585f);
static const float3x3 D65_TO_D60_MAT = float3x3(
    1.01303493f, 0.00610525766f, -0.0149709433f,
    0.00769822997f, 0.998163342f, -0.00503203831f,
    -0.00284131732f, 0.00468515651f, 0.924506127f);
static const float3x3 D60_TO_D65_MAT = float3x3(
    0.987223982f, -0.00611322838f, 0.0159532874f,
    -0.00759837171f, 1.00186145f, 0.00533003592f,
    0.00307257706f, -0.00509596150f, 1.08168065f);

// Stockman-Sharpe 2-deg LMS fit and photopic luminance V*(lambda) weights
// (Stockman & Sharpe 2000, https://doi.org/10.1016/S0042-6989(00)00021-3;
//  Sharpe et al. 2005, https://doi.org/10.1167/5.11.3).
static const float3x3 XYZ_TO_STOCKMAN_LMS_MAT = float3x3(
    0.2670502842655792f, 0.8471990148492798f, -0.03470416612462053f,
    -0.38706882411220156f, 1.165429935890458f, 0.10302286696614202f,
    0.026727793989083093f, -0.02729131667566509f, 0.5333267257603284f);
static const float3 STOCKMAN_LMS_TO_YF = float3(0.68990272f, 0.34832189f, 0.f);

static const float3 D65_XYZ = mul(gamut::BT709, 1.f.xxx);
static const float3x3 XYZ_TO_M16_D65_MAT = float3x3(
    XYZ_TO_M16_MAT[0] / WHITE_M16.x,
    XYZ_TO_M16_MAT[1] / WHITE_M16.y,
    XYZ_TO_M16_MAT[2] / WHITE_M16.z);
static const float3x3 M16_D65_TO_XYZ_MAT = float3x3(
    M16_TO_XYZ_MAT[0] * WHITE_M16,
    M16_TO_XYZ_MAT[1] * WHITE_M16,
    M16_TO_XYZ_MAT[2] * WHITE_M16);
static const float3x3 BT709_TO_M16_D65_MAT = mul(XYZ_TO_M16_D65_MAT, gamut::BT709);
static const float3x3 BT2020_TO_M16_D65_MAT = mul(XYZ_TO_M16_D65_MAT, gamut::BT2020);
static const float3x3 AP1_TO_M16_D65_MAT = mul(XYZ_TO_M16_D65_MAT, mul(D60_TO_D65_MAT, AP1_TO_XYZ_MAT));
static const float3x3 XYZ_D65_TO_AP1_MAT = mul(XYZ_TO_AP1_MAT, D65_TO_D60_MAT);

// Stockman-Sharpe 2-deg V*(lambda) luminance weights in D65-normalized M16
// (strictly positive on all three cones, unlike CIE 1931 Y in M16).
static const float3 RAW_YF_WEIGHTS = mul(mul(STOCKMAN_LMS_TO_YF, XYZ_TO_STOCKMAN_LMS_MAT), M16_TO_XYZ_MAT) * WHITE_M16;
static const float3 YF_AXIS_WEIGHTS = RAW_YF_WEIGHTS / (RAW_YF_WEIGHTS.x + RAW_YF_WEIGHTS.y + RAW_YF_WEIGHTS.z);
static const float FLOAT_MIN_NORMAL = 1.17549435e-38f;

float Min3(float3 v) {
  return min(v.x, min(v.y, v.z));
}

float Max3(float3 v) {
  return max(v.x, max(v.y, v.z));
}

float3 Select3(bool3 condition, float3 true_value, float3 false_value) {
#if __SHADER_TARGET_MAJOR >= 6 || defined(VULKAN)
  return select(condition, true_value, false_value);
#else
  return condition ? true_value : false_value;
#endif
}

float3x3 Invert3x3(float3x3 m) {
  float a = m[0][0], b = m[0][1], c = m[0][2];
  float d = m[1][0], e = m[1][1], f = m[1][2];
  float g = m[2][0], h = m[2][1], i = m[2][2];

  float A = e * i - f * h;
  float B = -(d * i - f * g);
  float C = d * h - e * g;
  float D = -(b * i - c * h);
  float E = a * i - c * g;
  float F = -(a * h - b * g);
  float G = b * f - c * e;
  float H = -(a * f - c * d);
  float I = a * e - b * d;

  float det = a * A + b * B + c * C;
  float inv_det = (det != 0.f) ? rcp(det) : 0.f;
  return float3x3(
             A, D, G,
             B, E, H,
             C, F, I)
         * inv_det;
}

// 5-coeff rational logistic fit for Phi(sqrt(2) * x) (max error 1.44e-6);
// uses 0.5 * tanh(a) + 0.5 = 1 / (1 + exp2(-2 * log2(e) * a)) with x clamped
// to [-5.5, 5.5] where Phi is saturated in float32.
float3 NormalCdfFromScaled(float3 x) {
  x = clamp(x, -5.5f, 5.5f);
  float3 x2 = x * x;
  float3 neg_two_arg = x * mad(x2, mad(x2, -0.105329145f, -1.149050335f), -3.255839544f)
                       * rcp(mad(x2, mad(x2, 0.0084701f, 0.261925f), 1.f));
  return rcp(1.f + exp2(neg_two_arg));
}

// Integral of the log-normal CDF parameterized by mean = pivot * exp(0.5 * sigma^2),
// log2_scale = ln(2) / (sqrt(2) * sigma), and half_sigma = 0.5 * sigma / sqrt(2).
static const float LN2_INV_SQRT2 = 0.4901290717f;   // ln(2) / sqrt(2)
static const float HALF_INV_SQRT2 = 0.3535533906f;  // 0.5 / sqrt(2)
static const float GRADE_PIVOT_STOPS = 2.5f;
static const float GRADE_SIGMA = 0.65f;
static const float GRADE_MEAN_SCALE = 1.2352215661f;  // exp(0.5 * GRADE_SIGMA^2)
static const float GRADE_MEAN_STOPS = GRADE_PIVOT_STOPS * GRADE_MEAN_SCALE;
static const float GRADE_INV_MEAN_STOPS = 1.f / GRADE_MEAN_STOPS;
static const float GRADE_LOG2_SCALE = LN2_INV_SQRT2 / GRADE_SIGMA;
static const float GRADE_HALF_SIGMA = HALF_INV_SQRT2 * GRADE_SIGMA;

float3 LogNormalRampFromMean(float3 t, float inv_mean, float mean, float log2_scale, float half_sigma) {
  const bool3 pos = t > 0.f;
  float3 safe_t = Select3(pos, t, 1.f.xxx);
  float3 mid = log2(safe_t * inv_mean) * log2_scale;
  float3 value = safe_t * NormalCdfFromScaled(mid + half_sigma)
                 - mean * NormalCdfFromScaled(mid - half_sigma);
  return Select3(pos, value, 0.f.xxx);
}

// Engineered log-normal survival shoulder mapping [0, clip_stops] -> [0, peak_stops]
// (compresses when clip_stops > peak_stops, stretches when below), flat above.
float3 ApplyHighlightShoulder(float3 stops, float peak_stops, float clip_stops,
                              float mean, float inv_mean, float log2_scale, float half_sigma, float k) {
  float3 result = stops;
  [branch]
  if (any(stops > 0.f)) {
    float3 pos_stops = max(stops, 0.f);
    float3 rolled = pos_stops - k * LogNormalRampFromMean(pos_stops, inv_mean, mean, log2_scale, half_sigma);
    float3 shoulder = Select3(stops >= clip_stops, peak_stops.xxx, rolled);
    result = Select3(stops > 0.f, shoulder, stops);
  }
  return result;
}

// Hellwig, Stolitzka & Fairchild (2022) CAM16-HK (https://doi.org/10.1002/col.22793),
// Dim surround: c = 0.59, N_c = 0.9, Y_b = 20, L_A = 40.6 cd/m^2 (20% of 203 nits).
static const float HK_FL = 0.5877130887f;
static const float HK_NBB = 1.0003040046f;
static const float HK_CZ = 1.1370560213f;
static const float HK_INV_AW = 0.0286107000f;
static const float HK_C_SCALE = 38.7531932114f;

// Evaluates J_HK = J + f(h) * C^0.587 on unit-Yf D65-normalized M16 cones using
// Chebyshev harmonics for cos/sin(k * h) (zero trig instructions).
float EvalHellwig2022JHK(float3 m16_unit, float y_rel, out float lightness_j, out float hk_add) {
  float3 p = pow(max((HK_FL * y_rel) * m16_unit, 0.f), 0.42f);
  float3 ra = (400.f * p) * rcp(p + 27.13f) + 0.1f;
  float a = ra.x - (12.f / 11.f) * ra.y + (1.f / 11.f) * ra.z;
  float b = (1.f / 9.f) * (ra.x + ra.y - 2.f * ra.z);
  float r2 = mad(a, a, b * b);
  float ach = max((2.f * ra.x + ra.y + 0.05f * ra.z - 0.305f) * HK_NBB, 1e-6f);
  lightness_j = 100.f * pow(ach * HK_INV_AW, HK_CZ);
  hk_add = 0.f;
  if (r2 > 1e-24f) {
    float inv_r = rsqrt(r2);
    float r = r2 * inv_r;
    float c1 = a * inv_r;
    float s1 = b * inv_r;
    float c2 = mad(2.f * c1, c1, -1.f);
    float s2 = 2.f * s1 * c1;
    float c3 = c1 * mad(2.f, c2, -1.f);
    float s3 = s1 * mad(2.f, c2, 1.f);
    float c4 = mad(2.f * c2, c2, -1.f);
    float s4 = 2.f * s2 * c2;
    float fh = 0.792f - 0.160f * c1 + 0.132f * c2 - 0.405f * s1 + 0.080f * s2;
    float et = 1.f
               - 0.0582f * c1 - 0.0258f * c2 - 0.1347f * c3 + 0.0289f * c4
               - 0.1475f * s1 - 0.0308f * s2 + 0.0385f * s3 + 0.0096f * s4;
    float chroma = max((HK_C_SCALE * et) * r, 0.f);
    hk_add = fh * pow(chroma, 0.587f);
  }
  return lightness_j + hk_add;
}

// Helmholtz-Kohlrausch luminance ratio Y_comp / Y_final solving
// J_HK(k * m16_final) == J_HK(m16_orig) via 1-step local-exponent inversion.
float ComputeHKLuminanceRatio(float3 v_orig, float3 v_final, float inv_denom_final, float y_rel) {
  float3 ps_orig = v_orig * v_orig * v_orig;
  float3 m16_orig_unit = ps_orig * rcp(max(dot(YF_AXIS_WEIGHTS, ps_orig), 1e-12f));
  float3 m16_final_unit = (v_final * v_final * v_final) * inv_denom_final;
  float j_orig, hk_orig;
  float jhk_orig = EvalHellwig2022JHK(m16_orig_unit, y_rel, j_orig, hk_orig);
  float j_final, hk_final;
  float jhk_final = EvalHellwig2022JHK(m16_final_unit, y_rel, j_final, hk_final);
  float ratio = 1.f;
  if (jhk_orig > jhk_final) {
    float p_mid = pow(max(HK_FL * y_rel, 0.f), 0.42f);
    float slope_mm = (0.42f * 27.13f) * rcp(p_mid + 27.13f);
    float inv_jhk_final = rcp(max(jhk_final, 1e-6f));
    float eff_exp = max(slope_mm * (HK_CZ * j_final + 0.587f * hk_final) * inv_jhk_final, 0.15f);
    ratio = pow(max(jhk_orig * inv_jhk_final, 1.f), rcp(eff_exp));
  }
  return ratio;
}

}  // namespace internal

static const float3x3 M16_TO_BT709_MAT = mul(internal::XYZ_TO_BT709_MAT, M16_TO_XYZ_MAT);

namespace gamut {

// Builds a D65-balanced target-RGB-to-XYZ matrix from CIE 1931 xy primaries.
float3x3 FromPrimaries(float2 red_xy, float2 green_xy, float2 blue_xy) {
  float3x3 primaries = float3x3(
      red_xy.x / red_xy.y, green_xy.x / green_xy.y, blue_xy.x / blue_xy.y,
      1.f, 1.f, 1.f,
      (1.f - red_xy.x - red_xy.y) / red_xy.y,
      (1.f - green_xy.x - green_xy.y) / green_xy.y,
      (1.f - blue_xy.x - blue_xy.y) / blue_xy.y);
  float3 scale = mul(internal::Invert3x3(primaries), internal::D65_XYZ);
  return float3x3(
      primaries[0] * scale,
      primaries[1] * scale,
      primaries[2] * scale);
}

}  // namespace gamut

// ---------------------------------------------------------------------------
// 3. Configuration and precomputation
// ---------------------------------------------------------------------------

// Callers must enforce valid parameter ranges:
//   peak > anchor_out > 0, anchor_in > 0, white_clip > anchor_in, exposure > 0,
//   contrast > 0, highlights > 0, shadows > 0 (higher = brighter),
//   flare in [0, 1.5], highlight_rolloff in [0.2, 1.0],
//   saturation >= 0, blowout in [0, 1].
struct Config {
  float peak;
  float anchor_in;
  float anchor_out;
  float exposure;
  float contrast;
  float highlights;
  float shadows;
  float flare;
  float highlight_rolloff;
  float white_clip;
  float saturation;
  float blowout;
  float3x3 gamut_to_xyz;  // D65 target RGB -> CIE XYZ (use gamut::* or gamut::FromPrimaries)
};

Config CreateConfig(float peak = 1000.f / 203.f) {
  Config config;
  config.peak = peak;
  config.anchor_in = 0.18f;
  config.anchor_out = 0.18f;
  config.exposure = 1.f;
  config.contrast = 1.f;
  config.highlights = 1.f;
  config.shadows = 1.f;
  config.flare = 0.f;
  config.highlight_rolloff = 0.58f;
  config.white_clip = 100.f;
  config.saturation = 1.f;
  config.blowout = 0.f;
  config.gamut_to_xyz = gamut::BT2020;
  return config;
}

// Precomputed uniform constants and matrices for per-pixel / LUT evaluation.
struct PreparedConfig {
  float peak;
  float anchor_out;
  float exposure_over_anchor_in;
  float anchor_over_peak;
  float contrast;
  float highlight_delta;
  float shadow_delta;
  float flare;
  float flare_mean;
  float flare_inv_mean;
  float peak_stops;
  float clip_stops;
  float shoulder_mean;
  float shoulder_inv_mean;
  float shoulder_log2_scale;
  float shoulder_half_sigma;
  float shoulder_k;
  float blowout;
  float blowout_peak_stops;
  float blowout_mean;
  float blowout_inv_mean;
  float blowout_k;
  float saturation;
  float3x3 gamut_to_xyz;
  float3x3 m16_d65_to_target;
};

PreparedConfig PrepareConfig(Config config, float3x3 m16_d65_to_target) {
  PreparedConfig prepared;
  prepared.peak = config.peak;
  prepared.anchor_out = config.anchor_out;
  prepared.exposure_over_anchor_in = config.exposure / config.anchor_in;
  prepared.anchor_over_peak = config.anchor_out / config.peak;

  float c = config.contrast;
  float c_h = c * config.highlights;
  float c_s = c * rcp(config.shadows);
  prepared.contrast = c;
  prepared.highlight_delta = c_h - c;
  prepared.shadow_delta = c - c_s;

  prepared.flare = config.flare;
  prepared.flare_mean = (config.flare > 0.f) ? (3.f - 2.f * log2(config.flare)) * internal::GRADE_MEAN_SCALE : 1.f;
  prepared.flare_inv_mean = rcp(prepared.flare_mean);

  prepared.peak_stops = log2(config.peak / config.anchor_out);
  float clip_in_stops = log2(config.white_clip / config.anchor_in);
  float clip_stops = c * clip_in_stops;
  if (prepared.highlight_delta != 0.f) {
    clip_stops += prepared.highlight_delta
                  * internal::LogNormalRampFromMean(
                        clip_in_stops.xxx, internal::GRADE_INV_MEAN_STOPS, internal::GRADE_MEAN_STOPS,
                        internal::GRADE_LOG2_SCALE, internal::GRADE_HALF_SIGMA)
                        .x;
  }
  prepared.clip_stops = clip_stops;

  prepared.shoulder_log2_scale = internal::LN2_INV_SQRT2 * rcp(config.highlight_rolloff);
  prepared.shoulder_half_sigma = internal::HALF_INV_SQRT2 * config.highlight_rolloff;
  prepared.shoulder_mean = min(clip_stops, prepared.peak_stops);
  prepared.shoulder_inv_mean = rcp(prepared.shoulder_mean);
  prepared.shoulder_k = (clip_stops - prepared.peak_stops)
                        * rcp(internal::LogNormalRampFromMean(
                                  clip_stops.xxx, prepared.shoulder_inv_mean, prepared.shoulder_mean,
                                  prepared.shoulder_log2_scale, prepared.shoulder_half_sigma)
                                  .x);

  prepared.blowout = config.blowout;
  if (config.blowout > 0.f) {
    prepared.blowout_peak_stops = prepared.peak_stops * lerp(1.f, 0.75f, config.blowout);
    prepared.blowout_mean = min(clip_stops, prepared.blowout_peak_stops);
    prepared.blowout_inv_mean = rcp(prepared.blowout_mean);
    prepared.blowout_k = (clip_stops - prepared.blowout_peak_stops)
                         * rcp(internal::LogNormalRampFromMean(
                                   clip_stops.xxx, prepared.blowout_inv_mean, prepared.blowout_mean,
                                   prepared.shoulder_log2_scale, prepared.shoulder_half_sigma)
                                   .x);
  } else {
    prepared.blowout_peak_stops = prepared.peak_stops;
    prepared.blowout_mean = prepared.shoulder_mean;
    prepared.blowout_inv_mean = prepared.shoulder_inv_mean;
    prepared.blowout_k = prepared.shoulder_k;
  }

  prepared.saturation = config.saturation;
  prepared.gamut_to_xyz = config.gamut_to_xyz;
  prepared.m16_d65_to_target = m16_d65_to_target;
  return prepared;
}

PreparedConfig PrepareConfig(Config config) {
  return PrepareConfig(config, mul(internal::Invert3x3(config.gamut_to_xyz), internal::M16_D65_TO_XYZ_MAT));
}

// ---------------------------------------------------------------------------
// 4. Core transform and entry points
// ---------------------------------------------------------------------------

namespace internal {

// Core transform operating on non-negative D65-normalized M16 cones; returns D65 CIE XYZ.
float3 ApplyCore(float3 m16_in, PreparedConfig config) {
  // 1. Per-cone M16 artistic grading and highlight shoulder (emergent Bezold-Brucke).
  if (all(m16_in == 0.f)) return 0.f;

  const bool3 pos = m16_in > 0.f;
  float3 safe_m16 = Select3(pos, m16_in, 1.f.xxx);
  float3 stops = log2(safe_m16);

  float3 graded_stops = config.contrast * stops;
  [branch]
  if ((config.highlight_delta != 0.f && any(stops > 0.f)) || (config.shadow_delta != 0.f && any(stops < 0.f))) {
    float3 grade_ramp = LogNormalRampFromMean(
        abs(stops), GRADE_INV_MEAN_STOPS, GRADE_MEAN_STOPS, GRADE_LOG2_SCALE, GRADE_HALF_SIGMA);
    graded_stops += Select3(stops >= 0.f, config.highlight_delta.xxx, config.shadow_delta.xxx) * grade_ramp;
  }
  [branch]
  if (config.flare > 0.f && any(stops < 0.f)) {
    graded_stops -= LogNormalRampFromMean(
        -stops, config.flare_inv_mean, config.flare_mean, GRADE_LOG2_SCALE, GRADE_HALF_SIGMA);
  }

  float3 out_stops = ApplyHighlightShoulder(
      graded_stops, config.peak_stops, config.clip_stops,
      config.shoulder_mean, config.shoulder_inv_mean,
      config.shoulder_log2_scale, config.shoulder_half_sigma, config.shoulder_k);
  float3 m16_out = Select3(pos, exp2(out_stops), 0.f.xxx);

  float yf_out = dot(YF_AXIS_WEIGHTS, m16_out);
  if (yf_out <= 0.f) return 0.f;
  float axis = yf_out * config.anchor_over_peak;
  if (axis >= 1.f) return config.peak * D65_XYZ;

  float3 m16_chroma = m16_out;
  float yf_chroma = yf_out;
  [branch]
  if (config.blowout > 0.f && any(graded_stops > 0.f)) {
    float3 chroma_stops = ApplyHighlightShoulder(
        graded_stops, config.blowout_peak_stops, config.clip_stops,
        config.blowout_mean, config.blowout_inv_mean,
        config.shoulder_log2_scale, config.shoulder_half_sigma, config.blowout_k);
    m16_chroma = Select3(pos, exp2(chroma_stops), 0.f.xxx);
    yf_chroma = dot(YF_AXIS_WEIGHTS, m16_chroma);
  }

  // Cube-root opponent offset around Yf in M16: d = sat * ((M16 / Yf)^(1/3) - 1).
  float inv_yf_chroma = rcp(max(yf_chroma, FLOAT_MIN_NORMAL));
  float3 cbrt_m16 = Select3(m16_chroma > 0.f, pow(max(m16_chroma * inv_yf_chroma, 0.f), 1.f / 3.f), 0.f.xxx);
  float3 d = config.saturation * (cbrt_m16 - 1.f);
  if (Max3(abs(d)) <= 1e-7f) {
    return (axis * config.peak) * D65_XYZ;
  }

  // 2. Unified 6-face Yf-preserving cube-root gamut compression into target gamut [0, peak]^3.
  // Precomputes cubic coefficients of M * (1 + s * d)^3 - dot(W, (1 + s * d)^3) once so
  // Newton runs without matrix multiplies, decoupling the q = 32 corner-smoothed hull from
  // the asymmetric p = 16 in-gamut / p = 8 out-of-gamut thresholdless roll-off.
  float3 target_rgb = 0.f;
  float final_s = 1.f;
  float inv_denom_final = 1.f;
  bool reconstructed = false;
  if (PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH > 0.f) {
    float hi_weight = axis * rcp(1.f - axis);
    // Keep all cones non-negative: 1 + s * d >= 0.
    float min_d = Min3(d);
    float s_cap = (min_d < -1e-6f) ? min(16.f, -rcp(min_d)) : 16.f;

    float3 d2 = d * d;
    float3 d3 = d2 * d;
    float w1 = 3.f * dot(YF_AXIS_WEIGHTS, d);
    float w2 = 3.f * dot(YF_AXIS_WEIGHTS, d2);
    float w3 = dot(YF_AXIS_WEIGHTS, d3);
    float3 a1 = 3.f * mul(config.m16_d65_to_target, d) - w1;
    float3 a2 = 3.f * mul(config.m16_d65_to_target, d2) - w2;
    float3 a3 = mul(config.m16_d65_to_target, d3) - w3;

    // 2nd-order face-intersection seed along the cube-root opponent ray.
    float3 sc0 = Select3(a1 >= 0.f, hi_weight.xxx, (-1.f).xxx);
    float3 qa = sc0 * a2 - w2;
    float3 qb = sc0 * a1 - w1;
    float3 denom_q = qb + sqrt(max(mad(qb, qb, 4.f * qa), 0.f));
    float3 s_face = Select3(denom_q > 1e-12f, 2.f * rcp(denom_q), s_cap.xxx);
    float s = clamp(Min3(s_face), 1e-6f, s_cap);

    // Safeguarded Newton on sqrt(||face_distance||_32) == 1 and thresholdless
    // asymmetric roll-off (p = 16 in-gamut, p = 8 out-of-gamut; skipped for
    // s >= 5 where compressed_s rounds to 1.0 in float32).
    float compressed_s = 1.f;
    if (s < 5.f) {
      float lo = 0.f;
      float hi = s_cap;
      bool has_hi = false;
      [loop]
      for (int i = 0; i < 3; ++i) {
        float3 q = s * mad(s, mad(s, a3, a2), a1);
        float3 dq = mad(s, mad(s, 3.f * a3, 2.f * a2), a1);
        float den = mad(s, mad(s, mad(s, w3, w2), w1), 1.f);
        float dden = mad(s, mad(s, 3.f * w3, 2.f * w2), w1);
        float inv_den = rcp(den);

        float3 sc = Select3(q >= 0.f, hi_weight.xxx, (-1.f).xxx);
        float3 fd_raw = max(q * sc, 0.f);
        float mx_raw = max(Max3(fd_raw), 1e-12f);
        float3 u = fd_raw * rcp(mx_raw);
        float3 u2 = u * u;
        float3 u4 = u2 * u2;
        float3 u8 = u4 * u4;
        float3 u16 = u8 * u8;
        float sum_p32 = dot(u16, u16);
        float norm_p32 = exp2(0.03125f * log2(sum_p32));
        float dist = (mx_raw * inv_den) * norm_p32;
        float3 d_raw = (dq - (dden * inv_den) * q) * sc;
        float ddist = dot((u16 * u8) * (u4 * u2 * u), d_raw) * (inv_den * norm_p32 * rcp(sum_p32));

        if (abs(dist - 1.f) <= 1e-5f || (s >= s_cap && dist < 1.f)) break;

        float s_cand = s - 2.f * (dist - sqrt(dist)) / max(ddist, 1e-12f);
        if (dist < 1.f) {
          lo = max(lo, s);
          if (ddist > 1e-6f) {
            s = has_hi
                    ? ((s_cand >= lo && s_cand <= hi) ? s_cand : 0.5f * (lo + hi))
                    : min(s_cand, min(s * 2.f, s_cap));
          } else {
            s = has_hi ? 0.5f * (lo + hi) : min(s * 1.5f, s_cap);
          }
        } else {
          hi = min(hi, s);
          has_hi = true;
          s = (ddist > 1e-6f && s_cand >= lo && s_cand <= hi) ? s_cand : 0.5f * (lo + hi);
        }
        s = clamp(s, 1e-6f, s_cap);
      }

      // Overflow- and underflow-safe form of r / (1 + r^16 / (0.5 + r^8))^(1/8) in s = 1 / r.
      compressed_s = s;
      if (s >= 0.02f) {
        float inv_m = rcp(max(s, 1.f));
        float2 t2 = float2(inv_m, s * inv_m);
        t2 *= t2;
        float2 t4 = t2 * t2;
        float2 t8 = t4 * t4;
        float roll_denom = mad(0.5f * t8.y, t8.y, t8.x * t8.y);
        compressed_s = sqrt(sqrt(sqrt(roll_denom * rcp(mad(t8.x, t8.x, roll_denom)))));
      }
    }
    final_s = lerp(1.f, compressed_s, (float)(PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH));

    // Reconstruct target RGB from the precomputed cubic: M * ps / D = 1 + Q / D.
    if (PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH == 1.f || final_s <= s_cap) {
      inv_denom_final = rcp(mad(final_s, mad(final_s, mad(final_s, w3, w2), w1), 1.f));
      float3 q_final = final_s * mad(final_s, mad(final_s, a3, a2), a1);
      target_rgb = (axis * config.peak) * mad(q_final, inv_denom_final, 1.f);
      reconstructed = true;
    }
  }
  if (!reconstructed) {
    float3 v_final = max(1.f + final_s * d, 0.f);
    float3 ps_final = v_final * v_final * v_final;
    inv_denom_final = rcp(dot(YF_AXIS_WEIGHTS, ps_final));
    target_rgb = (axis * config.peak * inv_denom_final) * mul(config.m16_d65_to_target, ps_final);
  }

  // 3. Hellwig et al. (2022) CAM16-HK luminance compensation (headroom-capped to peak).
  if (PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH > 0.f && final_s < 0.9995f) {
    float hk_ratio = ComputeHKLuminanceRatio(
        max(1.f + d, 0.f), max(1.f + final_s * d, 0.f), inv_denom_final, max(yf_out * config.anchor_out, 1e-4f));
    float desired_boost = max(hk_ratio - 1.f, 0.f)
                          * (float)(PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH);
    float headroom = max(config.peak / max(Max3(target_rgb), 1e-12f) - 1.f, 0.f);
    if (desired_boost > 0.f && headroom > 0.f) {
      target_rgb *= 1.f + (desired_boost * headroom) / (desired_boost + headroom);
    }
  }
  return mul(config.gamut_to_xyz, clamp(target_rgb, 0.f, config.peak));
}

}  // namespace internal

float3 ApplyBT709(float3 bt709, PreparedConfig config) {
  float3 m16_in = max(mul(internal::BT709_TO_M16_D65_MAT, bt709 * config.exposure_over_anchor_in), 0.f);
  return mul(internal::XYZ_TO_BT709_MAT, internal::ApplyCore(m16_in, config));
}

float3 ApplyBT2020(float3 bt2020, PreparedConfig config) {
  float3 m16_in = max(mul(internal::BT2020_TO_M16_D65_MAT, bt2020 * config.exposure_over_anchor_in), 0.f);
  return mul(internal::XYZ_TO_BT2020_MAT, internal::ApplyCore(m16_in, config));
}

float3 ApplyAP1(float3 ap1, PreparedConfig config) {
  float3 m16_in = max(mul(internal::AP1_TO_M16_D65_MAT, ap1 * config.exposure_over_anchor_in), 0.f);
  return mul(internal::XYZ_D65_TO_AP1_MAT, internal::ApplyCore(m16_in, config));
}

float3 ApplyBT709(float3 bt709, Config config) {
  return ApplyBT709(bt709, PrepareConfig(config));
}

float3 ApplyBT2020(float3 bt2020, Config config) {
  return ApplyBT2020(bt2020, PrepareConfig(config));
}

float3 ApplyAP1(float3 ap1, Config config) {
  return ApplyAP1(ap1, PrepareConfig(config));
}

}  // namespace photocurrent_drt

#endif  // PHOTOCURRENT_DRT_HLSLI_
