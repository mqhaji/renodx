#ifndef SRC_GAMES_GTA6_CUSTOMTEST37_HLSLI_
#define SRC_GAMES_GTA6_CUSTOMTEST37_HLSLI_

/*
 * Copyright (C) 2026 Carlos Lopez
 * Modifications Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

// Customized PsychoV Test37: Weighted Opponent log-cone response with GTA VI's
// anchored tonal grading and C-infinity shoulder, and folded Log 1-Step
// gamut compression. Input/output: extended linear BT.709, D65,
// diffuse-white-relative units.

namespace renodx {
namespace tonemap {
namespace psychov {

static const float3x3 CUSTOM_PSYCHO37_BT709_TO_LMS = mul(
    renodx::color::XYZ_TO_STOCKMAN_SHARP_LMS_MAT, renodx::color::BT709_TO_XYZ_MAT);
static const float3x3 CUSTOM_PSYCHO37_LMS_TO_BT709 = mul(
    renodx::color::XYZ_TO_BT709_MAT, renodx::color::STOCKMAN_SHARP_LMS_TO_XYZ_MAT);
static const float3x3 CUSTOM_PSYCHO37_LMS_TO_BT2020 = mul(
    renodx::color::XYZ_TO_BT2020_MAT, renodx::color::STOCKMAN_SHARP_LMS_TO_XYZ_MAT);
static const float3 CUSTOM_PSYCHO37_WHITE_LMS = mul(CUSTOM_PSYCHO37_BT709_TO_LMS, 1.f.xxx);
static const float3x3 CUSTOM_PSYCHO37_BT709_TO_LMS_D65 = float3x3(
    CUSTOM_PSYCHO37_BT709_TO_LMS[0] / CUSTOM_PSYCHO37_WHITE_LMS.x,
    CUSTOM_PSYCHO37_BT709_TO_LMS[1] / CUSTOM_PSYCHO37_WHITE_LMS.y,
    CUSTOM_PSYCHO37_BT709_TO_LMS[2] / CUSTOM_PSYCHO37_WHITE_LMS.z);
static const float3x3 CUSTOM_PSYCHO37_LMS_D65_TO_BT709 = float3x3(
    CUSTOM_PSYCHO37_LMS_TO_BT709[0] * CUSTOM_PSYCHO37_WHITE_LMS,
    CUSTOM_PSYCHO37_LMS_TO_BT709[1] * CUSTOM_PSYCHO37_WHITE_LMS,
    CUSTOM_PSYCHO37_LMS_TO_BT709[2] * CUSTOM_PSYCHO37_WHITE_LMS);
static const float3x3 CUSTOM_PSYCHO37_LMS_D65_TO_BT2020 = float3x3(
    CUSTOM_PSYCHO37_LMS_TO_BT2020[0] * CUSTOM_PSYCHO37_WHITE_LMS,
    CUSTOM_PSYCHO37_LMS_TO_BT2020[1] * CUSTOM_PSYCHO37_WHITE_LMS,
    CUSTOM_PSYCHO37_LMS_TO_BT2020[2] * CUSTOM_PSYCHO37_WHITE_LMS);

static const float CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL = 1.17549435e-38f;
static const float CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT = -3.402823466e+38f;

float custom_psycho37_CInfinityTransition(float position, out float derivative) {
  const bool interior = (position > 0.f) && (position < 1.f);
  const float t = select(interior, position, 0.5f);
  const float value = rcp(1.f + exp2((1.f - 2.f * t) / (t * (1.f - t))));
  derivative = select(
      interior,
      log(2.f) * value * (1.f - value) * (rcp(t * t) + rcp((1.f - t) * (1.f - t))),
      0.f);
  return select(interior, value, saturate(position));
}

// Scalar anchored tonal grading; logarithmic_slope is d log(output) / d log(input).
float custom_psycho37_ApplyAnchoredTonalGrading(
    float normalized, float contrast, float flare,
    float highlight_contrast, float shadow_contrast, float highlights, float shadows,
    out float logarithmic_slope) {
  if (normalized <= 0.f) {
    logarithmic_slope = 0.f;
    return 0.f;
  }

  float graded = normalized;
  logarithmic_slope = 1.f;

  [branch]
  if (contrast != 1.f || flare > 0.f) {
    float exponent = contrast;
    float exponent_derivative = 0.f;
    [branch]
    if (flare > 0.f) {
      const bool shadow = normalized < 1.f;
      const float distance = select(shadow, 1.f - normalized, 1.f);
      const float weight = select(shadow, exp2(-normalized / distance), 0.f);
      const float flare_weight = weight * flare / (normalized + flare);
      exponent *= 1.f + flare_weight;
      exponent_derivative = -contrast * flare_weight * normalized
                            * (log(2.f) / (distance * distance) + rcp(normalized + flare));
    }
    const float stops = log2(normalized);
    const float highlight_stops = max(stops, 0.f);
    const float displacement = (contrast - 1.f) * highlight_stops;
    const float magnitude = abs(displacement);
    const float weight = select(magnitude > 0.f, exp2(-rcp(magnitude)), 0.f);
    const float denominator = mad(magnitude, weight, 1.f);
    const float output_highlights = highlight_stops + displacement / denominator;
    graded = exp2(mad(exponent, min(stops, 0.f), output_highlights));
    logarithmic_slope = select(
        normalized < 1.f,
        exponent + log(2.f) * stops * exponent_derivative,
        1.f + (contrast - 1.f) * (1.f - log(2.f) * weight) / (denominator * denominator));
  }

  [branch]
  if (highlight_contrast != 1.f && graded > 1.f) {
    const float distance = max(graded - 1.f, 0.f);
    const float squared = distance * distance;
    const float weight = select(squared > 0.f, exp2(-rcp(squared)), 0.f);
    const float flat_distance = (1.f + squared) * weight;
    const float weighted_inverse = select(weight > 0.f, weight / squared, 0.f);
    const float flat_derivative = 2.f * distance * weight
                                  + renodx::math::DivideSafe(2.f * log(2.f) * (1.f + squared) * weighted_inverse, distance, 0.f);
    const float power = 0.5f * (highlight_contrast - 1.f);
    const float factor = pow(1.f + flat_distance, power);
    const float adjusted = graded + distance * (factor - 1.f);
    logarithmic_slope *= renodx::math::DivideSafe(graded, adjusted, 1.f)
                         * (factor + distance * factor * power * flat_derivative / (1.f + flat_distance));
    graded = adjusted;
  }

  [branch]
  if (shadow_contrast != 1.f && graded < 1.f) {
    const float distance = saturate(1.f - graded);
    const float squared = distance * distance;
    const float weight = select(squared > 0.f, exp2(1.f - rcp(squared)), 0.f);
    const float flat_distance = squared * distance * weight;
    const float flat_derivative = -weight * (3.f * squared + 2.f * log(2.f));
    logarithmic_slope *= 1.f + graded * (1.f - shadow_contrast) * flat_derivative / (1.f + flat_distance);
    graded *= pow(1.f + flat_distance, 1.f - shadow_contrast);
  }

  [branch]
  if (highlights != 1.f || shadows != 1.f) {
    const float inverse_range = 1.f / 7.f;
    const float stops = log2(select(graded <= 0.f, 1.f, graded));
    float displacement = 0.f;
    float slope = 1.f;
    [branch]
    if (highlights != 1.f && stops > 1.f) {
      const float adjustment = highlights - 1.f;
      const float amount = adjustment * mad(1.5f, abs(adjustment), 0.5f);
      float derivative;
      displacement += amount * custom_psycho37_CInfinityTransition((stops - 1.f) * inverse_range, derivative);
      slope += amount * derivative * inverse_range;
    }
    [branch]
    if (shadows != 1.f && stops < -1.f) {
      const float adjustment = shadows - 1.f;
      const float amount = adjustment * mad(1.5f, abs(adjustment), 0.5f);
      float derivative;
      displacement += amount * custom_psycho37_CInfinityTransition((-1.f - stops) * inverse_range, derivative);
      slope -= amount * derivative * inverse_range;
    }
    graded *= exp2(displacement);
    logarithmic_slope *= slope;
  }

  return graded;
}

// Scalar response U(A) / peak and local log-log sensitivity g = d log(U) / d log(A).
float custom_psycho37_ScalarResponse(
    float source_axis, float anchor_out, float peak, float compression, float clip_point,
    float contrast, float flare, float highlight_contrast, float shadow_contrast, float highlights, float shadows,
    out float gain, out float log_shoulder_factor, float contrast_chroma = 1.f) {
  float grade_slope;
  const float graded = custom_psycho37_ApplyAnchoredTonalGrading(
                           source_axis, contrast, flare, highlight_contrast, shadow_contrast, highlights, shadows, grade_slope)
                       * anchor_out;
  float response;
  float response_slope;
  if (graded <= anchor_out || abs(clip_point - peak) <= 1e-12f) {
    response = min(graded, clip_point);
    response_slope = 1.f;
  } else if (graded >= clip_point) {
    response = peak;
    response_slope = 0.f;
  } else {
    const float range = clip_point - anchor_out;
    const float distance = graded - anchor_out;
    const float shoulder_range = peak - anchor_out;
    const float inv_clip_gap = rcp(abs(clip_point - peak));
    const float inv_distance = rcp(distance);
    const float inverse = shoulder_range * (range - distance) * inv_clip_gap * inv_distance;
    // Avoid weight * inverse_derivative = 0 * inf = NaN when distance is tiny.
    if (inverse > 120.f * compression) {
      response = graded;
      response_slope = 1.f;
    } else {
      const float inv_compression = rcp(compression);
      const float weight = exp2(-inverse * inv_compression);
      const float inv_denominator = rcp(weight + inverse);
      const float inv_range = rcp(range);
      const float transition = distance * weight * inv_range * inv_denominator;
      response = mad(peak - clip_point, transition, graded);
      const float inverse_derivative = shoulder_range * range * inv_clip_gap * (inv_distance * inv_distance);
      const float transition_derivative = (weight * inv_denominator
                                           + distance * weight * inverse_derivative
                                                 * mad(log(2.f) * inv_compression, inverse, 1.f)
                                                 * (inv_denominator * inv_denominator))
                                          * inv_range;
      response_slope = mad(peak - clip_point, transition_derivative, 1.f);
    }
  }

  const float axis = (response >= peak) ? 1.f : (response / peak);
  const float effective_grade_slope = (contrast_chroma == 1.f)
                                          ? grade_slope
                                          : lerp(1.f, grade_slope, contrast_chroma);
  const float raw_log_shoulder = (response > 0.f) ? ((graded / response) * response_slope) : 0.f;
  gain = max(raw_log_shoulder * effective_grade_slope, 0.f);
  log_shoulder_factor = (response > 0.f) ? saturate(raw_log_shoulder) : 0.f;
  return axis;
}

float3 custom_psychotm_test37(
    float3 bt709_linear_input,
    float peak_value = 1000.f / 203.f,
    float exposure = 1.f,
    float highlights = 1.f,
    float shadows = 1.f,
    float contrast = 1.f,
    float flare = 0.f,
    float highlight_contrast = 1.f,
    float shadow_contrast = 1.f,
    float purity_scale = 1.f,
    float highlight_saturation = 1.f,
    float dechroma = 0.f,
    float anchor_in = 0.18f,
    float anchor_out = 0.18f,
    float gamut_compression = 1.f,
    int gamut_compression_mode = 1,
    float compression = 1.5f,
    float clip_point = 100.f,
    float gamut_smoothness = 2.f,
    float3 measurement_lms = renodx::color::STOCKMAN_SHARP_LMS_TO_XFYFZF_MAT[1],
    float gamut_axis_mix = 0.f) {
  const float3 white_meas_vec = measurement_lms * CUSTOM_PSYCHO37_WHITE_LMS;
  const float3 axis_weights = white_meas_vec / (white_meas_vec.x + white_meas_vec.y + white_meas_vec.z);
  float3 source_ratio = max(mul(CUSTOM_PSYCHO37_BT709_TO_LMS_D65, bt709_linear_input * exposure), 0.f) / anchor_in;
  if (all(source_ratio == 0.f)) return 0.f;

  // Apply anchored purity/dechroma directly without dividing by contrast so
  // purity_scale = 1 lets contrast naturally drive midtone/shadow saturation.
  [branch]
  if (purity_scale != 1.f || highlight_saturation != 1.f || dechroma != 0.f) {
    float effective_purity = purity_scale;
    [branch]
    if (highlight_saturation != 1.f || dechroma != 0.f) {
      const float relative_yf = max(dot(axis_weights, source_ratio), 0.f);
      const float t = saturate(log2(max(relative_yf, 1.f)) / (2.75f * log2(10.f)));
      const float rolloff = t * t * t * mad(t, mad(6.f, t, -15.f), 10.f);
      effective_purity *= mad(-dechroma, rolloff, 1.f);
      effective_purity *= mad(highlight_saturation - 1.f, rolloff * rolloff * mad(0.5f, rolloff, 0.5f) * (2.f / 3.f), 1.f);
    }
    const float neutral = dot(axis_weights, source_ratio);
    const float3 direction = source_ratio - neutral;
    if (neutral > 0.f && effective_purity > 1.f) {
      [unroll]
      for (int cone = 0; cone < 3; ++cone) {
        if (direction[cone] < 0.f) effective_purity = min(effective_purity, neutral / -direction[cone]);
      }
    }
    source_ratio = max(neutral + effective_purity * direction, 0.f);
  }
  if (all(source_ratio == 0.f)) return 0.f;
  source_ratio = max(source_ratio, CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL);

  const float3x3 eff_target = (gamut_compression == 0.f || gamut_compression_mode == 0)
                                  ? CUSTOM_PSYCHO37_LMS_D65_TO_BT709
                                  : CUSTOM_PSYCHO37_LMS_D65_TO_BT2020;
  const float gamut_mix = saturate(gamut_axis_mix);
  const float3 gamut_axis_weights = lerp(axis_weights, (1.f / 3.f).xxx, gamut_mix);

  float3 T_col0 = float3(eff_target[0].x, eff_target[1].x, eff_target[2].x);
  float3 T_col1 = float3(eff_target[0].y, eff_target[1].y, eff_target[2].y);
  float3 T_col2 = float3(eff_target[0].z, eff_target[1].z, eff_target[2].z);

  // 2-swap max-cone selection.
  float sr0 = source_ratio.x, sr1 = source_ratio.y, sr2 = source_ratio.z;
  float aw0 = axis_weights.x, aw1 = axis_weights.y, aw2 = axis_weights.z;
  float gw0 = gamut_axis_weights.x, gw1 = gamut_axis_weights.y, gw2 = gamut_axis_weights.z;
  if (sr0 < sr1) {
    float ts = sr0; sr0 = sr1; sr1 = ts;
    float3 tc = T_col0; T_col0 = T_col1; T_col1 = tc;
    float ta = aw0; aw0 = aw1; aw1 = ta;
    float tg = gw0; gw0 = gw1; gw1 = tg;
  }
  if (sr0 < sr2) {
    float ts = sr0; sr0 = sr2; sr2 = ts;
    float3 tc = T_col0; T_col0 = T_col2; T_col2 = tc;
    float ta = aw0; aw0 = aw2; aw2 = ta;
    float tg = gw0; gw0 = gw2; gw2 = tg;
  }

  const float2 r12 = float2(sr1, sr2) * rcp(sr0);
  const float A = (aw0 + r12.x * aw1 + r12.y * aw2) * sr0;
  float gain;
  float unused_log_shoulder;
  const float axis = custom_psycho37_ScalarResponse(
      A, anchor_out, peak_value, compression, clip_point,
      contrast, flare, highlight_contrast, shadow_contrast, highlights, shadows, gain, unused_log_shoulder);
  if (gamut_compression != 0.f && (axis == 0.f || axis == 1.f)) {
    return (peak_value * axis).xxx;
  }

  const float2 log_r12 = (r12.x >= CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL && r12.y >= CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL)
                             ? log2(r12)
                             : (log2(float2(sr1, sr2)) - log2(sr0));
  const float2 ed = gain * log_r12;
  const float2 p1 = exp2(ed);
  const float denom1 = aw0 + p1.x * aw1 + p1.y * aw2;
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
    float3 log_aw = float3(
        aw0 > 0.f ? log2(aw0) : CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT,
        aw1 > 0.f ? log2(aw1) : CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT,
        aw2 > 0.f ? log2(aw2) : CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT);
    float3 opp_s = float3(0.f, ed.x, ed.y);
    float3 w_logs = opp_s + log_aw;
    float m_w = max(w_logs.x, max(w_logs.y, w_logs.z));
    float3 n_w = exp2(w_logs - m_w);
    float w_sum = n_w.x + n_w.y + n_w.z;
    float log_ax = log2(max(axis, CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL));
    float3 shape0 = exp2(log_ax + opp_s - m_w - log2(w_sum));
    target_rgb = shape0.x * T_col0 + shape0.y * T_col1 + shape0.z * T_col2;
    if (gamut_mix > 0.f) {
      gamut_axis = shape0.x * gw0 + shape0.y * gw1 + shape0.z * gw2;
    }
  }
  if (gamut_compression == 0.f) {
    return peak_value * target_rgb;
  }

  // Folded Log 1-Step (C0 SafeQuad) gamut compression on the log-cone ray (Test37 Mode 7).
  const float max_rgb = max(target_rgb.x, max(target_rgb.y, target_rgb.z));
  const float excursion = max_rgb - gamut_axis;
  float3 fitted_target = target_rgb;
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
      float3 log_gw = float3(
          gw0 > 0.f ? log2(gw0) : CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT,
          gw1 > 0.f ? log2(gw1) : CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT,
          gw2 > 0.f ? log2(gw2) : CUSTOM_PSYCHO37_LOG_ZERO_WEIGHT);
      float3 opp_f = s * float3(0.f, ed.x, ed.y);
      float3 w_logs = opp_f + log_gw;
      float m_w = max(w_logs.x, max(w_logs.y, w_logs.z));
      float3 n_w = exp2(w_logs - m_w);
      float w_sum = n_w.x + n_w.y + n_w.z;
      float log_ax = log2(max(axis, CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL));
      float log_ga = gamut_mix > 0.f ? log2(max(gamut_axis, 1e-38f)) : log_ax;
      float3 shape_f = exp2(log_ga + opp_f - m_w - log2(w_sum));
      fitted_target = shape_f.x * T_col0 + shape_f.y * T_col1 + shape_f.z * T_col2;
    }
  }

  float3 output_target = saturate(fitted_target);
  return peak_value * (gamut_compression_mode == 0 ? output_target : mul(renodx::color::BT2020_TO_BT709_MAT, output_target));
}

}  // namespace psychov
}  // namespace tonemap
}  // namespace renodx

#endif  // SRC_GAMES_GTA6_CUSTOMTEST37_HLSLI_
