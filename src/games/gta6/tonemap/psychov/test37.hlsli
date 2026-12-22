#ifndef RENODX_SHADERS_TONEMAP_PSYCHOV_TEST37_HLSL_
#define RENODX_SHADERS_TONEMAP_PSYCHOV_TEST37_HLSL_

#include "../../../../shaders/color/rgb.hlsl"
#include "./radial37.hlsli"

/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 *
 * Standalone Weighted Opponent observer and radial log-cone output fit.
 * No dependencies on other PsychoV experiments.
 * Input/output: extended linear BT.709 encoding, diffuse-white-relative units.
 * Adaptation chromaticities may differ from BT.709's D65 encoding white.
 * Peak uses the same relative units (e.g. peak_nits / diffuse_white_nits).
 * Adaptation anchors retain Test36's linear BT.709 convention.
 * Their CIE Y gives the adaptation level; output diffuse white has CIE Y=1.
 * Colored outputs use a white-relative target RGB envelope, not a strict
 * physical per-channel peak cap. Callers supply nonnegative measurement
 * weights with at least one positive component, positive LMS anchors and
 * source/target white components, an output level below peak, and positive
 * response and gamut smoothness parameters.
 * Source gamut describes boundary geometry, never transport encoding.
 * Inputs and configuration are trusted, including color finiteness; no
 * runtime validation or NaN/infinity rejection is performed.
 *
 * Fixed observer: Weighted Opponent (Yf default).
 * Default output fit (Mode 7): folded Log 1-Step (C0 SafeQuad) on log-cone ray;
 * fast path (Modes 2, 4..8) supports arbitrary measurement_lms,
 * gamut_axis_mix, and purity_scale != contrast.
 * Explicit legacy modes retain 24-step NeuPow clip (0) / ARSP (1);
 * Mode 3 retains the 48-step radial N2 log-cone search.
 * Input precompression: disabled by default, Unknown source by default.
 * Unknown retains the folded power20 input conditioner; its power is NOT
 * the output gamut_smoothness parameter. Known sources retain their finite
 * Neutwo mapping at full precompression width.
 */

namespace renodx {
namespace tonemap {
namespace psychov {

// PsychoV37: weighted neutral response / radial log-cone fit
// ==========================================================
//
// Signal and model contract
// -------------------------
// The transport is extended linear-light BT.709/D65 RGB, in diffuse-white-
// relative units; peak_value uses the same units. Input and output adaptation
// anchors are expressed in that transport basis, but may be colored. Their
// CIE Y sets the adaptation level. The caller supplies the state; this shader
// does not infer spatial or temporal adaptation from an image.
//
// Test37 retains Test36's Weighted Opponent response. Its default output fit
// is now radial N2; explicit legacy modes retain the Log Path NeuPow fit.
// It is not Test30's Mean-A2 response, PsychoV11's MB hue restoration,
// or CastleCSF's background-relative opponent-contrast model. Test36 retains
// the other paths for comparison. This is an experimental rendering model,
// not a calibrated prediction of perceived hue or visibility.
//
// Selected processing flow
// ------------------------
// extended linear BT.709 -> Stockman/CVRL 2-degree LMS
// -> adaptation-normalized positive-cone input conditioning
// -> optional scalar grading and purity control
// -> weighted neutral response and log-ratio direction
// -> first-exit boundary -> radial N2 -> linear BT.709 transport.
// Explicit legacy modes instead use NeuPow upper excursion and clip / ARSP.
// Unknown source uses a fixed power-20 conditioner; known source gamuts use
// finite Neutwo. Their mean-axis geometry is separate from the measurement
// weights used by the subsequent response.
//
// Receptor basis and adaptation
// -----------------------------
// The XYZ-to-LMS matrix is the repository's fitted Stockman/CVRL 2-degree
// transform and its inverse. This fit is an approximation; it does not recover
// a unique spectrum or observer from RGB. Stockman and Brainard describe
// background-dependent cone gain, including contrast of the form
// delta_L / (L_b + L_0). Test37's q = LMS / anchor_in is a static rendering
// normalization, not the full background-plus-semisaturation contrast model.
// Sources retained from Test17/Test30:
// https://color2.psych.upenn.edu/brainard/papers/Brainard_Stockman_Colorimetry.pdf
// https://color2.psych.upenn.edu/brainard/papers/Stockman_Brainard_ColorVision.pdf
// http://www.cvrl.org/background.htm
//
// Weighted neutral and log-ratio response
// ---------------------------------------
// For raw-LMS measurement c and positive input anchor a, form
//   w_in = c * a / dot(c, a),  q = LMS / a,  A = dot(w_in, q).
// w_in sums to one; q = A + (q - A) has a zero-weighted residual. The
// default c yields equal D65-normalized LMS weights (1/3, 1/3, 1/3). Other
// nonnegative c values are experimental weighted cone sums, not automatically
// luminance or MacLeod-Boynton Yf. Output weights are formed about anchor_out.
// In MB notation Yf = Lw + Mw, l = Lw/Yf and s = Sw/Yf; adding Sw to a
// scalar measurement is not that Yf denominator or an MB hue coordinate.
// Test17 separates the fixed CIE-based cone weights from adaptation and cites:
// http://www.cvrl.org/ciexyzpr.htm
// https://psychtoolbox.org/docs/LMSToMacBoyn
// MacLeod & Boynton 1979, https://doi.org/10.1364/JOSA.69.001183
// The reason Test36 selected this weighted log-ratio direction over other
// response models has not been established by the available source history.
//
// With p = contrast * cone_response_exponent, h = response_compression,
// k = (output_level / peak_value)^h, and n = p*h/(1-k), the finite scalar
// response and its local log sensitivity are
//   U(A) = [k / (k + (1-k)*A^(-n))]^(1/h),
//   g = p/(1-k) * (1-U(A)^h).
// Test37 evaluates these in base-2 log space. It forms o_i = log2(q_i/A), then
// reconstructs u_i = U(A) * 2^(g*s*o_i) / sum(w_out_j*2^(g*s*o_j)),
// where s is the output-fit scale. Thus dot(w_out,u)=U(A) before clipping.
// These are log ratios around a chosen scalar, not CastleCSF ACC channels.
// Naka-Rushton response families motivate saturation research, but this
// anchor- and slope-matched finite curve is a rendering construction; it is
// not asserted to be a fitted physiological response. See Test30's response
// record and Peirce, JOV 2007, https://doi.org/10.1167/7.6.13.
//
// Input and output boundary policies
// ----------------------------------
// Unknown source maps a constant-mean normalized-LMS ray using
// r/(1+r^p)^(1/p), p=20. The folded geometric sum evaluates the remaining
// positive margin without subtracting two nearly equal values. Power 20 and
// the relative cone floor are engineering choices inherited from Test36,
// not physiological constants; scratch/psychov36_weighted_cusp/PRECOMPRESS.md
// records the limited geometric and GPU evidence. Nonpositive mean takes the
// component-clip fallback rather than a mean-preserving ray mapping.
//
// Default output fit (Mode 7) uses folded Log 1-Step (C0 SafeQuad) along the
// log-cone ray with arbitrary measurement_lms (Yf default); Mode 2
// retains the full slope-aware 4-step quadratic-Taylor NeuPow solver with
// stationary-peak guard and shallow-slope Horner polish. Both finish with
// saturate and output white.
// Mode 0 retains the 24-step bisection search; Mode 1 adds ARSP projection.
// Mode 3 instead follows the log-ratio ray at fixed weighted axis using
// radial37::Boundary with a 48-step float32 search (no RGB clip follows it).
//
// A colored output white changes the envelope: target RGB is divided by that
// white before fitting/clipping, then multiplied back by it. Consequently
// peak_value is not a physical per-channel cap for colored whites. This is a
// Test37 experiment, not the fixed D65 target cube in Test30/Test36. Zero
// weights and tiny cones use floating-point sentinels/floors; those safeguards
// are representational choices, not observer or appearance parameters.
//
// Research continuity and limits
// ------------------------------
// Test17 and Test30 retain the broader receptor, adaptation, ON/OFF, pooled
// gain, hue and device-hull literature record. Their references motivate
// research directions; they do not validate this particular weighted scalar,
// input conditioner, output envelope, or transfer of a Yf-derived auto-range
// prior to another measurement. No spatial/temporal adaptation, retinal-unit
// calibration, cone noise, bleaching or psychophysical fit is implemented.
// Useful comparisons include Stockman et al. on adaptation and bleaching
// (https://doi.org/10.1167/6.11.5), Angueyra & Rieke on cone noise
// (https://doi.org/10.1038/nn.3534), and Heeger and Carandini/Heeger on
// pooled normalization (https://doi.org/10.1017/S0952523800009640,
// https://doi.org/10.1038/nrn3136). These are successor research, not stages
// claimed by this shader. Target-volume and natural-image comparisons remain
// necessary before choosing this experiment as an appearance model.
//
static const int PSYCHO37_SOURCE_GAMUT_BT709 = 1;
static const int PSYCHO37_SOURCE_GAMUT_BT2020 = 2;
static const int PSYCHO37_SOURCE_GAMUT_AP1 = 3;
static const int PSYCHO37_SOURCE_GAMUT_AP0 = 4;
static const int PSYCHO37_SOURCE_GAMUT_UNKNOWN = 5;

// Keep the Stockman-CVRL basis paired with its inverse and D65 neutral.
static const float3x3 PSYCHO37_BT709_TO_XYZ = renodx::color::BT709_TO_XYZ_MAT;
static const float3x3 PSYCHO37_XYZ_TO_BT709 = renodx::color::XYZ_TO_BT709_MAT;
static const float3x3 PSYCHO37_XYZ_TO_BT2020 = renodx::color::XYZ_TO_BT2020_MAT;
static const float3x3 PSYCHO37_XYZ_TO_LMS = renodx::color::XYZ_TO_STOCKMAN_SHARP_LMS_MAT;
static const float3x3 PSYCHO37_LMS_TO_XYZ = renodx::color::STOCKMAN_SHARP_LMS_TO_XYZ_MAT;
static const float3x3 PSYCHO37_BT709_TO_LMS = mul(PSYCHO37_XYZ_TO_LMS, PSYCHO37_BT709_TO_XYZ);
static const float3x3 PSYCHO37_LMS_TO_BT709 = mul(PSYCHO37_XYZ_TO_BT709, PSYCHO37_LMS_TO_XYZ);
static const float3x3 PSYCHO37_LMS_TO_BT2020 = mul(PSYCHO37_XYZ_TO_BT2020, PSYCHO37_LMS_TO_XYZ);
static const float3x3 PSYCHO37_BT2020_TO_LMS = mul(PSYCHO37_XYZ_TO_LMS, renodx::color::BT2020_TO_XYZ_MAT);
static const float3 PSYCHO37_WHITE_LMS = mul(PSYCHO37_BT709_TO_LMS, 1.f.xxx);
static const float3x3 PSYCHO37_BT709_TO_LMS_D65 = float3x3(
    PSYCHO37_BT709_TO_LMS[0] / PSYCHO37_WHITE_LMS.x,
    PSYCHO37_BT709_TO_LMS[1] / PSYCHO37_WHITE_LMS.y,
    PSYCHO37_BT709_TO_LMS[2] / PSYCHO37_WHITE_LMS.z);
static const float3x3 PSYCHO37_LMS_D65_TO_BT709 = float3x3(
    PSYCHO37_LMS_TO_BT709[0] * PSYCHO37_WHITE_LMS,
    PSYCHO37_LMS_TO_BT709[1] * PSYCHO37_WHITE_LMS,
    PSYCHO37_LMS_TO_BT709[2] * PSYCHO37_WHITE_LMS);
static const float3x3 PSYCHO37_LMS_D65_TO_BT2020 = float3x3(
    PSYCHO37_LMS_TO_BT2020[0] * PSYCHO37_WHITE_LMS,
    PSYCHO37_LMS_TO_BT2020[1] * PSYCHO37_WHITE_LMS,
    PSYCHO37_LMS_TO_BT2020[2] * PSYCHO37_WHITE_LMS);

// Auto compression (compression == 0) inherits Test22/Test30's static range
// prior. Those versions cite Kunkel & Reinhard's approximately 3.7 log10
// units for their adapted test conditions, and Jiang & Fairchild for other
// stimulus- and display-dependent measurements:
// https://doi.org/10.1145/1836248.1836251
// https://doi.org/10.2352/J.ImagingSci.Technol.2021.65.5.050401
// Centering half this range above adaptation is a model assumption, not a
// measurement of symmetric biological ON/OFF pathways. The minimum h is 1.
static const float PSYCHO37_REFERENCE_SIMULTANEOUS_RANGE_LOG10 = 3.7f;
// Input conditioning and output fitting are independent numerical policies.
static const int PSYCHO37_UNKNOWN_INPUT_POWER = 20;
static const float PSYCHO37_RELATIVE_CONE_FLOOR = 1e-20f;
static const float PSYCHO37_FLOAT_MIN_NORMAL = 1.17549435e-38f;
static const float PSYCHO37_LOG_ZERO_WEIGHT = -3.402823466e+38f;
static const int PSYCHO37_FIT_FINAL_ITERATION = 25;
static const int PSYCHO37_GAMUT_LEGACY_CLIP = 0;
static const int PSYCHO37_GAMUT_LEGACY_ARSP = 1;
static const int PSYCHO37_GAMUT_FAST_CLIP = 2;
static const int PSYCHO37_GAMUT_RADIAL_HYBRID = PSYCHO37_GAMUT_FAST_CLIP;
static const int PSYCHO37_GAMUT_RADIAL_LONG_SEARCH = 3;
static const int PSYCHO37_GAMUT_LINEAR_NEUPOW = 4;
static const int PSYCHO37_GAMUT_LINEAR_SYMMETRIC = 5;
static const int PSYCHO37_GAMUT_LOG_CLOSED_FORM = 6;
static const int PSYCHO37_GAMUT_LOG_ONE_STEP = 7;
static const int PSYCHO37_GAMUT_THRESHOLD_N2 = 8;

float3 psychotm_test37(
    float3 bt709_linear_input,
    float peak_value = 1000.f / 203.f,
    float exposure = 1.f,
    float highlights = 1.f,
    float shadows = 1.f,
    float contrast = 1.f,
    float purity_scale = 1.f,
    float cone_response_exponent = 1.f,
    float3 current_adaptive_state_bt709 = .18f,
    float3 current_background_state_bt709 = .18f,
    float gamut_compression = 1.f,  // Output gamut-fit strength; zero bypasses fitting, not the scalar response.
    int gamut_compression_mode = 1,  // Compression target: 0 = BT.709, nonzero = BT.2020; transport remains linear BT.709.
    float compression = 1.f,  // Scalar response shape h; zero selects automatic h, not an identity response.
    int source_gamut = PSYCHO37_SOURCE_GAMUT_UNKNOWN,
    float gamut_smoothness = 2.f,
    bool lms_precompression = false,
    float3 measurement_lms = renodx::color::STOCKMAN_SHARP_LMS_TO_XFYFZF_MAT[1],
    int gamut_fit_mode = PSYCHO37_GAMUT_LOG_ONE_STEP,
    float gamut_axis_mix = 0.f) {  // Clip/ARSP/fast modes; Mode 3 retains the measurement axis.
  [branch]
  if (gamut_fit_mode == PSYCHO37_GAMUT_FAST_CLIP || gamut_fit_mode >= PSYCHO37_GAMUT_LINEAR_NEUPOW) {
    bool neutral_in = all(current_adaptive_state_bt709 == current_adaptive_state_bt709.x);
    bool neutral_output = all(current_background_state_bt709 == current_background_state_bt709.x);
    float3 white_meas_vec = measurement_lms * PSYCHO37_WHITE_LMS;
    float white_meas_sum = white_meas_vec.x + white_meas_vec.y + white_meas_vec.z;
    float3 neutral_weights = white_meas_vec / white_meas_sum;
    float3 anchor_in = neutral_in
                           ? (current_adaptive_state_bt709.x * PSYCHO37_WHITE_LMS)
                           : mul(PSYCHO37_BT709_TO_LMS, current_adaptive_state_bt709);
    float input_anchor_measurement = neutral_in
                                         ? (current_adaptive_state_bt709.x * white_meas_sum)
                                         : dot(measurement_lms, anchor_in);
    float3 axis_weights = neutral_in
                              ? neutral_weights
                              : (measurement_lms * anchor_in / input_anchor_measurement);
    float3 source_ratio;
    if (!lms_precompression && neutral_in) {
      source_ratio = max(mul(PSYCHO37_BT709_TO_LMS_D65, bt709_linear_input * exposure), 0.f) / current_adaptive_state_bt709.x;
    } else {
      float3 input_lms = mul(PSYCHO37_BT709_TO_LMS, bt709_linear_input * exposure);
      if (lms_precompression) {
        float input_magnitude = max(abs(input_lms.x), max(abs(input_lms.y), abs(input_lms.z)));
        if (input_magnitude == 0.f) return 0.f;
        float3 normalized_lms = (input_lms / input_magnitude) / anchor_in;
        float magnitude = max(abs(normalized_lms.x), max(abs(normalized_lms.y), abs(normalized_lms.z)));
        if (magnitude == 0.f) return 0.f;
        float3 scaled_lms = normalized_lms / magnitude;
        float axis_in = scaled_lms.x + ((scaled_lms.y - scaled_lms.x) + (scaled_lms.z - scaled_lms.x)) / 3.f;
        float minimum = min(scaled_lms.x, min(scaled_lms.y, scaled_lms.z));
        float distance = axis_in - minimum;
        if (source_gamut == PSYCHO37_SOURCE_GAMUT_UNKNOWN && axis_in > 0.f) {
          float norm = max(axis_in, distance);
          float inverse_length = pow(
              pow(axis_in / norm, PSYCHO37_UNKNOWN_INPUT_POWER) + pow(distance / norm, PSYCHO37_UNKNOWN_INPUT_POWER),
              -.05f);
          float mapped_radius = (distance / norm) * inverse_length;
          float radial_scale = (axis_in / norm) * inverse_length;
          float geometric_sum = 1.f;
          [unroll]
          for (int term = 1; term < PSYCHO37_UNKNOWN_INPUT_POWER; ++term) {
            geometric_sum = 1.f + mapped_radius * geometric_sum;
          }
          float deficit = pow(radial_scale, PSYCHO37_UNKNOWN_INPUT_POWER) / geometric_sum;
          scaled_lms = deficit * axis_in + (scaled_lms - minimum) * radial_scale;
          scaled_lms = max(scaled_lms, PSYCHO37_RELATIVE_CONE_FLOOR * max(scaled_lms.x, max(scaled_lms.y, scaled_lms.z)));
          input_lms = ((scaled_lms * anchor_in) * magnitude) * input_magnitude;
        } else if (source_gamut != PSYCHO37_SOURCE_GAMUT_UNKNOWN && axis_in > 0.f && distance > 0.f) {
          float3x3 bt709_to_source = renodx::color::IDENTITY_MAT;
          if (source_gamut == PSYCHO37_SOURCE_GAMUT_BT2020) {
            bt709_to_source = renodx::color::BT709_TO_BT2020_MAT;
          } else if (source_gamut == PSYCHO37_SOURCE_GAMUT_AP1) {
            bt709_to_source = renodx::color::BT709_TO_AP1_MAT;
          } else if (source_gamut == PSYCHO37_SOURCE_GAMUT_AP0) {
            bt709_to_source = renodx::color::BT709_TO_AP0_MAT;
          }
          float3x3 lms_to_source = mul(bt709_to_source, PSYCHO37_LMS_TO_BT709);
          float3 origin = mul(lms_to_source, anchor_in);
          float3 inverse_reach = -mul(lms_to_source, anchor_in * ((scaled_lms - axis_in) / distance)) / origin;
          float inverse_source_radius = max(0.f, max(inverse_reach.x, max(inverse_reach.y, inverse_reach.z)));
          if (inverse_source_radius < 1.f) {
            float norm = max(distance, axis_in);
            float x = distance / norm;
            float h = axis_in / norm;
            float mapped = axis_in * x * rsqrt(h * h + x * x * (1.f - inverse_source_radius * inverse_source_radius));
            float deficit = max(0.f, (axis_in - mapped) / axis_in);
            float3 boundary = (scaled_lms - minimum) * (axis_in / distance);
            scaled_lms = deficit * axis_in + (1.f - deficit) * boundary;
            input_lms = ((scaled_lms * anchor_in) * magnitude) * input_magnitude;
          }
        }
      }
      input_lms = max(input_lms, 0.f);
      source_ratio = input_lms / anchor_in;
    }
    if (highlights != 1.f || shadows != 1.f) {
      float input_measurement = dot(axis_weights, source_ratio) * input_anchor_measurement;
      float graded_measurement = input_measurement;
      if (highlights != 1.f) {
        float ratio = graded_measurement / input_anchor_measurement;
        float blend = (graded_measurement > input_anchor_measurement
                           ? saturate(log2(ratio) / log2(1.f / input_anchor_measurement))
                           : 0.f);
        blend = blend * blend * blend * (blend * (blend * 6.f - 15.f) + 10.f);
        float shaped = pow(ratio, abs(highlights - 1.f));
        graded_measurement = (highlights > 1.f ? (graded_measurement * lerp(1.f, shaped, blend))
                                               : (graded_measurement / lerp(1.f, shaped, blend)));
      }
      if (shadows != 1.f) {
        float ratio = graded_measurement / input_anchor_measurement;
        float blend = (graded_measurement > input_anchor_measurement * exp2(-4.f)
                           ? saturate(log2(ratio) / -4.f)
                           : 1.f);
        blend = blend * blend * blend * (blend * (blend * 6.f - 15.f) + 10.f);
        float target_measurement = (shadows > 1.f
                                        ? (graded_measurement * (1.f - input_anchor_measurement * input_anchor_measurement)
                                           + input_anchor_measurement * input_anchor_measurement * input_anchor_measurement * pow(ratio, 2.f - shadows))
                                        : (graded_measurement * (1.f + input_anchor_measurement * input_anchor_measurement)
                                           - input_anchor_measurement * input_anchor_measurement * input_anchor_measurement * pow(ratio, shadows)));
        graded_measurement = lerp(graded_measurement, target_measurement, blend);
      }
      if (input_measurement != 0.f) {
        source_ratio *= graded_measurement / input_measurement;
      }
    }
    if (purity_scale != contrast) {
      float neutral_axis = dot(axis_weights, source_ratio);
      float3 color_residual = source_ratio - neutral_axis;
      source_ratio = neutral_axis + (purity_scale / contrast) * color_residual;
    }
    if (all(source_ratio == 0.f)) return 0.f;
    if (source_gamut == PSYCHO37_SOURCE_GAMUT_UNKNOWN && lms_precompression) {
      source_ratio = max(source_ratio, max(PSYCHO37_FLOAT_MIN_NORMAL,
                                           PSYCHO37_RELATIVE_CONE_FLOOR * max(source_ratio.x, max(source_ratio.y, source_ratio.z))));
    }
    if (purity_scale != contrast) {
      [branch]
      if (any(source_ratio <= 0.f)) {
        float minimum = min(source_ratio.x, min(source_ratio.y, source_ratio.z));
        source_ratio = max((source_ratio - minimum) / (1.f - minimum) + max(-minimum, 0.f), PSYCHO37_FLOAT_MIN_NORMAL);
      }
    } else {
      source_ratio = max(source_ratio, PSYCHO37_FLOAT_MIN_NORMAL);
    }

    float response_power = contrast * cone_response_exponent;
    float output_level = neutral_output ? current_background_state_bt709.x : dot(renodx::color::BT709_TO_XYZ_MAT[1], current_background_state_bt709);
    float response_compression = (compression == 0.f
                                      ? max((PSYCHO37_REFERENCE_SIMULTANEOUS_RANGE_LOG10 * .5f)
                                                / log10(peak_value / output_level),
                                            1.f)
                                      : compression);
    float anchor_power = pow(output_level / peak_value, response_compression);
    float input_exponent = response_power * response_compression / (1.f - anchor_power);

    float3 output_white_lms = PSYCHO37_WHITE_LMS;
    float3 output_white_target = float3(1.f, 1.f, 1.f);
    float3 output_axis_weights = neutral_weights;
    float3x3 eff_target;
    if (neutral_output) {
      eff_target = (gamut_compression == 0.f || gamut_compression_mode == 0)
                       ? PSYCHO37_LMS_D65_TO_BT709
                       : PSYCHO37_LMS_D65_TO_BT2020;
    } else {
      float3 anchor_out = mul(PSYCHO37_BT709_TO_LMS, current_background_state_bt709);
      output_white_lms = anchor_out / output_level;
      output_axis_weights = measurement_lms * anchor_out / dot(measurement_lms, anchor_out);
      float3x3 lms_to_target = (gamut_compression_mode == 0 ? PSYCHO37_LMS_TO_BT709 : PSYCHO37_LMS_TO_BT2020);
      output_white_target = mul(lms_to_target, output_white_lms);
      if (gamut_compression == 0.f) {
        eff_target = float3x3(PSYCHO37_LMS_TO_BT709[0] * output_white_lms,
                              PSYCHO37_LMS_TO_BT709[1] * output_white_lms,
                              PSYCHO37_LMS_TO_BT709[2] * output_white_lms);
      } else {
        eff_target = float3x3(lms_to_target[0] * output_white_lms / output_white_target.x,
                              lms_to_target[1] * output_white_lms / output_white_target.y,
                              lms_to_target[2] * output_white_lms / output_white_target.z);
      }
    }
    float gamut_mix = saturate(gamut_axis_mix);
    float3 gamut_axis_weights = lerp(output_axis_weights, float3(1.f / 3.f, 1.f / 3.f, 1.f / 3.f), gamut_mix);

    float3 T_col0 = float3(eff_target[0].x, eff_target[1].x, eff_target[2].x);
    float3 T_col1 = float3(eff_target[0].y, eff_target[1].y, eff_target[2].y);
    float3 T_col2 = float3(eff_target[0].z, eff_target[1].z, eff_target[2].z);

    // 2-swap max-cone selection.
    float sr0 = source_ratio.x, sr1 = source_ratio.y, sr2 = source_ratio.z;
    float aw0 = axis_weights.x, aw1 = axis_weights.y, aw2 = axis_weights.z;
    float ow0 = output_axis_weights.x, ow1 = output_axis_weights.y, ow2 = output_axis_weights.z;
    float gw0 = gamut_axis_weights.x, gw1 = gamut_axis_weights.y, gw2 = gamut_axis_weights.z;
    if (sr0 < sr1) {
      float ts = sr0; sr0 = sr1; sr1 = ts;
      float3 tc = T_col0; T_col0 = T_col1; T_col1 = tc;
      float ta = aw0; aw0 = aw1; aw1 = ta;
      float to = ow0; ow0 = ow1; ow1 = to;
      float tg = gw0; gw0 = gw1; gw1 = tg;
    }
    if (sr0 < sr2) {
      float ts = sr0; sr0 = sr2; sr2 = ts;
      float3 tc = T_col0; T_col0 = T_col2; T_col2 = tc;
      float ta = aw0; aw0 = aw2; aw2 = ta;
      float to = ow0; ow0 = ow2; ow2 = to;
      float tg = gw0; gw0 = gw2; gw2 = tg;
    }

    float inv_sr0 = rcp(sr0);
    float2 r12 = float2(sr1, sr2) * inv_sr0;
    float source_axis = aw0 + r12.x * aw1 + r12.y * aw2;
    float A = source_axis * sr0;
    float log_A = (A > 1e-30f && A < 1e30f) ? log2(A) : (log2(source_axis) + log2(sr0));
    float latent = log2(anchor_power) - log2(1.f - anchor_power) + input_exponent * log_A;
    float e = exp2(-abs(latent));
    float inv_1pe = rcp(1.f + e);
    float tail = latent >= 0.f ? (e * inv_1pe) : inv_1pe;
    float axis = (response_compression == 1.f)
                     ? (latent >= 0.f ? inv_1pe : (e * inv_1pe))
                     : exp2((min(latent, 0.f) - log2(1.f + e)) / response_compression);
    if (gamut_compression != 0.f && (axis == 0.f || axis == 1.f)) {
      if (neutral_output) return float3(peak_value * axis, peak_value * axis, peak_value * axis);
      return peak_value * axis * mul(PSYCHO37_LMS_TO_BT709, output_white_lms);
    }

    float gain = (response_power / (1.f - anchor_power)) * tail;
    float2 log_r12 = (r12.x >= PSYCHO37_FLOAT_MIN_NORMAL && r12.y >= PSYCHO37_FLOAT_MIN_NORMAL)
                         ? log2(r12)
                         : (log2(float2(sr1, sr2)) - log2(sr0));
    float2 ed = gain * log_r12;
    float2 p1 = exp2(ed);
    float denom1 = ow0 + p1.x * ow1 + p1.y * ow2;
    float3 target_rgb;
    float gamut_axis = axis;
    [branch]
    if (denom1 > 1e-20f) {
      float inv_d1 = axis / denom1;
      target_rgb = inv_d1 * (T_col0 + p1.x * T_col1 + p1.y * T_col2);
      if (gamut_mix > 0.f) {
        gamut_axis = inv_d1 * (gw0 + p1.x * gw1 + p1.y * gw2);
      }
    } else {
      float3 log_ow = float3(ow0 > 0.f ? log2(ow0) : PSYCHO37_LOG_ZERO_WEIGHT,
                             ow1 > 0.f ? log2(ow1) : PSYCHO37_LOG_ZERO_WEIGHT,
                             ow2 > 0.f ? log2(ow2) : PSYCHO37_LOG_ZERO_WEIGHT);
      float3 opp_s = float3(0.f, ed.x, ed.y);
      float3 w_logs = opp_s + log_ow;
      float m_w = max(w_logs.x, max(w_logs.y, w_logs.z));
      float3 n_w = exp2(w_logs - m_w);
      float w_sum = n_w.x + n_w.y + n_w.z;
      float log_ax = (min(latent, 0.f) - log2(1.f + e)) / response_compression;
      float3 shape0 = exp2(log_ax + opp_s - m_w - log2(w_sum));
      target_rgb = shape0.x * T_col0 + shape0.y * T_col1 + shape0.z * T_col2;
      if (gamut_mix > 0.f) {
        gamut_axis = shape0.x * gw0 + shape0.y * gw1 + shape0.z * gw2;
      }
    }
    if (gamut_compression == 0.f) {
      return peak_value * target_rgb;
    }

    float max_rgb = max(target_rgb.x, max(target_rgb.y, target_rgb.z));
    float excursion = max_rgb - gamut_axis;
    float3 fitted_target = target_rgb;
    if (gamut_fit_mode == PSYCHO37_GAMUT_LINEAR_NEUPOW) {
      if (excursion > 0.f) {
        float headroom = max(1.f - gamut_axis, 0.f);
        float desired_excursion = 0.f;
        if (headroom > 0.f) {
          float norm = max(excursion, headroom);
          if (gamut_smoothness == 2.f) {
            float x = excursion / norm;
            float h = headroom / norm;
            desired_excursion = x * headroom * rsqrt(x * x + h * h);
          } else {
            float denominator = pow(excursion / norm, gamut_smoothness) + pow(headroom / norm, gamut_smoothness);
            desired_excursion = (excursion / norm) * headroom * pow(denominator, -1.f / gamut_smoothness);
          }
        }
        float s = lerp(1.f, desired_excursion / excursion, saturate(gamut_compression));
        fitted_target = lerp(float3(gamut_axis, gamut_axis, gamut_axis), target_rgb, s);
      }
    } else if (gamut_fit_mode == PSYCHO37_GAMUT_LINEAR_SYMMETRIC) {
      if (gamut_axis > 0.f && gamut_axis < 1.f) {
        float lo_c = min(target_rgb.x, min(target_rgb.y, target_rgb.z));
        float u = max(max(0.f, (gamut_axis - lo_c) / gamut_axis), max(0.f, (max_rgb - gamut_axis) / (1.f - gamut_axis)));
        if (u > 0.f) {
          float s_fit;
          if (gamut_smoothness == 2.f) {
            s_fit = rsqrt(u * u + 1.f);
          } else {
            float norm = max(u, 1.f);
            float inv_n = 1.f / norm;
            s_fit = inv_n * pow(pow(u * inv_n, gamut_smoothness) + pow(inv_n, gamut_smoothness), -1.f / gamut_smoothness);
          }
          float s = lerp(1.f, s_fit, saturate(gamut_compression));
          fitted_target = lerp(float3(gamut_axis, gamut_axis, gamut_axis), target_rgb, s);
        }
      } else {
        fitted_target = float3(gamut_axis, gamut_axis, gamut_axis);
      }
    } else if (gamut_fit_mode == PSYCHO37_GAMUT_THRESHOLD_N2) {
      if (gamut_axis > 0.f && gamut_axis < 1.f) {
        float lo_c = min(target_rgb.x, min(target_rgb.y, target_rgb.z));
        float u = max(max(0.f, (gamut_axis - lo_c) / gamut_axis), max(0.f, (max_rgb - gamut_axis) / (1.f - gamut_axis)));
        if (u > 0.8f) {
          float e_u = u - 0.8f;
          float h_u = 0.2f;
          float k_u = 1.f;
          if (gamut_compression_mode == 0) {
            float3 s20 = mul(renodx::color::BT709_TO_BT2020_MAT, target_rgb);
            float lo20 = min(s20.x, min(s20.y, s20.z));
            float hi20 = max(s20.x, max(s20.y, s20.z));
            float u20 = max(max(0.f, (gamut_axis - lo20) / gamut_axis), max(0.f, (hi20 - gamut_axis) / (1.f - gamut_axis)));
            float u_max = u20 > 1e-12f ? (u / u20) : 1e30f;
            if (u_max > 1.000001f && u < u_max) {
              float r_u = h_u / (u_max - 0.8f);
              k_u = max(0.f, 1.f - r_u * r_u);
            }
          }
          float s_fit = (0.8f + (e_u * h_u) * rsqrt(e_u * e_u * k_u + 0.04f)) * rcp(u);
          float s = lerp(1.f, s_fit, saturate(gamut_compression));
          fitted_target = lerp(float3(gamut_axis, gamut_axis, gamut_axis), target_rgb, s);
        }
      } else {
        fitted_target = float3(gamut_axis, gamut_axis, gamut_axis);
      }
    } else if (gamut_fit_mode == PSYCHO37_GAMUT_LOG_CLOSED_FORM) {
      [branch]
      if (excursion > 0.f) {
        float headroom = max(1.f - gamut_axis, 0.f);
        float desired_excursion = 0.f;
        if (headroom > 0.f) {
          float norm = max(excursion, headroom);
          if (gamut_smoothness == 2.f) {
            float x = excursion / norm;
            float h = headroom / norm;
            desired_excursion = x * headroom * rsqrt(x * x + h * h);
          } else {
            float denominator = pow(excursion / norm, gamut_smoothness) + pow(headroom / norm, gamut_smoothness);
            desired_excursion = (excursion / norm) * headroom * pow(denominator, -1.f / gamut_smoothness);
          }
        }
        float inv_ga = rcp(max(gamut_axis, 1e-38f));
        float r = 1.f + desired_excursion * inv_ga;
        float s = (excursion > 1e-4f * gamut_axis && gamut_axis > 1e-12f)
                      ? clamp(log2(max(r, 1e-12f)) / max(log2(max_rgb * inv_ga), 1e-7f), 0.f, 1.f)
                      : saturate(desired_excursion / excursion);
        s = lerp(1.f, s, saturate(gamut_compression));
        float2 p = exp2(s * ed);
        float denom_f = gw0 + p.x * gw1 + p.y * gw2;
        [branch]
        if (denom_f > 1e-20f) {
          fitted_target = (gamut_axis / denom_f) * (T_col0 + p.x * T_col1 + p.y * T_col2);
        } else {
          float3 log_gw = float3(gw0 > 0.f ? log2(gw0) : PSYCHO37_LOG_ZERO_WEIGHT,
                                 gw1 > 0.f ? log2(gw1) : PSYCHO37_LOG_ZERO_WEIGHT,
                                 gw2 > 0.f ? log2(gw2) : PSYCHO37_LOG_ZERO_WEIGHT);
          float3 opp_f = s * float3(0.f, ed.x, ed.y);
          float3 w_logs = opp_f + log_gw;
          float m_w = max(w_logs.x, max(w_logs.y, w_logs.z));
          float3 n_w = exp2(w_logs - m_w);
          float w_sum = n_w.x + n_w.y + n_w.z;
          float log_ax = (min(latent, 0.f) - log2(1.f + e)) / response_compression;
          float log_ga = gamut_mix > 0.f ? log2(max(gamut_axis, 1e-38f)) : log_ax;
          float3 shape_f = exp2(log_ga + opp_f - m_w - log2(w_sum));
          fitted_target = shape_f.x * T_col0 + shape_f.y * T_col1 + shape_f.z * T_col2;
        }
      }
    } else if (gamut_fit_mode == PSYCHO37_GAMUT_LOG_ONE_STEP) {
      [branch]
      if (excursion > 0.f) {
        float headroom = max(1.f - gamut_axis, 0.f);
        float desired_excursion = 0.f;
        if (headroom > 0.f) {
          float norm = max(excursion, headroom);
          if (gamut_smoothness == 2.f) {
            float x = excursion / norm;
            float h = headroom / norm;
            desired_excursion = x * headroom * rsqrt(x * x + h * h);
          } else {
            float denominator = pow(excursion / norm, gamut_smoothness) + pow(headroom / norm, gamut_smoothness);
            desired_excursion = (excursion / norm) * headroom * pow(denominator, -1.f / gamut_smoothness);
          }
        }
        float inv_ga = rcp(max(gamut_axis, 1e-38f));
        float r = 1.f + desired_excursion * inv_ga;
        float s = (excursion > 1e-4f * gamut_axis && gamut_axis > 1e-12f)
                      ? clamp(log2(max(r, 1e-12f)) / max(log2(max_rgb * inv_ga), 1e-7f), 0.f, 1.f)
                      : saturate(desired_excursion / excursion);
        float2 p = exp2(s * ed);
        float d = gw0 + p.x * gw1 + p.y * gw2;
        [branch]
        if (d > 1e-20f) {
          float3 fv = (T_col0 + p.x * T_col1 + p.y * T_col2) - (r * d);
          float f = fv.x, t1k = T_col1.x, t2k = T_col2.x;
          if (fv.y > f) { f = fv.y; t1k = T_col1.y; t2k = T_col2.y; }
          if (fv.z > f) { f = fv.z; t1k = T_col1.z; t2k = T_col2.z; }
          float c1k = t1k - r * gw1;
          float c2k = t2k - r * gw2;
          float2 pe = p * ed;
          float df = pe.x * c1k + pe.y * c2k;
          float d2f = pe.x * ed.x * c1k + pe.y * ed.y * c2k;
          if (df > 0.f) {
            float df2 = df * df;
            float disc = df2 - 2.f * f * d2f;
            float ds;
            if (disc >= 0.f) {
              float sd = sqrt(disc);
              float qden = df + sd;
              float w = (f > 0.f && d2f < 0.f) ? saturate((2.f * df) / max(sd, 1e-30f)) : 1.f;
              ds = qden > 1e-30f ? (w * (2.8853900817779268f * f) / qden) : 0.f;
            } else {
              // Exact C0 match with disc == 0 (2.88539*f/df == 1.442695*df/d2f) and vanishes as df -> 0+.
              ds = (1.4426950408889634f * df) / d2f;
            }
            s = saturate(s - ds);
          }
        }
        s = lerp(1.f, s, saturate(gamut_compression));
        float2 pf = exp2(s * ed);
        float denom_f = gw0 + pf.x * gw1 + pf.y * gw2;
        [branch]
        if (denom_f > 1e-20f) {
          fitted_target = (gamut_axis / denom_f) * (T_col0 + pf.x * T_col1 + pf.y * T_col2);
        } else {
          float3 log_gw = float3(gw0 > 0.f ? log2(gw0) : PSYCHO37_LOG_ZERO_WEIGHT,
                                 gw1 > 0.f ? log2(gw1) : PSYCHO37_LOG_ZERO_WEIGHT,
                                 gw2 > 0.f ? log2(gw2) : PSYCHO37_LOG_ZERO_WEIGHT);
          float3 opp_f = s * float3(0.f, ed.x, ed.y);
          float3 w_logs = opp_f + log_gw;
          float m_w = max(w_logs.x, max(w_logs.y, w_logs.z));
          float3 n_w = exp2(w_logs - m_w);
          float w_sum = n_w.x + n_w.y + n_w.z;
          float log_ax = (min(latent, 0.f) - log2(1.f + e)) / response_compression;
          float log_ga = gamut_mix > 0.f ? log2(max(gamut_axis, 1e-38f)) : log_ax;
          float3 shape_f = exp2(log_ga + opp_f - m_w - log2(w_sum));
          fitted_target = shape_f.x * T_col0 + shape_f.y * T_col1 + shape_f.z * T_col2;
        }
      }
    } else {
      // Mode 2 requires ed.x >= ed.y for its stationary-peak and Horner expm1 guards.
      if (ed.x < ed.y) {
        ed = ed.yx;
        p1 = p1.yx;
        float3 tc = T_col1;
        T_col1 = T_col2;
        T_col2 = tc;
        float tg = gw1;
        gw1 = gw2;
        gw2 = tg;
      }
      [branch]
      if (excursion > 0.f) {
        float headroom = 1.f - gamut_axis;
        float norm = max(excursion, headroom);
        float desired_excursion;
        if (gamut_smoothness == 2.f) {
          float x = excursion / norm;
          float h = headroom / norm;
          desired_excursion = x * headroom * rsqrt(x * x + h * h);
        } else {
          float denominator = pow(excursion / norm, gamut_smoothness) + pow(headroom / norm, gamut_smoothness);
          desired_excursion = (excursion / norm) * headroom * pow(denominator, -1.f / gamut_smoothness);
        }
        float target_level = gamut_axis + desired_excursion;
        float3 c0 = gamut_axis * T_col0 - target_level * gw0;
        float3 c1 = gamut_axis * T_col1 - target_level * gw1;
        float3 c2 = gamut_axis * T_col2 - target_level * gw2;
        float cnorm = max(max(abs(c0.x), max(abs(c0.y), abs(c0.z))),
                          max(max(abs(c1.x), max(abs(c1.y), abs(c1.z))),
                              max(abs(c2.x), max(abs(c2.y), abs(c2.z)))));
        float inv_cnorm = rcp(cnorm);
        c0 *= inv_cnorm;
        c1 *= inv_cnorm;
        c2 *= inv_cnorm;
        float2 ed_l = 0.6931471805599453f * ed;

        // Single-face quadratic-Taylor seed at s = 1 reusing Pass-0 p1 = exp2(ed).
        float3 fv1 = c0 + p1.x * c1 + p1.y * c2;
        float f1 = fv1.x;
        float c0_1 = c0.x, c1_1 = c1.x, c2_1 = c2.x;
        if (fv1.y > f1) { f1 = fv1.y; c0_1 = c0.y; c1_1 = c1.y; c2_1 = c2.y; }
        if (fv1.z > f1) { f1 = fv1.z; c0_1 = c0.z; c1_1 = c1.z; c2_1 = c2.z; }
        float2 pe1 = p1 * ed_l;
        float df1 = pe1.x * c1_1 + pe1.y * c2_1;
        float d2f1 = pe1.x * ed_l.x * c1_1 + pe1.y * ed_l.y * c2_1;
        float qden1 = df1 + sqrt(max(df1 * df1 - 2.f * f1 * d2f1, 0.f));
        float s = qden1 > 1e-30f ? (1.f - (2.f * f1) / qden1) : -1.f;
        [branch]
        if (!((df1 > 0.f || d2f1 < 0.f) && s > 1e-5f && s <= 1.f)) {
          float rf = (df1 <= 0.f && (c0_1 + c1_1 > 1e-4f) && c2_1 < 0.f && ed.y < -1e-7f) ? -(c0_1 + c1_1) / c2_1 : 1.f;
          if (rf > 0.f && rf < 1.f) {
            s = log2(max(rf, 1e-38f)) / ed.y;
          } else {
            float s_log = clamp(log2(max(target_level / gamut_axis, 1e-12f)) / max(log2(max_rgb / gamut_axis), 1e-12f), 1e-4f, 0.9999f);
            s = ed.y < -1e-7f ? min(s_log, -3.f / ed.y) : s_log;
          }
        }
        float lo = 0.f;
        float hi = 1.f;
        float3 t1 = c1 * ed.x;
        float3 t2 = c2 * ed.y;
        float3 df0_all = t1 + t2;
        float3 df1_all = p1.x * t1 + p1.y * t2;
        bool peak_x = (c1.x > 0.f) && (c2.x < 0.f) && ((c0.x + c1.x) > 0.f) && (df0_all.x > 0.f) && (df1_all.x < 0.f);
        bool peak_y = (c1.y > 0.f) && (c2.y < 0.f) && ((c0.y + c1.y) > 0.f) && (df0_all.y > 0.f) && (df1_all.y < 0.f);
        bool peak_z = (c1.z > 0.f) && (c2.z < 0.f) && ((c0.z + c1.z) > 0.f) && (df0_all.z > 0.f) && (df1_all.z < 0.f);
        [branch]
        if (peak_x || peak_y || peak_z) {
          float inv_de = rcp(ed.y - ed.x);
          float3 spk_raw = log2(max(-t1 / max(t2, 1e-38f), 1e-38f)) * inv_de;
          float3 spk3 = float3(
              (peak_x && spk_raw.x > 0.f && spk_raw.x < 1.f) ? spk_raw.x : 2.f,
              (peak_y && spk_raw.y > 0.f && spk_raw.y < 1.f) ? spk_raw.y : 2.f,
              (peak_z && spk_raw.z > 0.f && spk_raw.z < 1.f) ? spk_raw.z : 2.f);
          [loop]
          for (int pk_it = 0; pk_it < 3; ++pk_it) {
            float spk = spk3.x;
            float c0p = c0.x, c1p = c1.x, c2p = c2.x;
            uint pk_idx = 0u;
            if (spk3.y < spk) { spk = spk3.y; c0p = c0.y; c1p = c1.y; c2p = c2.y; pk_idx = 1u; }
            if (spk3.z < spk) { spk = spk3.z; c0p = c0.z; c1p = c1.z; c2p = c2.z; pk_idx = 2u; }
            if (spk >= hi) break;
            if (pk_idx == 0u) spk3.x = 2.f;
            else if (pk_idx == 1u) spk3.y = 2.f;
            else spk3.z = 2.f;
            float2 ppk = exp2(spk * ed);
            float fpk = c0p + ppk.x * c1p + ppk.y * c2p;
            if (fpk > 0.f) {
              hi = spk;
              float d2pk = ppk.x * ed_l.x * ed_l.x * c1p + ppk.y * ed_l.y * ed_l.y * c2p;
              float sc_pk = spk - sqrt(max(-2.f * fpk / min(d2pk, -1e-30f), 0.f));
              s = (sc_pk > 0.f && sc_pk < hi) ? sc_pk : (0.5f * hi);
              break;
            }
          }
        }
        float hi_cap = hi;
        s = clamp(s, 1e-6f, min(hi, 0.9999995f));

        float2 p = exp2(s * ed);
        float3 fv = c0 + p.x * c1 + p.y * c2;
        float f = fv.x;
        float c0k = c0.x, c1k = c1.x, c2k = c2.x;
        if (fv.y > f) { f = fv.y; c0k = c0.y; c1k = c1.y; c2k = c2.y; }
        if (fv.z > f) { f = fv.z; c0k = c0.z; c1k = c1.z; c2k = c2.z; }
        float denom_f = gw0 + p.x * gw1 + p.y * gw2;
        float2 pe = p * ed_l;
        float df = pe.x * c1k + pe.y * c2k;
        bool done = (abs(f) <= 2e-6f * abs(df)) && (abs(f) * cnorm <= 3e-7f * denom_f) && (denom_f > 1e-20f);
        [branch]
        if (!done) {
          [loop]
          for (int it = 0; it < 4; ++it) {
            if (f <= 0.f) lo = s; else hi = s;
            float d2f = pe.x * ed_l.x * c1k + pe.y * ed_l.y * c2k;
            float qden = df + sqrt(max(df * df - 2.f * f * d2f, 0.f));
            float s_cand = qden > 1e-30f ? (s - (2.f * f) / qden) : -1.f;
            bool ok_step = (df > 0.f || (f > 0.f && d2f < 0.f)) && (s_cand >= lo) && (s_cand <= hi);
            [branch]
            if (ok_step) {
              s = s_cand;
            } else {
              float s_next = 0.5f * (lo + hi);
              if (f > 0.f && df <= 0.f && (c0k + c1k > 0.f) && c2k < 0.f && ed.y < -1e-7f) {
                float rk = -(c0k + c1k) / c2k;
                if (rk > 0.f && rk < 1.f) {
                  float sj = log2(max(rk, 1e-38f)) / ed.y;
                  if (sj > lo && sj < hi) s_next = sj;
                }
              }
              s = s_next;
            }
            p = exp2(s * ed);
            fv = c0 + p.x * c1 + p.y * c2;
            f = fv.x; c0k = c0.x; c1k = c1.x; c2k = c2.x;
            if (fv.y > f) { f = fv.y; c0k = c0.y; c1k = c1.y; c2k = c2.y; }
            if (fv.z > f) { f = fv.z; c0k = c0.z; c1k = c1.z; c2k = c2.z; }
            denom_f = gw0 + p.x * gw1 + p.y * gw2;
            pe = p * ed_l;
            df = pe.x * c1k + pe.y * c2k;
            if ((abs(f) <= 2e-6f * abs(df)) && (abs(f) * cnorm <= 3e-7f * denom_f) && (denom_f > 1e-20f)) break;
          }
        }
        [branch]
        if (abs(df) < 0.0025f && (s * ed.x) > -0.5f && denom_f > 1e-20f) {
          float3 c01 = c0 + c1;
          float plo = max(0.f, s - 2e-3f);
          float phi = min(hi_cap, s + 2e-3f);
          [loop]
          for (int pit = 0; pit < 3; ++pit) {
            float u = s * ed_l.x;
            float d1 = u * (1.f + u * (0.5f + u * (0.16666667f + u * (0.041666668f + u * 0.0083333338f))));
            p = float2(1.f + d1, exp2(s * ed.y));
            fv = c01 + d1 * c1 + p.y * c2;
            f = fv.x; c0k = c0.x; c1k = c1.x; c2k = c2.x;
            if (fv.y > f) { f = fv.y; c0k = c0.y; c1k = c1.y; c2k = c2.y; }
            if (fv.z > f) { f = fv.z; c0k = c0.z; c1k = c1.z; c2k = c2.z; }
            denom_f = gw0 + p.x * gw1 + p.y * gw2;
            pe = p * ed_l;
            df = pe.x * c1k + pe.y * c2k;
            if (pit == 2 || (abs(f) <= 5e-7f * abs(df))) break;
            if (f <= 0.f) plo = s; else phi = s;
            float d2f_p = pe.x * ed_l.x * c1k + pe.y * ed_l.y * c2k;
            float qden_p = df + sqrt(max(df * df - 2.f * f * d2f_p, 0.f));
            float sc_p = qden_p > 1e-30f ? (s - (2.f * f) / qden_p) : -1.f;
            if ((df > 0.f || (f > 0.f && d2f_p < 0.f)) && sc_p >= plo && sc_p <= phi) {
              s = sc_p;
            } else {
              s = 0.5f * (plo + phi);
            }
          }
        }

        if (gamut_compression < 1.f) {
          s = lerp(1.f, s, saturate(gamut_compression));
          p = exp2(s * ed);
          fv = c0 + p.x * c1 + p.y * c2;
          denom_f = gw0 + p.x * gw1 + p.y * gw2;
        }

        [branch]
        if (denom_f > 1e-20f) {
          fitted_target = target_level + (cnorm / denom_f) * fv;
        } else {
          float3 log_gw = float3(gw0 > 0.f ? log2(gw0) : PSYCHO37_LOG_ZERO_WEIGHT,
                                 gw1 > 0.f ? log2(gw1) : PSYCHO37_LOG_ZERO_WEIGHT,
                                 gw2 > 0.f ? log2(gw2) : PSYCHO37_LOG_ZERO_WEIGHT);
          float3 opp_f = s * float3(0.f, ed.x, ed.y);
          float3 w_logs = opp_f + log_gw;
          float m_w = max(w_logs.x, max(w_logs.y, w_logs.z));
          float3 n_w = exp2(w_logs - m_w);
          float w_sum = n_w.x + n_w.y + n_w.z;
          float log_ax = (min(latent, 0.f) - log2(1.f + e)) / response_compression;
          float log_ga = gamut_mix > 0.f ? log2(max(gamut_axis, 1e-38f)) : log_ax;
          float3 shape_f = exp2(log_ga + opp_f - m_w - log2(w_sum));
          fitted_target = target_level + (cnorm / gamut_axis) * (shape_f.x * c0 + shape_f.y * c1 + shape_f.z * c2);
        }
      }
    }
    float3 output_target = saturate(fitted_target) * output_white_target;
    return peak_value * (gamut_compression_mode == 0 ? output_target : mul(renodx::color::BT2020_TO_BT709_MAT, output_target));
  }
  float3 input_lms = mul(PSYCHO37_BT709_TO_LMS, bt709_linear_input * exposure);
  float3 anchor_in = mul(PSYCHO37_BT709_TO_LMS, current_adaptive_state_bt709);
  // Condition along a constant arithmetic-mean ray in anchor-relative LMS.
  if (lms_precompression) {
    float input_magnitude = max(abs(input_lms.x), max(abs(input_lms.y), abs(input_lms.z)));
    if (input_magnitude == 0.f) return 0.f;
    // Divide by the input adaptation before constructing the constant-mean ray.
    float3 normalized_lms = (input_lms / input_magnitude) / anchor_in;
    float magnitude = max(abs(normalized_lms.x), max(abs(normalized_lms.y), abs(normalized_lms.z)));
    if (magnitude == 0.f) return 0.f;
    float3 scaled_lms = normalized_lms / magnitude;
    float axis = scaled_lms.x + ((scaled_lms.y - scaled_lms.x) + (scaled_lms.z - scaled_lms.x)) / 3.f;
    float minimum = min(scaled_lms.x, min(scaled_lms.y, scaled_lms.z));
    float distance = axis - minimum;
    if (source_gamut == PSYCHO37_SOURCE_GAMUT_UNKNOWN && axis > 0.f) {
      float norm = max(axis, distance);
      // -.05 is -1/20; preserve the inherited float arithmetic.
      float inverse_length = pow(
          pow(axis / norm, PSYCHO37_UNKNOWN_INPUT_POWER) + pow(distance / norm, PSYCHO37_UNKNOWN_INPUT_POWER),
          -.05f);
      float mapped_radius = (distance / norm) * inverse_length;
      float radial_scale = (axis / norm) * inverse_length;
      // Fold 1-z using z^20+s^20=1 to retain tiny positive margins.
      float geometric_sum = 1.f;
      [unroll]
      for (int term = 1; term < PSYCHO37_UNKNOWN_INPUT_POWER; ++term) {
        geometric_sum = 1.f + mapped_radius * geometric_sum;
      }
      float deficit = pow(radial_scale, PSYCHO37_UNKNOWN_INPUT_POWER) / geometric_sum;
      scaled_lms = deficit * axis + (scaled_lms - minimum) * radial_scale;
      scaled_lms = max(scaled_lms, PSYCHO37_RELATIVE_CONE_FLOOR * max(scaled_lms.x, max(scaled_lms.y, scaled_lms.z)));
      input_lms = ((scaled_lms * anchor_in) * magnitude) * input_magnitude;
    } else if (source_gamut != PSYCHO37_SOURCE_GAMUT_UNKNOWN && axis > 0.f && distance > 0.f) {
      float3x3 bt709_to_source = renodx::color::IDENTITY_MAT;
      if (source_gamut == PSYCHO37_SOURCE_GAMUT_BT2020) {
        bt709_to_source = renodx::color::BT709_TO_BT2020_MAT;
      } else if (source_gamut == PSYCHO37_SOURCE_GAMUT_AP1) {
        bt709_to_source = renodx::color::BT709_TO_AP1_MAT;
      } else if (source_gamut == PSYCHO37_SOURCE_GAMUT_AP0) {
        bt709_to_source = renodx::color::BT709_TO_AP0_MAT;
      }
      float3x3 lms_to_source = mul(bt709_to_source, PSYCHO37_LMS_TO_BT709);
      float3 origin = mul(lms_to_source, anchor_in);
      float3 inverse_reach = -mul(lms_to_source, anchor_in * ((scaled_lms - axis) / distance)) / origin;
      float inverse_source_radius = max(0.f, max(inverse_reach.x, max(inverse_reach.y, inverse_reach.z)));
      if (inverse_source_radius < 1.f) {
        // Full-width finite Neutwo: source edge maps to zero-LMS boundary.
        float norm = max(distance, axis);
        float x = distance / norm;
        float h = axis / norm;
        float mapped = axis * x * rsqrt(h * h + x * x * (1.f - inverse_source_radius * inverse_source_radius));
        float deficit = max(0.f, (axis - mapped) / axis);
        float3 boundary = (scaled_lms - minimum) * (axis / distance);
        scaled_lms = deficit * axis + (1.f - deficit) * boundary;
        input_lms = ((scaled_lms * anchor_in) * magnitude) * input_magnitude;
      }
    }
  }
  // Nonpositive means have no positive fixed-mean ray; component clip fallback.
  input_lms = max(input_lms, 0.f);
  float3 anchor_out = (all(current_background_state_bt709 == current_adaptive_state_bt709)
                           ? anchor_in
                           : mul(PSYCHO37_BT709_TO_LMS, current_background_state_bt709));
  float input_anchor_measurement = dot(measurement_lms, anchor_in);
  // In q = LMS / anchor_in coordinates, dot(axis_weights, 1) = 1.
  // q = neutral_axis + residual, with dot(axis_weights, residual) = 0.
  // The selected measurement defines the spine, not a perpendicular/mean projection.
  float3 axis_weights = measurement_lms * anchor_in / input_anchor_measurement;
  float output_anchor_measurement = dot(measurement_lms, anchor_out);
  // Input and output share the measurement definition, not necessarily its
  // coordinates. Preserve the old arithmetic when both anchors are D65.
  float3 output_axis_weights = axis_weights;
  if (!all(current_adaptive_state_bt709 == current_adaptive_state_bt709.x)
      || !all(current_background_state_bt709 == current_background_state_bt709.x)) {
    output_axis_weights = measurement_lms * anchor_out / output_anchor_measurement;
  }
  if (highlights != 1.f || shadows != 1.f) {
    // Restore the selected measurement scale for the inherited grade.
    float input_measurement = dot(axis_weights, input_lms / anchor_in) * input_anchor_measurement;
    float graded_measurement = input_measurement;
    if (highlights != 1.f) {
      float ratio = graded_measurement / input_anchor_measurement;
      float blend = (graded_measurement > input_anchor_measurement
                         ? saturate(log2(ratio) / log2(1.f / input_anchor_measurement))
                         : 0.f);
      blend = blend * blend * blend * (blend * (blend * 6.f - 15.f) + 10.f);
      float shaped = pow(ratio, abs(highlights - 1.f));
      graded_measurement = (highlights > 1.f ? (graded_measurement * lerp(1.f, shaped, blend))
                                             : (graded_measurement / lerp(1.f, shaped, blend)));
    }
    if (shadows != 1.f) {
      float ratio = graded_measurement / input_anchor_measurement;
      float blend = (graded_measurement > input_anchor_measurement * exp2(-4.f)
                         ? saturate(log2(ratio) / -4.f)
                         : 1.f);
      blend = blend * blend * blend * (blend * (blend * 6.f - 15.f) + 10.f);
      float target_measurement = (shadows > 1.f
                                      ? (graded_measurement * (1.f - input_anchor_measurement * input_anchor_measurement)
                                         + input_anchor_measurement * input_anchor_measurement * input_anchor_measurement * pow(ratio, 2.f - shadows))
                                      : (graded_measurement * (1.f + input_anchor_measurement * input_anchor_measurement)
                                         - input_anchor_measurement * input_anchor_measurement * input_anchor_measurement * pow(ratio, shadows)));
      graded_measurement = lerp(graded_measurement, target_measurement, blend);
    }
    if (input_measurement != 0.f) {
      input_lms *= graded_measurement / input_measurement;
    }
  }
  float3 source_ratio = input_lms / anchor_in;
  if (purity_scale != contrast) {
    float neutral_axis = dot(axis_weights, source_ratio);
    float3 color_residual = source_ratio - neutral_axis;
    source_ratio = neutral_axis + (purity_scale / contrast) * color_residual;
  }
  float response_power = contrast * cone_response_exponent;
  float3x3 lms_to_target = (gamut_compression_mode == 0 ? PSYCHO37_LMS_TO_BT709 : PSYCHO37_LMS_TO_BT2020);
  float3 anchor_target = mul(lms_to_target, anchor_in);
  float neutral_measurement_limit = peak_value * input_anchor_measurement
                                    / max(anchor_target.x, max(anchor_target.y, anchor_target.z));
  float response_compression = (compression == 0.f
                                    ? max((PSYCHO37_REFERENCE_SIMULTANEOUS_RANGE_LOG10 * .5f)
                                              / log10(neutral_measurement_limit / output_anchor_measurement),
                                          1.f)
                                    : compression);
  // Output anchors are linear BT.709: their CIE Y is the adaptation level.
  // The output white has Y=1; peak_value stays diffuse-white-relative.
  // Preserve the established D65 arithmetic exactly for equal RGB anchors.
  float3 output_white_lms = PSYCHO37_WHITE_LMS;
  float3 output_white_target = 1.f;
  bool neutral_output = all(current_background_state_bt709 == current_background_state_bt709.x);
  if (!neutral_output) {
    float output_level = dot(renodx::color::BT709_TO_XYZ_MAT[1], current_background_state_bt709);
    output_white_lms = anchor_out / output_level;
    output_white_target = mul(lms_to_target, output_white_lms);
  }
  if (compression == 0.f && (!neutral_output || !all(current_adaptive_state_bt709 == current_adaptive_state_bt709.x))) {
    response_compression = max((PSYCHO37_REFERENCE_SIMULTANEOUS_RANGE_LOG10 * .5f)
                                   / log10(peak_value * dot(measurement_lms, output_white_lms) / output_anchor_measurement),
                               1.f);
  }
  float3 anchor_power = pow(anchor_out / (output_white_lms * peak_value), response_compression);
  float3 input_exponent = response_power * response_compression / (1.f - anchor_power);
  if (all(source_ratio == 0.f)) return 0.f;
  if (source_gamut == PSYCHO37_SOURCE_GAMUT_UNKNOWN && lms_precompression) {
    source_ratio = max(source_ratio, max(PSYCHO37_FLOAT_MIN_NORMAL,
                                         PSYCHO37_RELATIVE_CONE_FLOOR * max(source_ratio.x, max(source_ratio.y, source_ratio.z))));
  }
  if (any(source_ratio <= 0.f)) {
    // Preserve the signed grading extension with neutral pivot one.
    float minimum = min(source_ratio.x, min(source_ratio.y, source_ratio.z));
    source_ratio = max((source_ratio - minimum) / (1.f - minimum) + max(-minimum, 0.f), PSYCHO37_FLOAT_MIN_NORMAL);
  }
  float drive = max(abs(source_ratio.x), max(abs(source_ratio.y), abs(source_ratio.z)));
  float3 normalized_source = source_ratio / drive;
  // Stable neutral-spine projection after the existing positive-cone conditioning.
  float source_axis = normalized_source.x + dot(axis_weights, normalized_source - normalized_source.x);
  float3 log_source = log2(float3(normalized_source.x != 0.f ? normalized_source.x : 1.f,
                                  normalized_source.y != 0.f ? normalized_source.y : 1.f,
                                  normalized_source.z != 0.f ? normalized_source.z : 1.f));
  if (any(normalized_source < PSYCHO37_FLOAT_MIN_NORMAL)) {
    log_source = log2(source_ratio) - log2(drive);
  }
  // Log-ratio representation of the color departure from that same spine.
  // Keep log differences rather than reconstructing tiny cones from a residual.
  float3 opponent = log_source - log2(source_axis);
  // Scalar Naka-Rushton-family rendering response, equivalent forms:
  // A = source_axis * drive, k = anchor_power.x, n = input_exponent.x,
  // h = response_compression, p = response_power.
  // Original (not evaluated directly; A^(-n) may overflow):
  //   U = pow(k / (k + (1-k)*pow(A, -n)), 1/h).
  // With t = log2(k/(1-k)) + n*log2(A), U^h = 1/(1+2^(-t)).
  // c = log2(1+2^(-abs(t))) gives
  //   log2(U) = (min(t,0)-c)/h,
  //   log2(1-U^h) = -max(t,0)-c.
  // Hence g = d(log2(U))/d(log2(A))
  //        = (n/h)*(1-U^h) = p/(1-k)*(1-U^h).
  // These are algebraic forms of this anchor/slope-matched rendering curve,
  // not separate physiological response models. Keep the log-domain form
  // below to avoid overflow and cancellation in the response complement.
  float latent = log2(anchor_power.x) - log2(1.f - anchor_power.x)
                 + input_exponent.x * (log2(source_axis) + log2(drive));
  float correction = log2(1.f + exp2(-abs(latent)));
  float log_axis = (min(latent, 0.f) - correction) / response_compression;
  float log_tail = -max(latent, 0.f) - correction;
  float axis = exp2(log_axis);
  // Gamut-fit endpoint policy, NOT an achromatic-input test: when the scalar
  // response rounds to exactly 0 or 1, skip reconstruction and fitting and
  // force black or peak output white. neutral_output describes the output
  // adaptation anchor: equal RGB uses D65 gray; otherwise use its colored white.
  // A rounded scalar endpoint alone does not prove all cone differences vanish
  // (in particular, the default scalar measurement has zero S weight).
  // With gamut compression disabled, retain reconstruction instead.
  if (gamut_compression != 0.f && (axis == 0.f || axis == 1.f)) {
    if (neutral_output) return (peak_value * axis).xxx;
    return peak_value * axis * mul(PSYCHO37_LMS_TO_BT709, output_white_lms);
  }
  float gain = response_power / (1.f - anchor_power.x) * exp2(log_tail);
  if (gamut_compression != 0.f
      && gamut_fit_mode == PSYCHO37_GAMUT_RADIAL_LONG_SEARCH) {
    float3 path = gain * opponent;
    float mean_path = path.x + ((path.y - path.x) + (path.z - path.x)) / 3.f;
    path -= mean_path;
    float radius = length(path);
    float3x3 target = float3x3(lms_to_target[0] * output_white_lms / output_white_target.x,
                              lms_to_target[1] * output_white_lms / output_white_target.y,
                              lms_to_target[2] * output_white_lms / output_white_target.z);
    if (radius > 0.f) {
      float boundary = radial37::Boundary(path / radius, output_axis_weights, target, 1.f / axis, true);
      float norm = max(radius, boundary);
      float normalized_radius = radius / norm;
      float normalized_boundary = boundary / norm;
      float mapped;
      if (gamut_smoothness == 2.f) {
        mapped = boundary * normalized_radius * rsqrt(normalized_radius * normalized_radius + normalized_boundary * normalized_boundary);
      } else {
        mapped = boundary * normalized_radius
                 * pow(pow(normalized_radius, gamut_smoothness) + pow(normalized_boundary, gamut_smoothness), -1.f / gamut_smoothness);
      }
      path *= lerp(radius, mapped, saturate(gamut_compression)) / radius;
    }
    // Polynomial 2^x-1 near neutral avoids exp2(x)-1 cancellation. Outside
    // that range use dominant-cone cancellation to retain dynamic range.
    float3 fitted_target;
    if (all(abs(path) <= .5f)) {
      float3 offset = path * (.6931471805599453f + path * (.2402265069591007f + path * (.05550410866482158f
               + path * (.009618129107628477f + path * (.0013333558146428443f
               + path * (.00015403530393381606f + path * .00001525273380405984f))))));
      float denominator = dot(output_axis_weights, float3(1.f, 1.f, 1.f)) + dot(output_axis_weights, offset);
      fitted_target = axis * (mul(target, float3(1.f, 1.f, 1.f)) + mul(target, offset)) / denominator;
    } else {
      float3 shape = exp2(path - max(path.x, max(path.y, path.z)));
      fitted_target = axis * mul(target, shape) / dot(output_axis_weights, shape);
    }
    float3 output_target = fitted_target * output_white_target;
    return peak_value * (gamut_compression_mode == 0 ? output_target : mul(renodx::color::BT2020_TO_BT709_MAT, output_target));
  }
  float3 log_weights = float3(output_axis_weights.x > 0.f ? log2(output_axis_weights.x) : PSYCHO37_LOG_ZERO_WEIGHT,
                              output_axis_weights.y > 0.f ? log2(output_axis_weights.y) : PSYCHO37_LOG_ZERO_WEIGHT,
                              output_axis_weights.z > 0.f ? log2(output_axis_weights.z) : PSYCHO37_LOG_ZERO_WEIGHT);
  float gamut_mix = saturate(gamut_axis_mix);
  float3 gamut_axis_weights = lerp(output_axis_weights, (1.f / 3.f).xxx, gamut_mix);
  float gamut_axis = axis;
  float fitted_scale = 1.f;
  float3 cones = 0.f;
  // Pass 0 reconstructs the unfitted response. With compression disabled,
  // stop there. Otherwise compute the fit, then pass 1 reconstructs it.
  // Midpoint decisions use equivalent unnormalized target-face inequalities.
  [loop]
  for (int reconstruction_pass = 0; reconstruction_pass < 2; ++reconstruction_pass) {
    bool reconstruct_fitted_response = reconstruction_pass == 1;
    float log_ratio_scale = reconstruct_fitted_response ? lerp(1.f, fitted_scale, saturate(gamut_compression)) : 1.f;
    float3 opponent_logs = (gain * log_ratio_scale) * opponent;
    // Original normalized cone reconstruction (real-arithmetic identity):
    //   z_i = gain*scale*opponent_i, q_i = exp2(z_i),
    //   cones_i = axis*q_i / dot(output_axis_weights,q).
    // Any common positive factor cancels between q and its denominator.
    // For dominant log-cone m, define q'_i = exp2(z_i-z_m), q'_m = 1:
    //   q = exp2(z_m)*q', so q/dot(w,q) = q'/dot(w,q').
    // Only two exponentials are needed if the dominant component is known.
    // This preserves ALL cone ratios, not just the dominant cone; selection
    // is in the adapted reconstruction coordinates, not raw input LMS.
    // For nonnegative gain/scale, subtracting the largest z keeps exponents
    // nonpositive. This cancellation is independent of Naka-Rushton, NeuPow,
    // or any other choice of scalar response and path compression.
    // Do not replace the weighted log-domain branch blindly: zero weights
    // and very small weighted cones need its dynamic range, and the isolated
    // no-compression benchmark did not show a speedup from dominant selection.
    // The midpoint tests below DO reuse the dominant cone and two exp2 values.
    if (reconstruct_fitted_response && gamut_mix > 0.f) {
      float maximum_log = max(opponent_logs.x, max(opponent_logs.y, opponent_logs.z));
      float3 shape = exp2(opponent_logs - maximum_log);
      cones = gamut_axis * shape / dot(gamut_axis_weights, shape);
    } else {
      float3 weighted_cone_logs = opponent_logs + log_weights;
      // Integer cone indices only (0=L, 1=M, 2=S); no int/float conversion.
      int dominant_weighted_cone = weighted_cone_logs.x >= weighted_cone_logs.y ? 0 : 1;
      dominant_weighted_cone = weighted_cone_logs[dominant_weighted_cone] >= weighted_cone_logs.z ? dominant_weighted_cone : 2;
      int first_other_cone = (dominant_weighted_cone + 1) % 3;
      int second_other_cone = (dominant_weighted_cone + 2) % 3;
      float2 relative_cone_logs = float2(opponent_logs[first_other_cone] - opponent_logs[dominant_weighted_cone],
                    opponent_logs[second_other_cone] - opponent_logs[dominant_weighted_cone]);
      // Weighted pivot: m maximizes z_i+log2(w_i), not necessarily z_i.
      // Zero-weight cones cannot win against a positive weighted contribution
      // in this bounded fast path; do not change the observer's S weight.
      // Original normalized response:
      //   u_i = U*2^z_i / sum_j(w_j*2^z_j).
      // Divide numerator and denominator by the SAME positive 2^z_m:
      //   r_m=1, r_i=2^(z_i-z_m), D=sum_j(w_j*r_j), u_i=U*r_i/D.
      // This needs only TWO exp2 values, even when some w_i=0: the unweighted
      // cone ratios remain in the numerator and only their measurement is zero.
      // Weighted dominance guarantees w_i*r_i <= w_m in real arithmetic.
      // It does NOT bound an unweighted zero-weight cone, so retain the original
      // log-sum-exp evaluation outside the numerical range below.
      // Bounds are evaluation selection, not input validation or gamut clipping:
      // r in [2^-32,2^32], w_m>=2^-32, U>=2^-32 keep the intermediates away
      // from float overflow/underflow, including an unmeasured dominant S cone.
      if (log_axis >= -32.f && log_weights[dominant_weighted_cone] >= -32.f
          && all(relative_cone_logs >= -32.f) && all(relative_cone_logs <= 32.f)) {
        float2 relative_cone_ratios = exp2(relative_cone_logs);
        float3 cone_ratio_shape = dominant_weighted_cone == 0 ? float3(1.f, relative_cone_ratios.x, relative_cone_ratios.y)
                                 : dominant_weighted_cone == 1 ? float3(relative_cone_ratios.y, 1.f, relative_cone_ratios.x)
                                                              : float3(relative_cone_ratios.x, relative_cone_ratios.y, 1.f);
        cones = (axis / dot(output_axis_weights, cone_ratio_shape)) * cone_ratio_shape;
      } else {
        // Original stable form, algebraically identical to U*r/D above:
        // M=max_i(z_i+log2(w_i)), S=sum_i 2^(z_i+log2(w_i)-M),
        // log2(u_i)=log2(U)+z_i-M-log2(S).
        // Preserve tiny responses and extreme ratios without materializing r.
        float maximum_weighted_cone_log = weighted_cone_logs[dominant_weighted_cone];
        float3 normalized_weighted_cones = exp2(weighted_cone_logs - maximum_weighted_cone_log);
        float weighted_cone_sum = normalized_weighted_cones.x + normalized_weighted_cones.y + normalized_weighted_cones.z;
        cones = exp2(log_axis + opponent_logs - maximum_weighted_cone_log
               - log2(weighted_cone_sum));
      }
    }
    if (gamut_compression == 0.f || reconstruct_fitted_response) break;
    if (gamut_mix > 0.f) {
      gamut_axis = dot(gamut_axis_weights, cones);
    }
    float3 target_rgb = mul(lms_to_target, cones * output_white_lms) / output_white_target;
    float excursion = max(target_rgb.x, max(target_rgb.y, target_rgb.z)) - gamut_axis;
    if (excursion <= 0.f) break;
    float headroom = 1.f - gamut_axis;
    float norm = max(excursion, headroom);
    float desired_excursion;
    if (gamut_smoothness == 2.f) {
      float x = excursion / norm;
      float h = headroom / norm;
      desired_excursion = x * headroom * rsqrt(x * x + h * h);
    } else {
      float denominator = pow(excursion / norm, gamut_smoothness) + pow(headroom / norm, gamut_smoothness);
      desired_excursion = (excursion / norm) * headroom * pow(denominator, -1.f / gamut_smoothness);
    }

    // Original midpoint test, retained here to show the eliminated work:
    //   q = exp2(scale * gain * opponent);
    //   cones = gamut_axis * q / dot(gamut_axis_weights,q);
    //   target_rgb = mul(lms_to_target,cones*output_white_lms)
    //                / output_white_target;
    //   accept iff every target_rgb channel <= target_level.
    // Let D = dot(gamut_axis_weights,q) > 0. Multiplying a channel
    // inequality by D gives dot(face_channel,q) <= 0, with coefficients
    // formed below. This eliminates reconstruction and division per trial;
    // it does not add a lower-face test or change the upper-excursion policy.
    float target_level = gamut_axis + desired_excursion;
    float3 face_r = gamut_axis * (lms_to_target[0] * output_white_lms / output_white_target.x)
            - target_level * gamut_axis_weights;
    float3 face_g = gamut_axis * (lms_to_target[1] * output_white_lms / output_white_target.y)
            - target_level * gamut_axis_weights;
    float3 face_b = gamut_axis * (lms_to_target[2] * output_white_lms / output_white_target.z)
            - target_level * gamut_axis_weights;
    // A common positive scale preserves all three face signs.
    float coefficient_norm = max(max(max(abs(face_r.x), abs(face_r.y)), abs(face_r.z)),
        max(max(max(abs(face_g.x), abs(face_g.y)), abs(face_g.z)),
            max(max(abs(face_b.x), abs(face_b.y)), abs(face_b.z))));
    face_r /= coefficient_norm;
    face_g /= coefficient_norm;
    face_b /= coefficient_norm;

    // Shared dominant-cone cancellation for ALL three target faces:
    //   dot(face,q) = exp2(scale*log_slopes[m]) *
    //     (face[m] + face[first]*exp2(scale*(log_slopes[first]-log_slopes[m]))
    //              + face[second]*exp2(scale*(log_slopes[second]-log_slopes[m]))).
    // The prefactor is positive, so removing it preserves every face sign.
    // The dominant response is represented by the constant column (q'_m=1),
    // not discarded. Both remaining cone ratios are shared across RGB faces:
    // TWO exp2 evaluations total per midpoint, not two per target channel.
    // Dominance ties give a zero exponent and ratio one; either pivot works.
    // Equivalence is in real arithmetic; operation order/rounding can differ.
    float3 log_slopes = gain * opponent;
    int largest = log_slopes.x >= log_slopes.y ? 0 : 1;
    largest = log_slopes[largest] >= log_slopes.z ? largest : 2;
    int first = (largest + 1) % 3;
    int second = (largest + 2) % 3;
    float2 exponent_delta = float2(log_slopes[first] - log_slopes[largest],
                                  log_slopes[second] - log_slopes[largest]);
    float3 constant_column = float3(face_r[largest], face_g[largest], face_b[largest]);
    float3 first_column = float3(face_r[first], face_g[first], face_b[first]);
    float3 second_column = float3(face_r[second], face_g[second], face_b[second]);
    float low = 0.f;
    float high = 1.f;
    [loop]
    for (int iteration = 1; iteration < PSYCHO37_FIT_FINAL_ITERATION; ++iteration) {
      float midpoint = (low + high) * .5f;
      float2 powers = exp2(midpoint * exponent_delta);
      float3 face_values = constant_column + powers.x * first_column + powers.y * second_column;
      if (max(face_values.x, max(face_values.y, face_values.z)) <= 0.f) {
        low = midpoint;
      } else {
        high = midpoint;
      }
    }
    fitted_scale = (low + high) * .5f;
  }
  if (gamut_compression == 0.f) return peak_value * mul(PSYCHO37_LMS_TO_BT709, cones * output_white_lms);
  float3 fitted_target = mul(lms_to_target, cones * output_white_lms) / output_white_target;
  float3 contained_target = saturate(fitted_target);
  if (gamut_fit_mode == 1 && (any(fitted_target < 0.f) || any(fitted_target > 1.f))) {
    // ARSP: project the completed NeuPow result on its fixed-response cube slice.
    float3x3 target_to_lms = gamut_compression_mode == 0 ? PSYCHO37_BT709_TO_LMS : PSYCHO37_BT2020_TO_LMS;
    float3 column_r = mul(target_to_lms, float3(output_white_target.x, 0.f, 0.f)) / output_white_lms;
    float3 column_g = mul(target_to_lms, float3(0.f, output_white_target.y, 0.f)) / output_white_lms;
    float3 column_b = mul(target_to_lms, float3(0.f, 0.f, output_white_target.z)) / output_white_lms;
    float3 white_cones = column_r + column_g + column_b;
    float3 beta = float3(dot(gamut_axis_weights, column_r), dot(gamut_axis_weights, column_g), dot(gamut_axis_weights, column_b));
    float beta_sum = beta.x + beta.y + beta.z;
    beta /= beta_sum;

    float2 desired = fitted_target.xy - fitted_target.z;
    float2 direction = float2(desired.x - .5f * desired.y, 0.8660254037844386f * desired.y);
    float direction_squared = dot(direction, direction);
    direction *= rsqrt(direction_squared);
    float3 alignments = float3(direction.x, -.5f * direction.x + 0.8660254037844386f * direction.y,
                               -.5f * direction.x - 0.8660254037844386f * direction.y);
    float3 pole_weights = alignments * alignments;
    pole_weights *= pole_weights;
    pole_weights /= pole_weights.x + pole_weights.y + pole_weights.z;
    float tangential_penalty = dot(pole_weights, float3(4.f, 16.f, 32.f));
    float3 log_cones = log2(cones);
    float mean_log = log_cones.x + ((log_cones.y - log_cones.x) + (log_cones.z - log_cones.x)) / 3.f;
    float3 radial = log_cones - mean_log;
    float radial_squared = dot(radial, radial);
    radial *= rsqrt(radial_squared);
    float3 tangent = cross(0.5773502691896258f.xxx, radial);
    float tangent_squared = dot(tangent, tangent);
    tangent *= rsqrt(tangent_squared);
    float3 denominator = max(cones + .125f * gamut_axis, PSYCHO37_FLOAT_MIN_NORMAL.xxx);
    float3 plane_r = (column_r - beta.x * white_cones) / denominator;
    float3 plane_g = (column_g - beta.y * white_cones) / denominator;
    float2 metric_r = float2(dot(radial, plane_r), dot(tangent, plane_r));
    float2 metric_g = float2(dot(radial, plane_g), dot(tangent, plane_g));
    float metric_scale = max(max(abs(metric_r.x), abs(metric_r.y)), max(abs(metric_g.x), abs(metric_g.y)));
    metric_r /= metric_scale;
    metric_g /= metric_scale;
    float m00 = metric_r.x * metric_r.x + tangential_penalty * metric_r.y * metric_r.y;
    float m01 = metric_r.x * metric_g.x + tangential_penalty * metric_r.y * metric_g.y;
    float m11 = metric_g.x * metric_g.x + tangential_penalty * metric_g.y * metric_g.y;
    float regularization = 1e-8f * max(m00 + m11, 1.f);
    m00 += regularization;
    m11 += regularization;
    float best_cost = 3.402823466e+38f;
    [unroll]
    for (int face = 0; face < 6; ++face) {
      int fixed_channel = face / 2;
      float fixed_value = float(face % 2);
      int first = (fixed_channel + 1) % 3;
      int second = (fixed_channel + 2) % 3;
      int free_channel = abs(beta[second]) > abs(beta[first]) ? first : second;
      int dependent_channel = abs(beta[second]) > abs(beta[first]) ? second : first;
      if (!(abs(beta[dependent_channel]) > PSYCHO37_FLOAT_MIN_NORMAL)) continue;
      float offset = (gamut_axis - beta[fixed_channel] * fixed_value) / beta[dependent_channel];
      float slope = -beta[free_channel] / beta[dependent_channel];
      float lower = 0.f;
      float upper = 1.f;
      if (abs(slope) < 1e-20f) {
        if (offset < 0.f || offset > 1.f) continue;
      } else {
        float t0 = -offset / slope;
        float t1 = (1.f - offset) / slope;
        lower = max(lower, min(t0, t1));
        upper = min(upper, max(t0, t1));
      }
      if (lower > upper) continue;
      float3 origin = 0.f;
      float3 direction = 0.f;
      origin[fixed_channel] = fixed_value;
      origin[dependent_channel] = offset;
      direction[free_channel] = 1.f;
      direction[dependent_channel] = slope;
      float2 delta = origin.xy - origin.z - desired;
      float2 vector_z = direction.xy - direction.z;
      float2 metric_delta = float2(m00 * delta.x + m01 * delta.y, m01 * delta.x + m11 * delta.y);
      float2 metric_vector = float2(m00 * vector_z.x + m01 * vector_z.y, m01 * vector_z.x + m11 * vector_z.y);
      float quadratic = dot(vector_z, metric_vector);
      float parameter = quadratic > 0.f ? clamp(-dot(vector_z, metric_delta) / quadratic, lower, upper) : lower;
      float2 candidate_delta = delta + parameter * vector_z;
      float cost = dot(candidate_delta, float2(m00 * candidate_delta.x + m01 * candidate_delta.y,
                                               m01 * candidate_delta.x + m11 * candidate_delta.y));
      if (cost < best_cost) {
        best_cost = cost;
        contained_target = origin + parameter * direction;
      }
    }
    contained_target = saturate(contained_target);
  }
  float3 output_target = contained_target * output_white_target;
  return peak_value * (gamut_compression_mode == 0 ? output_target : mul(renodx::color::BT2020_TO_BT709_MAT, output_target));
}

}  // namespace psychov
}  // namespace tonemap
}  // namespace renodx

#endif  // RENODX_SHADERS_TONEMAP_PSYCHOV_TEST37_HLSL_