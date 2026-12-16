// Copyright (c) 2026 OopyDoopy
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#ifndef RENODX_MOD_PRISM_HLSL_
#define RENODX_MOD_PRISM_HLSL_

#include "../../shaders/tonemap/neutwo.hlsl"
#include "../../shaders/math.hlsl"
#include "../../shaders/color/rgb.hlsl"

// Prism tone mapping. This file is intended to live directly in a RenoDX mod folder.
// Public entry points accept and return linear BT.709.
//
// Primary authoring resolves the gamut hull, white point, primary controls,
// matrices, and XYZ Y basis before shader execution. The primary authoring tool
// resolves an inward inset and its inverse outset; the shader consumes the data.

namespace renodx {
namespace tonemap {
namespace prism {

static const int CONTRAST_FUNCTION_ANCHORED = 0;
static const int CONTRAST_FUNCTION_POW = 1;
static const int SHOUDER_CINFINITY_ROLLOFF = 0;
static const int SHOULDER_CINFINITY_REINHARD = 1;
static const int GAMUT_COMPRESSION_BT709 = 0;
static const int GAMUT_COMPRESSION_P3 = 1;
static const int GAMUT_COMPRESSION_BT2020 = 2;
static const int GAMUT_CLIP_BT709 = 3;
static const int GAMUT_CLIP_P3 = 4;
static const int GAMUT_CLIP_BT2020 = 5;
static const int INPUT_GAMUT_OFF = 0;
static const int INPUT_GAMUT_CIE_LOCUS = 1;
static const int INPUT_GAMUT_BT709 = 2;
static const int INPUT_GAMUT_P3 = 3;
static const int INPUT_GAMUT_BT2020 = 4;

bool IsGamutClipMode(int mode) {
  return mode >= GAMUT_CLIP_BT709 && mode <= GAMUT_CLIP_BT2020;
}

float3 BT709ToCompressionTarget(float3 color, int mode);

// Override the complete formation data together when using custom primaries.
// Prism Default primaries: BT.2020, D65, good for BT.709-rendered games.
#define PRISM_DEFAULT_INSET float3x3( \
  0.579479914f, 0.374371692f, 0.046148397f, \
  0.080419268f, 0.831769730f, 0.087811001f, \
  0.036042467f, 0.131647981f, 0.832309538f)
#define PRISM_DEFAULT_OUTSET float3x3( \
  1.841297735f, -0.826391411f, -0.014906333f, \
  -0.172487462f, 1.300086474f, -0.127599012f, \
  -0.052453185f, -0.169850960f, 1.222304163f)
// Formation RGB to XYZ, corresponding to the default inset and outset.
#define PRISM_DEFAULT_INSET_TO_XYZ float3x3( \
  0.688188637f, 0.093439513f, 0.168827776f, \
  0.264387373f, 0.741796144f, -0.006183517f, \
  -0.034824251f, -0.022460100f, 1.146342119f)

// Prism High Integration primaries: BT.2020, D65, ideal for extremely wide colors.
#define PRISM_HIGH_INTEGRATION_INSET float3x3( \
  0.549737516f, 0.371638297f, 0.078624190f, \
  0.139220197f, 0.719788111f, 0.140991690f, \
  0.089362351f, 0.175562933f, 0.735074705f)
#define PRISM_HIGH_INTEGRATION_OUTSET float3x3( \
  2.094701286f, -1.077278804f, -0.017422490f, \
  -0.372709243f, 1.649163258f, -0.276454015f, \
  -0.165634190f, -0.262917185f, 1.428551392f)
#define PRISM_HIGH_INTEGRATION_INSET_TO_XYZ float3x3( \
  0.700666760f, 0.098003586f, 0.151785581f, \
  0.166907707f, 0.931377814f, -0.098285521f, \
  -0.161373328f, -0.074164267f, 1.324595363f)

// Prism Low Integration primaries: BT.709, D65, with the authored inset and inverse.
#define PRISM_LOW_INTEGRATION_INSET float3x3( \
  0.867543565f, 0.121725161f, 0.010731281f, \
  0.036333326f, 0.900352695f, 0.063313977f, \
  0.017961372f, 0.064719802f, 0.917318811f)
#define PRISM_LOW_INTEGRATION_OUTSET float3x3( \
  1.159292753f, -0.156534887f, -0.002757875f, \
  -0.045411797f, 1.122345615f, -0.076933818f, \
  -0.019495344f, -0.076120105f, 1.095615466f)
#define PRISM_LOW_INTEGRATION_INSET_TO_XYZ float3x3( \
  0.458324583f, 0.323041452f, 0.169089893f, \
  0.212626350f, 0.763885721f, 0.023487929f, \
  -0.001533722f, 0.058397184f, 1.032194306f)

struct Config {
  // Display and tonal reference values.
  float tone_map_peak;
  float3 anchor_in;
  float3 anchor_out;

  // Resolved formation data: outset is the inverse of inset.
  float3x3 inset_matrix;
  float3x3 outset_matrix;

  // Precomputed by the primary authoring tool or supplied by the integration.
  float3 y_weights;

  // Tone-map shoulder configuration.
  float cinfinite_rolloff_compression_strength;
  int contrast_function;

  // Grading controls.
  float highlight_intensity;
  float shadow_brightness;
  float contrast;
  float saturation;
  float highlight_saturation;
  float blowout;
  float deep_shadow;
  float highlight_definition;
  float shadow_softness;

  int output_gamut_mode;
  float tone_map_white_clip;
  int shoulder_mode;
  bool gamut_expansion_guard;
  int input_gamut_mode;
};

namespace config {

// Supply all formation arguments together to override Prism Default primaries.
Config CreateResolved(
    float tone_map_peak,
    float3 anchor_in = 0.18f,
    float3 anchor_out = 0.18f,
    float3x3 inset_matrix = PRISM_DEFAULT_INSET,
    float3x3 outset_matrix = PRISM_DEFAULT_OUTSET,
    float3x3 inset_to_xyz = PRISM_DEFAULT_INSET_TO_XYZ,
    float cinfinite_rolloff_compression_strength = 1.5f,
    int contrast_function = CONTRAST_FUNCTION_POW,
    float highlight_intensity = 1.f,
    float shadow_brightness = 1.f,
    float contrast = 1.f,
    float saturation = 1.f,
    float highlight_saturation = 1.f,
    float blowout = 0.f,
    float deep_shadow = 0.f,
    float highlight_definition = 1.f,
    float shadow_softness = 1.f,
    float tone_map_white_clip = 100.f,
    int shoulder_mode = SHOULDER_CINFINITY_REINHARD,
    // Clip to BT.709 (default) for SDR or Display P3 for HDR.
    int output_gamut_mode = GAMUT_CLIP_BT709,
    bool gamut_expansion_guard = true,
    int input_gamut_mode = INPUT_GAMUT_BT709) {
  const Config config = {
      tone_map_peak,
      anchor_in,
      anchor_out,
      inset_matrix,
      outset_matrix,
      inset_to_xyz[1],
      cinfinite_rolloff_compression_strength,
      contrast_function,
      highlight_intensity,
      shadow_brightness,
      contrast,
      saturation,
      highlight_saturation,
      blowout,
      deep_shadow,
      highlight_definition,
      shadow_softness,
      output_gamut_mode,
      tone_map_white_clip,
      shoulder_mode,
      gamut_expansion_guard,
      input_gamut_mode
  };
  return config;
}

}  // namespace config

float ComputeCInfinityTransition(float position) {
  position = saturate(position);
  return 1.f / (1.f + exp2((1.f - 2.f * position) / (position * (1.f - position))));
}

float3 ComputeCInfinityTransition(float3 position) {
  position = saturate(position);
  return 1.f / (1.f + exp2((1.f - 2.f * position) / (position * (1.f - position))));
}

// XYZ Y of a color already expressed in the configured inset Prism basis.
float XYZY(float3 color, Config config) {
  return dot(color, config.y_weights);
}

// The authored white maps to equal formation RGB. Scale it to the requested Y.
float3 YNeutral(float y, Config config) {
  const float neutral = y / dot(config.y_weights, 1.f.xxx);
  return neutral.xxx;
}

// Scales the residual orthogonal to the XYZ Y functional.
// dot(result, y_weights) == dot(color, y_weights), apart from FP error.
float3 ApplyYChromaScale(float3 color, float chroma_scale, Config config) {
  const float y = XYZY(color, config);
  const float3 neutral = YNeutral(y, config);
  const float3 direction = color - neutral;
  // Outside the hull retain original chroma rather than abruptly applying
  // the full increase at the boundary.
  if (chroma_scale > 1.f && all(neutral >= 0.f.xxx)) {
    float boundary = 1e30f;
    [unroll] for (int i = 0; i < 3; ++i) {
      if (direction[i] < 0.f) boundary = min(boundary, neutral[i] / -direction[i]);
    }
    if (boundary < 1e29f) {
      const float headroom = max(boundary - 1.f, 0.f);
      chroma_scale = 1.f + (headroom > 0.f ? renodx::tonemap::Neutwo(chroma_scale - 1.f, headroom) : 0.f);
    }
  }
  if (chroma_scale > 1.f && IsGamutClipMode(config.output_gamut_mode)) {
    const float peak = max(config.tone_map_peak, 1e-6f);
    const float3 origin = BT709ToCompressionTarget(mul(config.outset_matrix, neutral), config.output_gamut_mode);
    const float3 delta = BT709ToCompressionTarget(mul(config.outset_matrix, direction), config.output_gamut_mode);
    if (all(origin >= 0.f)) {
      float boundary = 1e30f;
      [unroll] for (int i = 0; i < 3; ++i) {
        if (delta[i] < 0.f) boundary = min(boundary, origin[i] / -delta[i]);
        else if (delta[i] > 0.f) boundary = min(boundary, max(peak - origin[i], 0.f) / delta[i]);
      }
      chroma_scale = min(chroma_scale, max(1.f, boundary));
    }
  }
  return mad(direction, chroma_scale, neutral);
}

// Monotonic and C-infinity continuous anchored tonal grading.
//
// IMPORTANT:
// This function operates in the inset Prism basis.
float3 ApplyAnchoredTonalGrading(
    float3 color,
    float3 anchor_in = 0.18f,
    float3 anchor_out = 0.18f,
    float contrast = 1.f,
    float deep_shadow = 0.f,
    float highlight_definition = 1.f,
    float shadow_softness = 1.f,
    float highlight_intensity = 1.f,
    float shadow_brightness = 1.f,
    int contrast_function = CONTRAST_FUNCTION_POW) {
  [branch]
  if (contrast == 1.f
      && deep_shadow == 0.f
      && highlight_definition == 1.f
      && shadow_softness == 1.f
      && highlight_intensity == 1.f
      && shadow_brightness == 1.f
      && all(anchor_in == anchor_out)) {
    return color;
  }

  float3 ax = abs(color);
  float3 normalized = ax / anchor_in;
  float3 contrasted_normalized = normalized;

  if (contrast_function == CONTRAST_FUNCTION_POW) {
    float3 exponent = max(contrast, 0.f);
    [branch]
    if (deep_shadow > 0.f) {
      float3 shadow_distance = saturate(1.f - normalized);
      float3 flat_shadow_weight = exp2(-normalized / shadow_distance);
      exponent *= mad(flat_shadow_weight, deep_shadow / (normalized + deep_shadow), 1.f);
    }
    contrasted_normalized = pow(max(normalized, 1e-30f), exponent);
  } else {
    // Anchored contrast uses a bounded highlight response.
    [branch]
    if (contrast != 1.f || deep_shadow > 0.f) {
      float3 exponent = contrast;
      [branch]
      if (deep_shadow > 0.f) {
        float3 shadow_distance = saturate(1.f - normalized);
        float3 flat_shadow_weight = exp2(-normalized / shadow_distance);
        exponent *= mad(flat_shadow_weight, deep_shadow / (normalized + deep_shadow), 1.f);
      }
      float3 input_stops = log2(normalized);
      float3 highlight_stops = max(input_stops, 0.f);
      float3 output_highlight_stops = highlight_stops;
      [branch]
      if (contrast != 1.f) {
        float3 contrast_displacement = (contrast - 1.f) * highlight_stops;
        float3 displacement_magnitude = abs(contrast_displacement);
        output_highlight_stops += contrast_displacement
            / mad(displacement_magnitude, exp2(-1.f / displacement_magnitude), 1.f);
      }
      contrasted_normalized = exp2(mad(exponent, min(input_stops, 0.f), output_highlight_stops));
    }
  }

  // Broad highlight contrast.
  [branch]
  if (highlight_definition != 1.f) {
    float3 highlight_distance = max(contrasted_normalized - 1.f, 0.f);
    float3 highlight_distance_squared = highlight_distance * highlight_distance;
    float3 flat_highlight_distance =
        (1.f + highlight_distance_squared)
        * exp2(-1.f / highlight_distance_squared);

    contrasted_normalized +=
        highlight_distance
        * (pow(1.f + flat_highlight_distance, 0.5f * (highlight_definition - 1.f)) - 1.f);
  }

  // Broad shadow contrast.
  [branch]
  if (shadow_softness != 1.f) {
    float3 shadow_distance = saturate(1.f - contrasted_normalized);
    float3 shadow_distance_squared = shadow_distance * shadow_distance;
    float3 flat_shadow_distance =
        shadow_distance_squared
        * shadow_distance
        * exp2(1.f - 1.f / shadow_distance_squared);

    contrasted_normalized *=
        pow(1.f + flat_shadow_distance, shadow_softness - 1.f);
  }

  // Mirror offsets about the anchor:
  // start at one stop and reach full strength at eight stops.
  [branch]
  if (highlight_intensity != 1.f || shadow_brightness != 1.f) {
    float3 tonal_stops = log2(contrasted_normalized);
    float3 tonal_displacement = 0.f;

    [branch]
    if (highlight_intensity != 1.f) {
      float highlight_adjustment = highlight_intensity - 1.f;
      float highlight_displacement =
          highlight_adjustment * mad(1.5f, abs(highlight_adjustment), 0.5f);
      float3 highlight_weight =
          ComputeCInfinityTransition((tonal_stops - 1.f) / 7.f);
      tonal_displacement =
          mad(highlight_displacement, highlight_weight, tonal_displacement);
    }

    [branch]
    if (shadow_brightness != 1.f) {
      float shadow_adjustment = shadow_brightness - 1.f;
      float shadow_displacement =
          shadow_adjustment * mad(1.5f, abs(shadow_adjustment), 0.5f);
      float3 shadow_weight =
          ComputeCInfinityTransition((-1.f - tonal_stops) / 7.f);
      tonal_displacement =
          mad(shadow_displacement, shadow_weight, tonal_displacement);
    }

    contrasted_normalized *= exp2(tonal_displacement);
  }

  return renodx::math::CopySign(contrasted_normalized * anchor_out, color);
}

float3 ApplyAnchoredPowContrast(
    float3 color,
    float3 anchor_in,
    float3 anchor_out,
    float contrast,
    float deep_shadow = 0.f) {
  float3 normalized = color / max(anchor_in, renodx::math::FLT_MIN);
  float3 magnitude = abs(normalized);
  float3 exponent = max(contrast, 0.f);
  if (deep_shadow > 0.f) {
    float3 shadow_distance = saturate(1.f - magnitude);
    float3 weight = exp2(-magnitude / max(shadow_distance, 1e-9f));
    exponent *= 1.f + weight * deep_shadow / (magnitude + deep_shadow);
  }
  return sign(normalized) * pow(max(magnitude, 1e-30f), exponent) * anchor_out;
}

// White-clip C-infinity rolloff: maps white_clip to peak, compressing when the
// clip is above the peak and stretching when it is below. At the endpoints use
// explicit branches to avoid zero/infinity indeterminacies.
float ApplyAnchoredCInfinityShoulder(float color, float peak, float anchor, float compression_strength, float white_clip) {
  const float magnitude = abs(color);
  peak = max(peak, anchor + 1e-6f);
  const float clip = max(white_clip, anchor + 1e-6f);
  if (magnitude <= anchor) return color;
  if (magnitude >= clip) return sign(color) * peak;
  const float shoulder_range = peak - anchor;
  const float clip_range = clip - anchor;
  const float distance = magnitude - anchor;
  const float remaining = clip_range - distance;
  const float clip_gap = abs(clip - peak);
  const float inverse_position = clip_gap > 0.f ? shoulder_range * remaining / (clip_gap * distance) : 0.f;
  const float strength = max(compression_strength, 1.f);
  const float weight = exp2(-inverse_position / strength);
  const float denominator = weight + inverse_position;
  if (distance <= 0.5f * shoulder_range) {
    return sign(color) * mad(peak - clip, distance * weight / (clip_range * denominator), magnitude);
  }
  // Near the clip, measure down from the peak to keep precision.
  const float exponent = log(2.f) * inverse_position / strength;
  const float one_minus_weight = exponent < 0.01f
                                     ? exponent * (1.f + exponent * (-0.5f + exponent * (1.f / 6.f - exponent / 24.f)))
                                     : 1.f - weight;
  const float deficit = peak < clip ? inverse_position - one_minus_weight : denominator + sign(peak - clip);
  return sign(color) * (peak - shoulder_range * (remaining / clip_range) * (deficit / denominator));
}
float3 ApplyAnchoredCInfinityShoulder(float3 color, float peak, float3 anchor, float compression_strength, float white_clip) {
  return float3(ApplyAnchoredCInfinityShoulder(color.x, peak, anchor.x, compression_strength, white_clip),
                ApplyAnchoredCInfinityShoulder(color.y, peak, anchor.y, compression_strength, white_clip),
                ApplyAnchoredCInfinityShoulder(color.z, peak, anchor.z, compression_strength, white_clip));
}

// Reinhard core, smoothly joined to identity and a finite white-clip plateau.
float ApplyReinhardCInfinityShoulder(float color, float peak, float anchor, float white_clip) {
  const float magnitude = abs(color);
  peak = max(peak, anchor + 1e-6f);
  const float clip = max(white_clip, peak + max(peak * 1e-6f, 1e-6f));
  if (magnitude <= anchor) return color;
  if (magnitude >= clip) return sign(color) * peak;
  const float range = peak - anchor, length = clip - anchor, distance = magnitude - anchor;
  const float t = distance / length;
  const float q = log(2.f) * (2.f * t - 1.f) / (t * (1.f - t));
  const float log_warp = log(distance / range) + max(q, 0.f) + log(1.f + exp(-abs(q)));
  const float log_base = max(log_warp, 0.f) + log(1.f + exp(-abs(log_warp)));
  const float reinhard = range * (1.f - exp(-log_base));
  const float start_position = distance / min(range / 16.f, length * .25f);
  const float start = start_position >= 1.f ? 1.f : ComputeCInfinityTransition(start_position);
  return sign(color) * (anchor + lerp(distance, reinhard, start));
}
float3 ApplyReinhardCInfinityShoulder(float3 color, float peak, float3 anchor, float white_clip) {
  return float3(ApplyReinhardCInfinityShoulder(color.x, peak, anchor.x, white_clip),
                ApplyReinhardCInfinityShoulder(color.y, peak, anchor.y, white_clip),
                ApplyReinhardCInfinityShoulder(color.z, peak, anchor.z, white_clip));
}

// Post-shoulder chroma grading, driven by the original scene luminance.

float3 ApplyChromaScale(
    float3 color,
    float chroma_scale,
    Config config) {
  if (abs(chroma_scale - 1.f) <= 1e-5f) return color;

  return ApplyYChromaScale(color, chroma_scale, config);
}

// Compute highlight weight with smootherstep on anchor-relative XYZ luminance (Y).
// Start three quarters of a stop below the anchor; keep the full-strength point fixed.
float ComputePrismYHighlightRolloff(float3 color, Config config) {
  const float onset_offset = 0.75f;
  const float luminance = max(0.f, XYZY(color, config));
  const float anchor_luminance = max(XYZY(config.anchor_in, config), 0.000001f);
  const float relative_luminance = max(luminance / anchor_luminance, exp2(-onset_offset));
  const float position = saturate((log2(relative_luminance) + onset_offset) / (2.75f * log2(10.f) + onset_offset));
  return position * position * position
         * mad(position, mad(6.f, position, -15.f), 10.f);
}

float ComputeHighlightSaturationScale(float highlight_rolloff, Config config) {
  const float highlight_weight = highlight_rolloff * highlight_rolloff
                                 * mad(0.5f, highlight_rolloff, 0.5f);
  return mad(config.highlight_saturation - 1.f,
             highlight_weight * (2.f / 3.f),
             1.f);
}

float3 ApplyChromaGrading(float3 color, float highlight_rolloff, Config config) {
  const float strength = saturate(config.blowout * highlight_rolloff);
  const float availability = lerp(1.f, 1.f / (1.f + config.tone_map_peak / max(config.anchor_out.x, 1e-9f)), strength);
  const float amount = config.saturation * ComputeHighlightSaturationScale(highlight_rolloff, config) * availability;
  return ApplyChromaScale(color, amount, config);
}

// Smoothly limit gamut demand to one, avoiding cancellation near zero.
float GamutSmoothUnitLimit(float demand) {
  const float sharpness = 16.f;
  const float zero_offset = 1.f - log2(1.f + exp2(sharpness)) / sharpness;
  float near_zero = 0.f;
  if (!(demand >= 1e-3f)) {
    const float origin_slope = rcp(1.f + exp2(-sharpness));
    near_zero = demand * origin_slope
        * (1.f - 0.5f * sharpness * log(2.f) * (1.f - origin_slope) * demand)
        / (1.f - zero_offset);
    if (demand <= 1e-4f) return near_zero;
  }
  const float limited = 1.f
      - log2(1.f + exp2(sharpness * (1.f - demand))) / sharpness;
  const float mapped_demand = (limited - zero_offset) / (1.f - zero_offset);
  if (demand >= 1e-3f) return mapped_demand;
  const float transition_position = (demand - 1e-4f) / 9e-4f;
  const float transition = rcp(
      1.f + exp2((1.f - 2.f * transition_position)
                 / (transition_position * (1.f - transition_position))));
  return lerp(near_zero, mapped_demand, transition);
}

float3 BT709ToCompressionTarget(float3 color, int mode) {
  if (IsGamutClipMode(mode)) mode -= GAMUT_CLIP_BT709;
  if (mode == GAMUT_COMPRESSION_P3) return mul(renodx::color::BT709_TO_DISPLAYP3_MAT, color);
  if (mode == GAMUT_COMPRESSION_BT2020) return mul(renodx::color::BT709_TO_BT2020_MAT, color);
  return color;
}

float3 CompressionTargetToBT709(float3 color, int mode) {
  if (IsGamutClipMode(mode)) mode -= GAMUT_CLIP_BT709;
  if (mode == GAMUT_COMPRESSION_P3) return mul(renodx::color::DISPLAYP3_TO_BT709_MAT, color);
  if (mode == GAMUT_COMPRESSION_BT2020) return mul(renodx::color::BT2020_TO_BT709_MAT, color);
  return color;
}

// Post-shoulder compression along a Prism RGB ray against the target cube.
float3 CompressOutputGamut(float3 color, Config config) {
  const float peak = max(config.tone_map_peak, 1e-6f);
  const float3 target = BT709ToCompressionTarget(mul(config.outset_matrix, color), config.output_gamut_mode);
  const float y = XYZY(color, config);
  const float3 visible = clamp(target, 0.f, peak);
  const float visible_y = max(XYZY(mul(config.inset_matrix, CompressionTargetToBT709(visible, config.output_gamut_mode)), config), 0.f);
  // Magic numbers, not color-space standards: 0.85 is the recovery
  // floor as a fraction of clipped target XYZ Y (not display peak).
  // 0.15 is the smooth join's half-width, also relative to clipped Y.
  // These values are independent and need not sum to 1.
  const float floor_y = 0.85f * visible_y;
  const float width = 0.15f * visible_y;
  float recovered_y = max(y, floor_y);
  if (width > 0.f) {
    const float overlap = max(width - abs(y - floor_y), 0.f) / width;
    recovered_y += 0.25f * width * overlap * overlap;
  }
  const float3 neutral = YNeutral(recovered_y, config);
  const float3 origin = BT709ToCompressionTarget(mul(config.outset_matrix, neutral), config.output_gamut_mode);
  if (any(origin < 0.f)) return color;
  const float3 delta = target - origin;
  float demand = 0.f;
  [unroll] for (int i = 0; i < 3; ++i) {
    if (delta[i] == 0.f) continue;
    const float room = delta[i] < 0.f ? origin[i] : peak - origin[i];
    if (room <= 0.f) return neutral;
    // The first cube face hit sets the limit; do not round off cube corners.
    demand = max(demand, abs(delta[i]) / room);
  }
  if (demand == 0.f) return color;
  const float scale = GamutSmoothUnitLimit(demand) / demand;
  return scale == 1.f ? color : neutral + (color - neutral) * scale;
}

float3 ApplyTonalGradingRaw(float3 color, Config config) {
  return ApplyAnchoredTonalGrading(
      color,
      config.anchor_in,
      config.anchor_out,
      config.contrast,
      config.deep_shadow,
      config.highlight_definition,
      config.shadow_softness,
      config.highlight_intensity,
      config.shadow_brightness,
      config.contrast_function);
}

float3 ApplyShoulder(float3 color, Config config) {
  if (config.shoulder_mode == SHOULDER_CINFINITY_REINHARD) {
    return ApplyReinhardCInfinityShoulder(color, config.tone_map_peak, config.anchor_out,
        config.tone_map_white_clip);
  }
  return ApplyAnchoredCInfinityShoulder(color, config.tone_map_peak, config.anchor_out,
      config.cinfinite_rolloff_compression_strength, config.tone_map_white_clip);
}

float3 ApplyGamutExpansionGuard(float3 target_rgb, float3 reference_lum, Config config) {
  if (!config.gamut_expansion_guard) return target_rgb;
  const float3 origin = BT709ToCompressionTarget(mul(config.outset_matrix, reference_lum), config.output_gamut_mode);
  const float3 delta = BT709ToCompressionTarget(mul(config.outset_matrix, target_rgb - reference_lum), config.output_gamut_mode);
  const float floor_eps = max(max(origin.x, max(origin.y, origin.z)), 1e-6f) * 1e-5f;
  float demand = 0.f;
  [unroll] for (int i = 0; i < 3; ++i) {
    if (delta[i] < 0.f) {
      demand = max(demand, -delta[i] / (max(origin[i], 0.f) + floor_eps));
    }
  }
  if (demand <= 0.f) return target_rgb;
  return lerp(reference_lum, target_rgb, GamutSmoothUnitLimit(demand) / demand);
}

// Apply only tonal grading, with the guard before the shoulder for split pipelines.
float3 ApplyGradingOnly(float3 color, Config config) {
  const float3 graded_rgb = ApplyTonalGradingRaw(color, config);
  if (!config.gamut_expansion_guard) return graded_rgb;
  const float y = XYZY(color, config);
  if (y <= 1e-9f) return graded_rgb;
  const float3 graded_lum = color * (ApplyTonalGradingRaw(y.xxx, config).x / y);
  return ApplyGamutExpansionGuard(graded_rgb, graded_lum, config);
}

// Tonal grading, shoulder, then chroma, all in the formation basis.
float3 ApplyWithShoulder(float3 color, Config config) {
  const float highlight_rolloff = ComputePrismYHighlightRolloff(color, config);
  const float3 shouldered_rgb = ApplyShoulder(ApplyTonalGradingRaw(color, config), config);
  float3 guarded = shouldered_rgb;
  if (config.gamut_expansion_guard) {
    const float y = XYZY(color, config);
    if (y > 1e-9f) {
      const float graded_y = ApplyTonalGradingRaw(y.xxx, config).x;
      const float3 graded_lum = color * (graded_y / y);
      // A stretching shoulder adds saturation per channel, so scale by its gain on Y instead.
      const float3 reference = config.tone_map_white_clip < config.tone_map_peak
                                   ? graded_lum * (ApplyShoulder(graded_y.xxx, config).x / graded_y)
                                   : ApplyShoulder(graded_lum, config);
      guarded = ApplyGamutExpansionGuard(shouldered_rgb, reference, config);
    }
  }
  return ApplyChromaGrading(guarded, highlight_rolloff, config);
}

float3 Apply(float3 color, Config config) {
  return ApplyWithShoulder(color, config);
}

float3 ConditionInputGamut(float3 bt709, Config config) {
  if (config.input_gamut_mode == INPUT_GAMUT_OFF) return bt709;
  static const float3 kBT709Y = float3(0.2126390059f, 0.7151686788f, 0.0721923154f);
  const float y = dot(bt709, kBT709Y);
  if (y <= 0.f) return 0.f;
  if (config.input_gamut_mode == INPUT_GAMUT_CIE_LOCUS) {
    static const float3x3 kBT709ToXYZ = float3x3(
        0.4123907993f, 0.3575843394f, 0.1804807884f,
        0.2126390059f, 0.7151686788f, 0.0721923154f,
        0.0193308187f, 0.1191947798f, 0.9505321522f);
    static const float3 kCieLocusNormals[25] = {
    float3(1.07748291, .00981379, -.03114051),
    float3(1.09810637, .07527688, -.10924910),
    float3(1.03502796, .18294270, -.15305999),
    float3(.91046561, .30881498, -.15992946),
    float3(.79799822, .40449214, -.14962868),
    float3(.67213360, .50864204, -.13541560),
    float3(.56187122, .59593166, -.11933756),
    float3(.56148962, .59622233, -.11927142),
    float3(.40781343, .70961735, -.08927537),
    float3(.06267833, .96111680, -.01899789),
    float3(-.33196076, 1.24711291, .06280766),
    float3(-.49225580, 1.36321273, .09609657),
    float3(0.0, 0.0, .91822495),
    float3(.00121746, -.00295193, .91987297),
    float3(.00124048, -.00298315, .91988155),
    float3(.00759785, -.00807105, .91900510),
    float3(.02801644, -.02024436, .91236298),
    float3(.08454220, -.04463241, .88542483),
    float3(.18201353, -.07304266, .82644545),
    float3(.26849517, -.08896964, .76559467),
    float3(.31617891, -.09642303, .73082342),
    float3(.47086232, -.10889139, .60727496),
    float3(.70881399, -.10701674, .39788549),
    float3(.90426687, -.08060544, .20305594),
    float3(1.02142474, -.03845388, .06210386)
    };
    const float3 xyz = mul(kBT709ToXYZ, bt709);
    float t = 1.f;
    for (int i = 0; i < 25; i++) {
      const float d = dot(kCieLocusNormals[i], xyz);
      if (d < 0.f) t = min(t, y / (y - d));
    }
    return lerp(y.xxx, bt709, t);
  }
  const int target_mode = config.input_gamut_mode - INPUT_GAMUT_BT709;
  const float3 clamped = CompressionTargetToBT709(max(BT709ToCompressionTarget(bt709, target_mode), 0.f), target_mode);
  const float y_clamped = dot(clamped, kBT709Y);
  return y_clamped > 0.f ? clamped * (y / y_clamped) : 0.f;
}

// Public BT.709 -> formation -> grade -> tone map -> output BT.709 path.
//
// Matrices follow RenoDX's convention:
//   formation = mul(inset_matrix, bt709);
//   bt709     = mul(outset_matrix, formation);
//
// outset_matrix is the inverse of inset_matrix.
//
// Output gamut handling defaults to BT.709 clip; the return value is linear BT.709.
float3 BT709(float3 bt709, Config config) {
  bt709 = ConditionInputGamut(bt709, config);
  float3 color = mul(config.inset_matrix, bt709);
  color = ApplyWithShoulder(color, config);
  if (!IsGamutClipMode(config.output_gamut_mode)) {
    color = CompressOutputGamut(color, config);
  }
  const float3 target = BT709ToCompressionTarget(mul(config.outset_matrix, color), config.output_gamut_mode);
  const float3 output709 = CompressionTargetToBT709(clamp(target, 0.f, max(config.tone_map_peak, 1e-6f)), config.output_gamut_mode);
  return renodx::math::ZeroNaN(output709);
}


}  // namespace prism
}  // namespace tonemap
}  // namespace renodx

#endif  // RENODX_MOD_PRISM_HLSL_
