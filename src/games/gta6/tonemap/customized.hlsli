#ifndef SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_

#include "../customtest37.hlsli"
#include "./vanilla_plus.hlsli"

#ifndef CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH
#define CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH 1.f
#endif

// Helmholtz-Kohlrausch luminance compensation when Stage 2 compresses OOG
// saturation (0 = constant Yf, 1 = full H-K).
#ifndef CUSTOMIZED_HK_COMPENSATION_STRENGTH
#define CUSTOMIZED_HK_COMPENSATION_STRENGTH 1.f
#endif

// Highlight-only warm red -> yellow shift in Stockman LMS^(1/3) (0 = disabled).
// Scales L - M shoulder desaturation as log_shoulder_factor^(1 + strength * warm_weight).
#ifndef CUSTOMIZED_RED_HIGHLIGHT_SHIFT
#define CUSTOMIZED_RED_HIGHLIGHT_SHIFT 1.f
#endif

// RenoDX (Customized): Unified Stockman-CVRL LMS^(1/3) opponent tonal grading,
// C-infinity shoulder, anchored saturation, and 6-face Yf-preserving BT.2020
// gamut compression. Takes BT.709 without the RRT and returns BT.2020 relative
// to Game Brightness (mid grey and contrast carry surround).
namespace customized {
static const float3 YF_AXIS_WEIGHTS = (renodx::color::STOCKMAN_SHARP_LMS_TO_XFYFZF_MAT[1]
                                       * renodx::tonemap::psychov::CUSTOM_PSYCHO37_WHITE_LMS)
                                      / dot(renodx::color::STOCKMAN_SHARP_LMS_TO_XFYFZF_MAT[1],
                                            renodx::tonemap::psychov::CUSTOM_PSYCHO37_WHITE_LMS);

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

// Helmholtz-Kohlrausch luminance ratio Y_HK,orig / Y_HK,final along the
// Stockman LMS^(1/3) opponent ray d (nit-independent fit to Hellwig et al. 2022,
// Chebyshev 2-harmonic f(h) with no trig).
float ComputeHKLuminanceRatio(float3 d, float final_s, float inv_denom_final) {
  float a = d.x - (12.f / 11.f) * d.y + (1.f / 11.f) * d.z;
  float b = (d.x + d.y - 2.f * d.z) * (1.f / 9.f);
  float r2 = mad(a, a, b * b);
  if (r2 <= 1e-16f) return 1.f;
  float inv_r = rsqrt(r2);
  float c1 = a * inv_r;
  float s1 = b * inv_r;
  float c2 = c1 * c1 - s1 * s1;
  float s2 = 2.f * s1 * c1;
  float fh = -0.160f * c1 + 0.132f * c2 - 0.405f * s1 + 0.080f * s2 + 0.792f;
  float et = 0.25f * (-0.41614684f * c1 - 0.90929743f * s1 + 3.8f);
  float ur = et * (r2 * inv_r);
  float ur3 = ur * ur * ur;
  float ur_final = ur * final_s;
  float3 v_orig = max(1.f + d, 0.f);
  float denom_orig = max(dot(YF_AXIS_WEIGHTS, v_orig * v_orig * v_orig), 1e-12f);
  float k = 0.45058f * fh;
  float l_orig = mad(k, pow(max(ur3 / denom_orig, 1e-30f), 0.587f / 3.f), 1.f);
  float l_final = mad(k, pow(max(ur_final * ur_final * ur_final * inv_denom_final, 1e-30f), 0.587f / 3.f), 1.f);
  float l_ratio = l_orig / max(l_final, 1e-6f);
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
  float unused_slope;
  config.white_clip = max(
      renodx::tonemap::psychov::custom_psycho37_ApplyAnchoredTonalGrading(
          exp2(vanilla_plus::LUT_TOP_STOP),
          config.contrast, config.flare,
          config.highlight_contrast, config.shadow_contrast,
          config.highlights, config.shadows, unused_slope)
          * config.anchor_out,
      config.anchor_out + 1e-6f);
  return config;
}

float3 ApplyToneMap(float3 bt709, Config config) {
  // 1. Stockman-CVRL LMS^(1/3) opponent response and saturation.
  float3 source_ratio = max(mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_BT709_TO_LMS_D65, bt709), 0.f)
                        / config.anchor_in;
  float source_relative_yf = max(dot(YF_AXIS_WEIGHTS, source_ratio), 0.f);
  if (all(source_ratio == 0.f) || source_relative_yf <= 0.f) return 0.f;

  float gain;
  float log_shoulder_factor;
  float axis = renodx::tonemap::psychov::custom_psycho37_ScalarResponse(
      source_relative_yf, config.anchor_out, config.peak, config.shoulder_strength, config.white_clip,
      config.contrast, config.flare, config.highlight_contrast, config.shadow_contrast,
      config.highlights, config.shadows, gain, log_shoulder_factor);
  if (axis <= 0.f) return 0.f;
  if (axis >= 1.f) return config.peak.xxx;

  float effective_saturation = ComputeAnchoredSaturation(
      source_relative_yf, config.saturation, config.highlight_saturation, config.dechroma);

  // Cube-root opponent offset around Yf: d = k * ((LMS / Yf)^(1/3) - 1).
  float inv_source_yf = rcp(max(source_relative_yf, renodx::tonemap::psychov::CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL));
  float3 cbrt_lms = select(source_ratio > 0.f, pow(source_ratio * inv_source_yf, 1.f / 3.f), 0.f);
  float3 d = (effective_saturation * gain) * (cbrt_lms - 1.f);
  if (CUSTOMIZED_RED_HIGHLIGHT_SHIFT > 0.f && log_shoulder_factor < 1.f) {
    float red_gap = max(d.x - d.y, 0.f);
    float warm_gap = max(d.x - d.z, 0.f);
    if (red_gap > 0.f && warm_gap > 0.f) {
      float warm_weight = warm_gap / (red_gap + warm_gap);
      d.y = d.x - red_gap * pow(max(log_shoulder_factor, 1e-12f),
                                (float)(CUSTOMIZED_RED_HIGHLIGHT_SHIFT) * warm_weight);
    }
  }
  if (renodx::math::Max(abs(d)) <= 1e-7f) {
    return (axis * config.peak).xxx;
  }

  // 2. Unified 6-face Yf-preserving cube-root gamut compression into BT.2020 [0, peak]^3.
  // Precomputes cubic coefficients of M * (1 + s * d)^3 - dot(W, (1 + s * d)^3) once so
  // Newton runs without matrix multiplies, decoupling the q = 16 corner-smoothed hull from
  // the p = 4 thresholdless radial roll-off.
  float3 bt2020;
  float final_s = 1.f;
  float inv_denom_final;
  if (CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH > 0.f) {
    float yf = axis;
    float hi_weight = yf * rcp(1.f - yf);
    // Keep all cones non-negative: 1 + s * d >= 0.
    float min_d = renodx::math::Min(d);
    float s_cap = (min_d < -1e-6f) ? min(16.f, -rcp(min_d)) : 16.f;

    float3 d2 = d * d;
    float3 d3 = d2 * d;
    float w1 = 3.f * dot(YF_AXIS_WEIGHTS, d);
    float w2 = 3.f * dot(YF_AXIS_WEIGHTS, d2);
    float w3 = dot(YF_AXIS_WEIGHTS, d3);
    float3 a1 = 3.f * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, d) - w1;
    float3 a2 = 3.f * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, d2) - w2;
    float3 a3 = mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, d3) - w3;

    // 2nd-order face-intersection seed along the cube-root opponent ray.
    float3 sc0 = select(a1 >= 0.f, hi_weight, -1.f);
    float3 qa = sc0 * a2 - w2;
    float3 qb = sc0 * a1 - w1;
    float3 denom_q = qb + sqrt(max(mad(qb, qb, 4.f * qa), 0.f));
    float3 s_face = select(denom_q > 1e-12f, 2.f * rcp(denom_q), s_cap);
    float s = clamp(renodx::math::Min(s_face), 1e-6f, s_cap);

    // Safeguarded Newton on sqrt(||face_distance||_16) == 1 (skipped far inside gamut).
    if (s < 8.f) {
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

    // Thresholdless p = 4 roll-off along the cube-root opponent ray: s / (s^4 + 1)^(1/4).
    float inv_m = rcp(max(s, 1.f));
    float2 terms = float2(inv_m, s * inv_m);
    float2 terms2 = terms * terms;
    float compressed_s = terms.y * rsqrt(sqrt(dot(terms2, terms2)));
    final_s = lerp(1.f, compressed_s, (float)(CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH));

    // 3. Reconstruct BT.2020 from the precomputed cubic: M * ps / D = 1 + Q / D.
    if (CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH == 1.f || final_s <= s_cap) {
      inv_denom_final = rcp(mad(final_s, mad(final_s, mad(final_s, w3, w2), w1), 1.f));
      float3 q_final = final_s * mad(final_s, mad(final_s, a3, a2), a1);
      bt2020 = (axis * config.peak) * mad(q_final, inv_denom_final, 1.f);
    } else {
      float3 v_final = max(1.f + final_s * d, 0.f);
      float3 ps_final = v_final * v_final * v_final;
      inv_denom_final = rcp(dot(YF_AXIS_WEIGHTS, ps_final));
      bt2020 = (axis * config.peak * inv_denom_final)
               * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, ps_final);
    }
  } else {
    float3 v_final = max(1.f + d, 0.f);
    float3 ps_final = v_final * v_final * v_final;
    inv_denom_final = rcp(dot(YF_AXIS_WEIGHTS, ps_final));
    bt2020 = (axis * config.peak * inv_denom_final)
             * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, ps_final);
  }

  if (CUSTOMIZED_HK_COMPENSATION_STRENGTH > 0.f && final_s < 1.f) {
    float hk_ratio = ComputeHKLuminanceRatio(d, final_s, inv_denom_final);
    float desired_boost = max(hk_ratio - 1.f, 0.f)
                          * (float)(CUSTOMIZED_HK_COMPENSATION_STRENGTH);
    float headroom = max(config.peak / max(renodx::math::Max(bt2020), 1e-12f) - 1.f, 0.f);
    if (desired_boost > 0.f && headroom > 0.f) {
      bt2020 *= 1.f + (desired_boost * headroom) / (desired_boost + headroom);
    }
  }
  return clamp(bt2020, 0.f, config.peak);
}
}  // namespace customized

#endif  // SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_
