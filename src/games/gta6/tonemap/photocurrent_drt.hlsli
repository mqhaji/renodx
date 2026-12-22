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

// PhotocurrentDRT: Standalone per-cone CIE CAM16 M16 display rendering transform.
// Applies per-cone anchored tonal grading and C-infinity shoulder (emergent
// Bezold-Brucke shifts and cusp-aware highlight desaturation), saturation,
// highlight blowout, 6-face Yf-preserving BT.2020 gamut compression, and
// 3-pathway cortical H-K luminance compensation.
//
// Zero external includes. Input/output: extended linear BT.709 (D65, diffuse-white-relative),
// gamut-compressed into BT.2020 [0, config.peak].
namespace photocurrent_drt {

// ---------------------------------------------------------------------------
// 1. Color matrices and constants
// ---------------------------------------------------------------------------

static const float3x3 BT709_TO_XYZ_MAT = float3x3(
    0.4123907993f, 0.3575843394f, 0.1804807884f,
    0.2126390059f, 0.7151686788f, 0.0721923154f,
    0.0193308187f, 0.1191947798f, 0.9505321522f);
static const float3x3 XYZ_TO_BT709_MAT = float3x3(
    3.2409699419f, -1.5373831776f, -0.4986107603f,
    -0.9692436363f, 1.8759675015f, 0.0415550574f,
    0.0556300797f, -0.2039769589f, 1.0569715142f);
static const float3x3 BT2020_TO_XYZ_MAT = float3x3(
    0.6369580483f, 0.1446169036f, 0.1688809752f,
    0.2627002120f, 0.6779980715f, 0.0593017165f,
    0.0000000000f, 0.0280726930f, 1.0609850577f);
static const float3x3 XYZ_TO_BT2020_MAT = float3x3(
    1.7166511880f, -0.3556707838f, -0.2533662814f,
    -0.6666843518f, 1.6164812366f, 0.0157685458f,
    0.0176398574f, -0.0427706133f, 0.9421031212f);

// CIE CAM16 spectrally sharpened cone matrix (M16, Li et al. 2017) and its inverse.
static const float3x3 XYZ_TO_M16_MAT = float3x3(
    0.401288f, 0.650173f, -0.051461f,
    -0.250268f, 1.204414f, 0.045854f,
    -0.002079f, 0.048952f, 0.953127f);
static const float3x3 M16_TO_XYZ_MAT = float3x3(
    1.8620679379f, -1.0112545490f, 0.1491867602f,
    0.3875265419f, 0.6214474440f, -0.0089739840f,
    -0.0158414971f, -0.0341229327f, 1.0499644279f);

// Stockman-CVRL 2-deg LMS fit and photopic luminance Yf row.
static const float3x3 XYZ_TO_STOCKMAN_LMS_MAT = float3x3(
    0.2670502842655792f, 0.8471990148492798f, -0.03470416612462053f,
    -0.38706882411220156f, 1.165429935890458f, 0.10302286696614202f,
    0.026727793989083093f, -0.02729131667566509f, 0.5333267257603284f);
static const float3 STOCKMAN_LMS_TO_YF = float3(0.68990272f, 0.34832189f, 0.f);

static const float3x3 BT709_TO_M16 = mul(XYZ_TO_M16_MAT, BT709_TO_XYZ_MAT);
static const float3 WHITE_M16 = mul(BT709_TO_M16, 1.f.xxx);
static const float3x3 BT709_TO_M16_D65 = float3x3(
    BT709_TO_M16[0] / WHITE_M16.x,
    BT709_TO_M16[1] / WHITE_M16.y,
    BT709_TO_M16[2] / WHITE_M16.z);
static const float3x3 M16_TO_BT709 = mul(XYZ_TO_BT709_MAT, M16_TO_XYZ_MAT);
static const float3x3 M16_TO_BT2020 = mul(XYZ_TO_BT2020_MAT, M16_TO_XYZ_MAT);
static const float3x3 M16_D65_TO_BT2020 = float3x3(
    M16_TO_BT2020[0] * WHITE_M16,
    M16_TO_BT2020[1] * WHITE_M16,
    M16_TO_BT2020[2] * WHITE_M16);
static const float3x3 BT2020_TO_BT709_MAT = mul(XYZ_TO_BT709_MAT, BT2020_TO_XYZ_MAT);
// Stockman-CVRL 2-deg photopic luminance Yf expressed in D65-normalized M16 cones.
static const float3 RAW_YF_WEIGHTS = mul(mul(STOCKMAN_LMS_TO_YF, XYZ_TO_STOCKMAN_LMS_MAT), M16_TO_XYZ_MAT) * WHITE_M16;
static const float3 YF_AXIS_WEIGHTS = RAW_YF_WEIGHTS / (RAW_YF_WEIGHTS.x + RAW_YF_WEIGHTS.y + RAW_YF_WEIGHTS.z);
static const float FLOAT_MIN_NORMAL = 1.17549435e-38f;

// ---------------------------------------------------------------------------
// 2. Portable math helpers
// ---------------------------------------------------------------------------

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

float3 CInfinityTransition(float3 position) {
  const bool3 interior = abs(position - 0.5f) < 0.5f;
  const float3 t = Select3(interior, position, 0.5f.xxx);
  const float3 value = rcp(1.f + exp2((1.f - 2.f * t) / (t * (1.f - t))));
  return Select3(interior, value, saturate(position));
}

// Identity through anchor with a C-infinity join; maps clip to peak and stays flat above.
float3 CInfinityRollOff(float3 color, float3 peak, float3 anchor, float compression_strength, float3 clip) {
  float3 shoulder_range = peak - anchor;
  float3 clip_range = clip - anchor;
  float3 clipped_distance = min(max(color - anchor, 0.f), clip_range);
  float3 remaining_distance = clip_range - clipped_distance;
  float3 denom = abs(clip - peak) * clipped_distance;
  float3 inverse_position = Select3(denom == 0.f, 0.f.xxx, (shoulder_range * remaining_distance) / denom);
  float3 flat_weight = exp2(-inverse_position * rcp(compression_strength));
  float3 transition = clipped_distance * flat_weight * rcp(clip_range * (flat_weight + inverse_position));
  return mad(peak - clip, transition, min(color, clip));
}

// ---------------------------------------------------------------------------
// 3. Configuration
// ---------------------------------------------------------------------------

struct Config {
  float peak;
  float anchor_in;
  float anchor_out;
  float exposure;
  float contrast;
  float flare;
  float highlight_contrast;
  float shadow_contrast;
  float highlights;
  float shadows;
  float saturation;
  float blowout;
  float shoulder_strength;
  float white_clip;
};

Config CreateConfig(float peak = 1000.f / 203.f) {
  Config config;
  config.anchor_in = 0.18f;
  config.anchor_out = 0.18f;
  config.peak = max(peak, config.anchor_out + 1e-6f);
  config.exposure = 1.f;
  config.contrast = 1.f;
  config.flare = 0.f;
  config.highlight_contrast = 1.f;
  config.shadow_contrast = 1.f;
  config.highlights = 1.f;
  config.shadows = 1.f;
  config.saturation = 1.f;
  config.blowout = 0.f;
  config.shoulder_strength = 1.5f;
  config.white_clip = 100.f;
  return config;
}

// ---------------------------------------------------------------------------
// 4. Tone-mapping stages
// ---------------------------------------------------------------------------

// Vectorized C-infinity anchored tonal grading (contrast, flare, highlight/shadow contrast and intensity).
float3 ApplyAnchoredTonalGrading(
    float3 normalized, float contrast, float flare,
    float highlight_contrast, float shadow_contrast, float highlights, float shadows) {
  const bool3 pos = normalized > 0.f;
  float3 graded = Select3(pos, normalized, 1.f.xxx);

  [branch]
  if (contrast != 1.f || flare > 0.f) {
    float3 exponent = contrast.xxx;
    [branch]
    if (flare > 0.f) {
      const bool3 shadow = graded < 1.f;
      const float3 distance = Select3(shadow, 1.f - graded, 1.f.xxx);
      const float3 weight = Select3(shadow, exp2(-graded / distance), 0.f.xxx);
      exponent *= 1.f + weight * flare / (graded + flare);
    }
    const float3 stops = log2(graded);
    const float3 highlight_stops = max(stops, 0.f);
    const float3 displacement = (contrast - 1.f) * highlight_stops;
    const float3 magnitude = abs(displacement);
    const float3 weight = Select3(magnitude > 0.f, exp2(-rcp(magnitude)), 0.f.xxx);
    const float3 output_highlights = highlight_stops + displacement / mad(magnitude, weight, 1.f);
    graded = exp2(mad(exponent, min(stops, 0.f), output_highlights));
  }

  [branch]
  if (highlight_contrast != 1.f && any(graded > 1.f)) {
    const float3 distance = max(graded - 1.f, 0.f);
    const float3 squared = distance * distance;
    const float3 weight = Select3(squared > 0.f, exp2(-rcp(squared)), 0.f.xxx);
    const float3 flat_distance = (1.f + squared) * weight;
    graded += distance * (pow(1.f + flat_distance, 0.5f * (highlight_contrast - 1.f)) - 1.f);
  }

  [branch]
  if (shadow_contrast != 1.f && any(graded < 1.f)) {
    const float3 distance = saturate(1.f - graded);
    const float3 squared = distance * distance;
    const float3 weight = Select3(squared > 0.f, exp2(1.f - rcp(squared)), 0.f.xxx);
    graded *= pow(1.f + squared * distance * weight, 1.f - shadow_contrast);
  }

  [branch]
  if (highlights != 1.f || shadows != 1.f) {
    const float inverse_range = 1.f / 7.f;
    const float3 stops = log2(max(graded, FLOAT_MIN_NORMAL));
    float3 displacement = 0.f;
    [branch]
    if (highlights != 1.f && any(stops > 1.f)) {
      const float adjustment = highlights - 1.f;
      const float amount = adjustment * mad(1.5f, abs(adjustment), 0.5f);
      displacement += amount * CInfinityTransition((stops - 1.f) * inverse_range);
    }
    [branch]
    if (shadows != 1.f && any(stops < -1.f)) {
      const float adjustment = shadows - 1.f;
      const float amount = adjustment * mad(1.5f, abs(adjustment), 0.5f);
      displacement += amount * CInfinityTransition((-1.f - stops) * inverse_range);
    }
    graded *= exp2(displacement);
  }

  return Select3(pos, graded, 0.f.xxx);
}

// Helmholtz-Kohlrausch luminance ratio Y_HK,orig / Y_HK,final from 3-pathway
// cortical opponent brightness in CAM16 M16^(1/3): magnocellular achromatic
// A = 2L' + M' + 0.05S' plus sublinear parvocellular |L' - M'| and
// koniocellular S-ON max(S' - (L' + M') / 2, 0).
float ComputeHKLuminanceRatio(float3 d, float final_s) {
  float3 v_orig = max(1.f + d, 0.f);
  float3 v_final = max(1.f + final_s * d, 0.f);
  float a_orig = max(2.f * v_orig.x + v_orig.y + 0.05f * v_orig.z, 1e-6f);
  float a_final = max(2.f * v_final.x + v_final.y + 0.05f * v_final.z, 1e-6f);
  float c_orig = (3.05f * 0.180f) * abs(v_orig.x - v_orig.y)
                 + (3.05f * 0.058f) * max(v_orig.z - 0.5f * (v_orig.x + v_orig.y), 0.f);
  float c_final = (3.05f * 0.180f) * abs(v_final.x - v_final.y)
                  + (3.05f * 0.058f) * max(v_final.z - 0.5f * (v_final.x + v_final.y), 0.f);
  float l_orig = 1.f + sqrt(c_orig / a_orig);
  float l_final = 1.f + sqrt(c_final / a_final);
  float l_ratio = l_orig / l_final;
  return l_ratio * l_ratio * l_ratio;
}

float3 ApplyToneMap(float3 bt709, Config config) {
  // 1. Per-cone CAM16 M16 tonal grading and C-infinity shoulder (emergent Bezold-Brucke).
  float3 m16_in = max(mul(BT709_TO_M16_D65, bt709 * config.exposure), 0.f) / config.anchor_in;
  if (all(m16_in == 0.f)) return 0.f;

  float3 m16_graded = ApplyAnchoredTonalGrading(
                          m16_in, config.contrast, config.flare,
                          config.highlight_contrast, config.shadow_contrast,
                          config.highlights, config.shadows)
                      * config.anchor_out;
  float3 m16_out = CInfinityRollOff(
      m16_graded, config.peak.xxx, config.anchor_out.xxx,
      config.shoulder_strength, config.white_clip.xxx);

  float yf_out = dot(YF_AXIS_WEIGHTS, m16_out);
  if (yf_out <= 0.f) return 0.f;
  float axis = yf_out / config.peak;
  if (axis >= 1.f) return config.peak.xxx;

  float3 m16_chroma = m16_out;
  float yf_chroma = yf_out;
  [branch]
  if (config.blowout > 0.f && any(m16_graded > config.anchor_out)) {
    float blowout_peak = config.anchor_out + (config.peak - config.anchor_out) * exp2(-saturate(config.blowout));
    m16_chroma = CInfinityRollOff(
        m16_graded, blowout_peak.xxx, config.anchor_out.xxx,
        config.shoulder_strength, config.white_clip.xxx);
    yf_chroma = dot(YF_AXIS_WEIGHTS, m16_chroma);
  }

  // Cube-root opponent offset around Yf in M16: d = sat * ((M16 / Yf)^(1/3) - 1).
  float inv_yf_chroma = rcp(max(yf_chroma, FLOAT_MIN_NORMAL));
  float3 cbrt_m16 = Select3(m16_chroma > 0.f, pow(max(m16_chroma * inv_yf_chroma, 0.f), 1.f / 3.f), 0.f.xxx);
  float3 d = max(config.saturation, 0.f) * (cbrt_m16 - 1.f);
  if (Max3(abs(d)) <= 1e-7f) {
    return (axis * config.peak).xxx;
  }

  // 2. Unified 6-face Yf-preserving cube-root gamut compression into BT.2020 [0, peak]^3.
  // Precomputes cubic coefficients of M * (1 + s * d)^3 - dot(W, (1 + s * d)^3) once so
  // Newton runs without matrix multiplies, decoupling the q = 16 corner-smoothed hull from
  // the asymmetric p = 8 in-gamut / p = 4 out-of-gamut thresholdless roll-off.
  float3 bt2020 = 0.f;
  float final_s = 1.f;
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
    float3 a1 = 3.f * mul(M16_D65_TO_BT2020, d) - w1;
    float3 a2 = 3.f * mul(M16_D65_TO_BT2020, d2) - w2;
    float3 a3 = mul(M16_D65_TO_BT2020, d3) - w3;

    // 2nd-order face-intersection seed along the cube-root opponent ray.
    float3 sc0 = Select3(a1 >= 0.f, hi_weight.xxx, (-1.f).xxx);
    float3 qa = sc0 * a2 - w2;
    float3 qb = sc0 * a1 - w1;
    float3 denom_q = qb + sqrt(max(mad(qb, qb, 4.f * qa), 0.f));
    float3 s_face = Select3(denom_q > 1e-12f, 2.f * rcp(denom_q), s_cap.xxx);
    float s = clamp(Min3(s_face), 1e-6f, s_cap);

    // Safeguarded Newton on sqrt(||face_distance||_16) == 1 (skipped far inside gamut).
    if (s < 5.f) {
      float lo = 0.f;
      float hi = s_cap;
      bool has_hi = false;
      [loop]
      for (int i = 0; i < 4; ++i) {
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
        float sum_p16 = dot(u8, u8);
        float norm_p16 = exp2(0.0625f * log2(sum_p16));
        float dist = (mx_raw * inv_den) * norm_p16;
        float3 d_raw = (dq - (dden * inv_den) * q) * sc;
        float ddist = dot((u8 * u4) * (u2 * u), d_raw) * (inv_den * norm_p16 * rcp(sum_p16));

        if (abs(dist - 1.f) <= 1e-5f || (s >= s_cap && dist < 1.f)) break;

        float s_cand = s - 2.f * (dist - sqrt(max(dist, 0.f))) / max(ddist, 1e-12f);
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
    }

    // Thresholdless asymmetric roll-off: p = 8 in-gamut, p = 4 out-of-gamut
    // (r / (1 + r^8 / (0.5 + r^4))^(1/4), overflow-safe in s = 1 / r).
    float inv_m = rcp(max(s, 1.f));
    float2 t2 = float2(inv_m, s * inv_m);
    t2 *= t2;
    float2 t4 = t2 * t2;
    float roll_denom = mad(0.5f * t4.y, t4.y, t4.x * t4.y);
    float compressed_s = sqrt(sqrt(roll_denom * rcp(mad(t4.x, t4.x, roll_denom))));
    final_s = lerp(1.f, compressed_s, (float)(PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH));

    // Reconstruct BT.2020 from the precomputed cubic: M * ps / D = 1 + Q / D.
    if (PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH == 1.f || final_s <= s_cap) {
      float inv_denom_final = rcp(mad(final_s, mad(final_s, mad(final_s, w3, w2), w1), 1.f));
      float3 q_final = final_s * mad(final_s, mad(final_s, a3, a2), a1);
      bt2020 = (axis * config.peak) * mad(q_final, inv_denom_final, 1.f);
      reconstructed = true;
    }
  }
  if (!reconstructed) {
    float3 v_final = max(1.f + final_s * d, 0.f);
    float3 ps_final = v_final * v_final * v_final;
    bt2020 = (axis * config.peak * rcp(dot(YF_AXIS_WEIGHTS, ps_final)))
             * mul(M16_D65_TO_BT2020, ps_final);
  }

  // 3. 3-pathway cortical H-K luminance compensation (headroom-capped to peak).
  if (PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH > 0.f && final_s < 0.9995f) {
    float hk_ratio = ComputeHKLuminanceRatio(d, final_s);
    float desired_boost = max(hk_ratio - 1.f, 0.f)
                          * (float)(PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH);
    float headroom = max(config.peak / max(Max3(bt2020), 1e-12f) - 1.f, 0.f);
    if (desired_boost > 0.f && headroom > 0.f) {
      bt2020 *= 1.f + (desired_boost * headroom) / (desired_boost + headroom);
    }
  }
  return mul(BT2020_TO_BT709_MAT, clamp(bt2020, 0.f, config.peak));
}

}  // namespace photocurrent_drt

#endif  // PHOTOCURRENT_DRT_HLSLI_
