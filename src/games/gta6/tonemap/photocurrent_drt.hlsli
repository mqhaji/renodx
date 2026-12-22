#ifndef SRC_GAMES_GTA6_TONEMAP_PHOTOCURRENT_DRT_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_PHOTOCURRENT_DRT_HLSLI_

#include "./vanilla_plus.hlsli"

#ifndef PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH
#define PHOTOCURRENT_DRT_GAMUT_COMPRESSION_STRENGTH 1.f
#endif

// Helmholtz-Kohlrausch luminance compensation when Stage 2 compresses OOG
// saturation (0 = constant Yf, 1 = full H-K).
#ifndef PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH
#define PHOTOCURRENT_DRT_HK_COMPENSATION_STRENGTH 1.f
#endif

// RenoDX (PhotocurrentDRT): Per-cone CIE CAM16 M16 tonal grading and
// C-infinity shoulder (emergent Bezold-Brucke shifts and cusp-aware highlight
// desaturation), anchored saturation, 6-face Yf-preserving BT.2020 gamut
// compression, and 3-pathway cortical H-K luminance compensation. Takes
// relative BT.709 without the RRT and returns BT.2020 relative to Game
// Brightness (mid grey and contrast carry surround).
namespace photocurrent_drt {
// CIE CAM16 spectrally sharpened cone matrix (M16, Li et al. 2017).
static const float3x3 XYZ_TO_M16_MAT = float3x3(
    0.401288f, 0.650173f, -0.051461f,
    -0.250268f, 1.204414f, 0.045854f,
    -0.002079f, 0.048952f, 0.953127f);
static const float3x3 M16_TO_XYZ_MAT = renodx::math::Invert3x3(XYZ_TO_M16_MAT);
static const float3x3 BT709_TO_M16 = mul(XYZ_TO_M16_MAT, renodx::color::BT709_TO_XYZ_MAT);
static const float3 WHITE_M16 = mul(BT709_TO_M16, 1.f.xxx);
static const float3x3 BT709_TO_M16_D65 = float3x3(
    BT709_TO_M16[0] / WHITE_M16.x,
    BT709_TO_M16[1] / WHITE_M16.y,
    BT709_TO_M16[2] / WHITE_M16.z);
static const float3x3 M16_TO_BT709 = mul(renodx::color::XYZ_TO_BT709_MAT, M16_TO_XYZ_MAT);
static const float3x3 M16_TO_BT2020 = mul(renodx::color::XYZ_TO_BT2020_MAT, M16_TO_XYZ_MAT);
static const float3x3 M16_D65_TO_BT2020 = float3x3(
    M16_TO_BT2020[0] * WHITE_M16,
    M16_TO_BT2020[1] * WHITE_M16,
    M16_TO_BT2020[2] * WHITE_M16);
// Stockman-CVRL 2-deg photopic luminance Yf expressed in D65-normalized M16 cones.
static const float3 RAW_YF_WEIGHTS = mul(mul(renodx::color::STOCKMAN_SHARP_LMS_TO_XFYFZF_MAT[1],
                                             renodx::color::XYZ_TO_STOCKMAN_SHARP_LMS_MAT),
                                         M16_TO_XYZ_MAT)
                                     * WHITE_M16;
static const float3 YF_AXIS_WEIGHTS = RAW_YF_WEIGHTS / (RAW_YF_WEIGHTS.x + RAW_YF_WEIGHTS.y + RAW_YF_WEIGHTS.z);
static const float FLOAT_MIN_NORMAL = 1.17549435e-38f;

// Defaults fitted to Vanilla+
static const float CONTRAST = vanilla_plus::MID_SLOPE * 0.94f;
static const float SHADOW_BRIGHTNESS = 0.53f;
static const float SHADOW_SOFTNESS = 0.9f;
static const float HIGHLIGHT_DEFINITION = 0.9f;
static const float SHOULDER_STRENGTH = 1.5f;
static const float HIGHLIGHT_INTENSITY = 0.52f;
static const float RRT_SATURATION = 0.96f;

struct Config {
  float peak;
  float anchor_in;
  float anchor_out;
  float contrast;
  float flare;
  float highlight_contrast;
  float shadow_contrast;
  float highlights;
  float shadows;
  float saturation;
  float highlight_saturation;
  float dechroma;
  float shoulder_strength;
  float white_clip;
};

float3 CInfinityTransition(float3 position) {
  const bool3 interior = and(position > 0.f, position < 1.f);
  const float3 t = select(interior, position, 0.5f);
  const float3 value = rcp(1.f + exp2((1.f - 2.f * t) / (t * (1.f - t))));
  return select(interior, value, saturate(position));
}

// Vectorized C-infinity anchored tonal grading (contrast, flare, highlight/shadow contrast and intensity).
float3 ApplyAnchoredTonalGrading(
    float3 normalized, float contrast, float flare,
    float highlight_contrast, float shadow_contrast, float highlights, float shadows) {
  const bool3 pos = normalized > 0.f;
  float3 graded = select(pos, normalized, 1.f);

  [branch]
  if (contrast != 1.f || flare > 0.f) {
    float3 exponent = contrast.xxx;
    [branch]
    if (flare > 0.f) {
      const bool3 shadow = graded < 1.f;
      const float3 distance = select(shadow, 1.f - graded, 1.f);
      const float3 weight = select(shadow, exp2(-graded / distance), 0.f);
      exponent *= 1.f + weight * flare / (graded + flare);
    }
    const float3 stops = log2(graded);
    const float3 highlight_stops = max(stops, 0.f);
    const float3 displacement = (contrast - 1.f) * highlight_stops;
    const float3 magnitude = abs(displacement);
    const float3 weight = select(magnitude > 0.f, exp2(-rcp(magnitude)), 0.f);
    const float3 output_highlights = highlight_stops + displacement / mad(magnitude, weight, 1.f);
    graded = exp2(mad(exponent, min(stops, 0.f), output_highlights));
  }

  [branch]
  if (highlight_contrast != 1.f && any(graded > 1.f)) {
    const float3 distance = max(graded - 1.f, 0.f);
    const float3 squared = distance * distance;
    const float3 weight = select(squared > 0.f, exp2(-rcp(squared)), 0.f);
    const float3 flat_distance = (1.f + squared) * weight;
    graded += distance * (pow(1.f + flat_distance, 0.5f * (highlight_contrast - 1.f)) - 1.f);
  }

  [branch]
  if (shadow_contrast != 1.f && any(graded < 1.f)) {
    const float3 distance = saturate(1.f - graded);
    const float3 squared = distance * distance;
    const float3 weight = select(squared > 0.f, exp2(1.f - rcp(squared)), 0.f);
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

  return select(pos, graded, 0.f);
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

// Scalar saturation multiplier driven by ungraded source_relative_yf.
float ComputeAnchoredSaturation(
    float source_relative_yf,
    float saturation, float highlight_saturation, float dechroma) {
  float effective_saturation = saturation;

  [branch]
  if (dechroma != 0.f || highlight_saturation != 1.f) {
    static const float INVERSE_HIGHLIGHT_RANGE_STOPS = 1.f / (2.75f * log2(10.f));
    static const float HIGHLIGHT_ROLLOFF_CUBIC_BLEND = 0.5f;
    static const float HIGHLIGHT_PURITY_STRENGTH = 2.f / 3.f;

    float rolloff_position = saturate(log2(max(source_relative_yf, 1.f)) * INVERSE_HIGHLIGHT_RANGE_STOPS);
    float rolloff_position_squared = rolloff_position * rolloff_position;

    float rolloff = rolloff_position_squared * rolloff_position
                    * mad(rolloff_position, mad(6.f, rolloff_position, -15.f), 10.f);

    [branch]
    if (dechroma != 0.f) {
      effective_saturation *= mad(-dechroma, rolloff, 1.f);
    }

    [branch]
    if (highlight_saturation != 1.f) {
      float highlight_rolloff = rolloff * rolloff
                                * mad(HIGHLIGHT_ROLLOFF_CUBIC_BLEND, rolloff, 1.f - HIGHLIGHT_ROLLOFF_CUBIC_BLEND);

      effective_saturation *= mad(highlight_saturation - 1.f, highlight_rolloff * HIGHLIGHT_PURITY_STRENGTH, 1.f);
    }
  }

  return max(effective_saturation, 0.f);
}

// Surround gamma replaces the skipped dark -> dim step.
Config CreateConfig(float peak_nits, float diffuse_white_nits, float surround_gamma, float odt_saturation) {
  Config config;
  config.anchor_in = 0.18f;
  config.anchor_out = pow(vanilla_plus::MID_Y / vanilla_plus::SDR_WHITE, surround_gamma);
  config.peak = max(peak_nits / diffuse_white_nits, config.anchor_out + 1e-6f);
  config.contrast = CONTRAST * surround_gamma * RENODX_TONE_MAP_CONTRAST;
  config.flare = pow(RENODX_TONE_MAP_DEEP_SHADOW, 5.f);
  config.highlight_contrast = HIGHLIGHT_DEFINITION * RENODX_TONE_MAP_HIGHLIGHT_DEFINITION;
  config.shadow_contrast = 2.f - (SHADOW_SOFTNESS + RENODX_TONE_MAP_SHADOW_SOFTNESS - 1.f);
  config.highlights = HIGHLIGHT_INTENSITY + RENODX_TONE_MAP_HIGHLIGHT_INTENSITY - 1.f;
  config.shadows = SHADOW_BRIGHTNESS + RENODX_TONE_MAP_SHADOW_BRIGHTNESS - 1.f;
  config.saturation = RRT_SATURATION * odt_saturation * RENODX_TONE_MAP_SATURATION;
  config.highlight_saturation = RENODX_TONE_MAP_HIGHLIGHT_SATURATION;
  config.dechroma = RENODX_TONE_MAP_BLOWOUT;
  config.shoulder_strength = SHOULDER_STRENGTH;
  // Map the LUT's top input to peak after grading.
  float top_graded = ApplyAnchoredTonalGrading(
                         exp2(vanilla_plus::LUT_TOP_STOP).xxx,
                         config.contrast, config.flare,
                         config.highlight_contrast, config.shadow_contrast,
                         config.highlights, config.shadows).x;
  config.white_clip = max(top_graded * config.anchor_out, config.anchor_out + 1e-6f);
  return config;
}

float3 ApplyToneMap(float3 bt709, Config config) {
  // 1. Per-cone CAM16 M16 tonal grading and C-infinity shoulder (emergent Bezold-Brucke).
  float3 m16_in = max(mul(BT709_TO_M16_D65, bt709), 0.f) / config.anchor_in;
  float source_relative_yf = max(dot(YF_AXIS_WEIGHTS, m16_in), 0.f);
  if (all(m16_in == 0.f) || source_relative_yf <= 0.f) return 0.f;

  float3 m16_graded = ApplyAnchoredTonalGrading(
                          m16_in, config.contrast, config.flare,
                          config.highlight_contrast, config.shadow_contrast,
                          config.highlights, config.shadows)
                      * config.anchor_out;
  float3 m16_out = renodx::tonemap::CInfinityRollOff(
      m16_graded, config.peak.xxx, config.anchor_out.xxx,
      config.shoulder_strength, config.white_clip.xxx);

  float yf_out = dot(YF_AXIS_WEIGHTS, m16_out);
  if (yf_out <= 0.f) return 0.f;
  float axis = yf_out / config.peak;
  if (axis >= 1.f) return config.peak.xxx;

  float effective_saturation = ComputeAnchoredSaturation(
      source_relative_yf, config.saturation, config.highlight_saturation, config.dechroma);

  // Cube-root opponent offset around Yf in M16: d = sat * ((M16 / Yf)^(1/3) - 1).
  float inv_yf_out = rcp(max(yf_out, FLOAT_MIN_NORMAL));
  float3 cbrt_m16 = select(m16_out > 0.f, pow(m16_out * inv_yf_out, 1.f / 3.f), 0.f);
  float3 d = effective_saturation * (cbrt_m16 - 1.f);
  if (renodx::math::Max(abs(d)) <= 1e-7f) {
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
    float min_d = renodx::math::Min(d);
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
    float3 sc0 = select(a1 >= 0.f, hi_weight, -1.f);
    float3 qa = sc0 * a2 - w2;
    float3 qb = sc0 * a1 - w1;
    float3 denom_q = qb + sqrt(max(mad(qb, qb, 4.f * qa), 0.f));
    float3 s_face = select(denom_q > 1e-12f, 2.f * rcp(denom_q), s_cap);
    float s = clamp(renodx::math::Min(s_face), 1e-6f, s_cap);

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

        float3 sc = select(q >= 0.f, hi_weight, -1.f);
        float3 fd_raw = max(q * sc, 0.f);
        float mx_raw = max(renodx::math::Max(fd_raw), 1e-12f);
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
    float headroom = max(config.peak / max(renodx::math::Max(bt2020), 1e-12f) - 1.f, 0.f);
    if (desired_boost > 0.f && headroom > 0.f) {
      bt2020 *= 1.f + (desired_boost * headroom) / (desired_boost + headroom);
    }
  }
  return clamp(bt2020, 0.f, config.peak);
}
}  // namespace photocurrent_drt

#endif  // SRC_GAMES_GTA6_TONEMAP_PHOTOCURRENT_DRT_HLSLI_
