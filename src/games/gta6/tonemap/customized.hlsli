#ifndef SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_

#include "../customtest37.hlsli"
#include "./vanilla_plus.hlsli"

#ifndef CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH
#define CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH 1.f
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
  float3 cbrt_lms = select(source_ratio > 0.f, pow(source_ratio, 1.f / 3.f), 0.f)
                    * rcp(pow(max(source_relative_yf, renodx::tonemap::psychov::CUSTOM_PSYCHO37_FLOAT_MIN_NORMAL),
                              1.f / 3.f));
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
  float final_s = 1.f;
  if (CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH > 0.f) {
    float yf = axis;
    float inv_hi = rcp(1.f - yf);
    float inv_lo = -rcp(yf);
    // Keep all cones non-negative: 1 + s * d >= 0.
    float min_d = renodx::math::Min(d);
    float s_cap = (min_d < -1e-6f) ? min(16.f, -rcp(min_d)) : 16.f;

    // Linearized seed at s = 0 along the cube-root opponent ray.
    float3 dc0 = (3.f * yf) * (mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, d)
                               - dot(YF_AXIS_WEIGHTS, d));
    float3 sc0 = select(dc0 >= 0.f, inv_hi, inv_lo);
    float3 fd0 = max(dc0 * sc0, 0.f);
    float mx0 = max(renodx::math::Max(fd0), 1e-12f);
    float3 u0 = fd0 / mx0;
    float3 u0_2 = u0 * u0;
    float3 u0_4 = u0_2 * u0_2;
    float slope0 = mx0 * sqrt(sqrt(sqrt(dot(u0_4, u0_4))));
    float s = clamp(rcp(max(slope0, 1e-12f)), 1e-6f, s_cap);

    // Safeguarded Newton on H(s) = log(0.5 * (1 + ||face_distance||_8)) == 0.
    float lo = 0.f;
    float hi = s_cap;
    bool has_hi = false;
    [loop]
    for (int i = 0; i < 6; ++i) {
      float3 v = max(1.f + s * d, 0.f);
      float3 v2 = v * v;
      float3 ps = v2 * v;
      float denom = dot(YF_AXIS_WEIGHTS, ps);
      float3 c = (yf / denom) * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, ps);
      float3 dps = (3.f * v2) * d;
      float d_denom = dot(YF_AXIS_WEIGHTS, dps);
      float3 dc = (yf / denom) * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, dps)
                  - (d_denom / denom) * c;

      float3 delta = c - yf;
      float3 scale = select(delta >= 0.f, inv_hi, inv_lo);
      float3 fd = max(delta * scale, 0.f);
      float mx = max(renodx::math::Max(fd), 1e-12f);
      float3 u = fd / mx;
      float3 u2 = u * u;
      float3 u4 = u2 * u2;
      float sum_p8 = dot(u4, u4);
      float norm_p8 = sqrt(sqrt(sqrt(sum_p8)));
      float dist = mx * norm_p8;
      float ddist = dot(u4 * u2 * u, dc * scale) / max(sum_p8 / norm_p8, 1e-12f);

      if (abs(dist - 1.f) <= 1e-6f || (s >= s_cap && dist < 1.f)) break;

      if (dist < 1.f) {
        lo = max(lo, s);
        if (ddist > 1e-6f) {
          float s_cand = s - (1.f + dist) * log(0.5f * (1.f + dist)) / ddist;
          s = has_hi
                  ? ((s_cand >= lo && s_cand <= hi) ? s_cand : 0.5f * (lo + hi))
                  : min(s_cand, min(s * 2.f, s_cap));
        } else {
          s = has_hi ? 0.5f * (lo + hi) : min(s * 1.5f, s_cap);
        }
      } else {
        hi = min(hi, s);
        has_hi = true;
        if (ddist > 1e-6f) {
          float s_cand = s - (1.f + dist) * log(0.5f * (1.f + dist)) / ddist;
          s = (s_cand >= lo && s_cand <= hi) ? s_cand : 0.5f * (lo + hi);
        } else {
          s = 0.5f * (lo + hi);
        }
      }
      s = clamp(s, 1e-6f, s_cap);
    }

    // Thresholdless p = 8 roll-off along the cube-root opponent ray: s / (s^8 + 1)^(1/8).
    float inv_m = rcp(max(s, 1.f));
    float2 terms = float2(inv_m, s * inv_m);
    float2 terms2 = terms * terms;
    float2 terms4 = terms2 * terms2;
    float compressed_s = terms.y * rsqrt(sqrt(sqrt(dot(terms4, terms4))));
    final_s = lerp(1.f, compressed_s, (float)(CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH));
  }

  // 3. Reconstruct BT.2020 once from the final cube-root opponent point.
  // Because dot(YF_AXIS_WEIGHTS, LMS / Yf) == 1, max(d.x, d.y) >= 0 so denom_final >= 0.3017.
  float3 v_final = max(1.f + final_s * d, 0.f);
  float3 ps_final = v_final * v_final * v_final;
  float3 bt2020 = (axis * config.peak / dot(YF_AXIS_WEIGHTS, ps_final))
                  * mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_D65_TO_BT2020, ps_final);
  return clamp(bt2020, 0.f, config.peak);
}
}  // namespace customized

#endif  // SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_
