// Tone mapping helpers for the scene, sky, water, and final tonemap ports: the
// native in-scene curves, the color LUT with grading controls, and the final
// output tone map.
#include "../common.hlsli"
#include "uncharted2extended.hlsli"

// Native Uncharted 2 filmic curve normalized to white point W. With RenoDX tone
// mapping on, the curve continues linearly past its inflection point instead.
float3 ApplyUnchartedFilmicTonemap(float3 untonemapped, float A, float B, float C, float D, float E, float F, float W) {
  [branch]
  if (RENODX_TONE_MAP_TYPE != 0.f) {
    float coeffs[6] = { A, B, C, D, E, F };
    float white_precompute = 1.f / renodx::tonemap::ApplyCurve(W, A, B, C, D, E, F);
    Uncharted2::Config::Uncharted2ExtendedConfig uc2_config = Uncharted2::Config::CreateUncharted2ExtendedConfig(coeffs, white_precompute);
    return Uncharted2::ApplyExtended(untonemapped, uc2_config);
  }

  return renodx::tonemap::ApplyCurve(untonemapped, A, B, C, D, E, F)
         / renodx::tonemap::ApplyCurve(W, A, B, C, D, E, F);
}

// Native TppTonemap curve: linear up to the shoulder start, then a hyperbolic
// shoulder. With RenoDX tone mapping on, the color passes through untouched so
// ApplyFinalTonemap can map the full HDR range.
float3 ApplyTppTonemap(float3 untonemapped, float3 params) {
  [branch]
  if (RENODX_TONE_MAP_TYPE != 0.f) return untonemapped;

  float shoulder_start = params.y, shoulder_offset = params.z, shoulder_scale = params.x;

  float3 linear_weight = renodx::math::Select(untonemapped <= shoulder_start, 1.f, 0.f);
  float3 shoulder_curve = shoulder_start + shoulder_offset - (1.f / (shoulder_scale * (untonemapped - shoulder_start + shoulder_offset)));

  return untonemapped * linear_weight + shoulder_curve * (1.f - linear_weight);
}

// Leave values through the anchor unchanged, then approach the peak smoothly.
// Requires anchor < peak and compression_strength >= 1.
#define APPLYANCHORED_CINFINITY_SHOULDER_GENERATOR(T)                                                      \
  T ApplyAnchoredCInfinityShoulder(T color, T peak, T anchor, float compression_strength) {                \
    T shoulder_range = peak - anchor;                                                                      \
    T distance_from_anchor = max(color - anchor, (T)0.f);                                                  \
    T flat_weight = exp2(-shoulder_range / (compression_strength * distance_from_anchor));                 \
    T response_denominator = mad(distance_from_anchor, flat_weight, shoulder_range);                       \
    return mad(shoulder_range, distance_from_anchor / response_denominator, color - distance_from_anchor); \
  }

APPLYANCHORED_CINFINITY_SHOULDER_GENERATOR(float)
APPLYANCHORED_CINFINITY_SHOULDER_GENERATOR(float2)
APPLYANCHORED_CINFINITY_SHOULDER_GENERATOR(float3)
#undef APPLYANCHORED_CINFINITY_SHOULDER_GENERATOR

// Shoulder on the smallest and largest channels; the middle one keeps its place between them.
float3 ApplyAnchoredCInfinityMinMaxShoulder(float3 color, float peak, float anchor, float compression_strength) {
  const float2 low_high = float2(renodx::math::Min(color), renodx::math::Max(color));
  const float2 mapped = ApplyAnchoredCInfinityShoulder(low_high, peak, anchor, compression_strength);
  return mapped.x + (color - low_high.x) * renodx::math::DivideSafe(mapped.y - mapped.x, low_high.y - low_high.x, 1.f);
}

// Inverse of the min-max shoulder for a graded color: adds back what compression took from the smallest and largest
// channels, times the grade's gain from its black on each, and the middle channel by its place. Returns hdr when ungraded.
float3 UpgradeToneMapMinMaxChannel(float3 hdr, float3 sdr, float3 graded, float3 black) {
  const float2 hdr_low_high = float2(renodx::math::Min(hdr), renodx::math::Max(hdr));
  const float2 sdr_low_high = float2(renodx::math::Min(sdr), renodx::math::Max(sdr));
  const float2 graded_low_high = float2(renodx::math::Min(graded - black), renodx::math::Max(graded - black));
  const float2 gain = max(renodx::math::DivideSafe(graded_low_high, sdr_low_high, 0.f), 0.f);
  const float2 restored = (hdr_low_high - sdr_low_high) * gain;
  const float3 place = (hdr - hdr_low_high.x) * renodx::math::DivideSafe(1.f, hdr_low_high.y - hdr_low_high.x, 0.f);
  return graded + lerp(restored.x, restored.y, place);
}

static const float3x3 CUSTOM_PRIMARIES_TO_XYZ_MAT = float3x3(
    0.664607135f, 0.103967747f, 0.181881044f,
    0.311253649f, 0.631844824f, 0.056901527f,
    0.001686582f, 0.117926792f, 0.969444377f);

static const float3x3 XYZ_TO_CUSTOM_PRIMARIES_MAT = float3x3(
    1.603745490f, -0.210034555f, -0.288556646f,
    -0.798518833f, 1.704774889f, 0.049751327f,
    0.094344676f, -0.207009704f, 1.025968775f);

static const float3x3 BT709_TO_CUSTOM_PRIMARIES_MAT = mul(XYZ_TO_CUSTOM_PRIMARIES_MAT, renodx::color::BT709_TO_XYZ_MAT);
static const float3x3 CUSTOM_PRIMARIES_TO_BT2020_MAT = mul(renodx::color::XYZ_TO_BT2020_MAT, CUSTOM_PRIMARIES_TO_XYZ_MAT);

float3 CInfinityTransition(float3 position) {
  position = saturate(position);
  return rcp(1.f + exp2((1.f - 2.f * position) / (position * (1.f - position))));
}

float3 ApplyAnchoredTonalGrading(
    float3 color,
    float3 anchor_in, float3 anchor_out,
    float contrast, float flare,
    float highlight_contrast, float shadow_contrast,
    float highlights, float shadows) {
  [branch]
  if (contrast == 1.f && flare == 0.f
      && highlight_contrast == 1.f && shadow_contrast == 1.f
      && highlights == 1.f && shadows == 1.f
      && all(anchor_in == anchor_out)) {
    return color;
  }

  const float3 signed_normalized = color / anchor_in;
  const float3 normalized = abs(signed_normalized);
  float3 graded_normalized = normalized;

  [branch]
  if (contrast != 1.f || flare > 0.f) {
    float3 exponent = contrast;

    [branch]
    if (flare > 0.f) {
      const float3 shadow_distance = saturate(1.f - normalized);
      const float3 flat_shadow_weight = exp2(-normalized / shadow_distance);

      exponent *= mad(flat_shadow_weight, flare / (normalized + flare), 1.f);
    }

    const float3 input_stops = log2(normalized);
    const float3 highlight_stops = max(input_stops, 0.f);
    float3 output_highlight_stops = highlight_stops;

    [branch]
    if (contrast != 1.f) {
      const float3 displacement = (contrast - 1.f) * highlight_stops;
      const float3 displacement_magnitude = abs(displacement);

      output_highlight_stops += displacement / mad(displacement_magnitude, exp2(-1.f / displacement_magnitude), 1.f);
    }

    graded_normalized = exp2(mad(exponent, min(input_stops, 0.f), output_highlight_stops));
  }

  [branch]
  if (highlight_contrast != 1.f) {
    const float3 distance = max(graded_normalized - 1.f, 0.f);
    const float3 distance_squared = distance * distance;
    const float3 flat_distance = (1.f + distance_squared) * exp2(-1.f / distance_squared);

    graded_normalized += distance * (pow(1.f + flat_distance, 0.5f * (highlight_contrast - 1.f)) - 1.f);
  }

  [branch]
  if (shadow_contrast != 1.f) {
    const float3 distance = saturate(1.f - graded_normalized);
    const float3 distance_squared = distance * distance;
    const float3 flat_distance = distance_squared * distance * exp2(1.f - 1.f / distance_squared);

    graded_normalized *= pow(1.f + flat_distance, 1.f - shadow_contrast);
  }

  [branch]
  if (highlights != 1.f || shadows != 1.f) {
    static const float TONAL_OFFSET_START_STOPS = 1.f;
    static const float TONAL_OFFSET_END_STOPS = 8.f;
    static const float TONAL_OFFSET_INVERSE_RANGE_STOPS = 1.f / (TONAL_OFFSET_END_STOPS - TONAL_OFFSET_START_STOPS);

    const float3 tonal_stops = log2(graded_normalized);
    float3 tonal_displacement = 0.f;

    [branch]
    if (highlights != 1.f) {
      const float adjustment = highlights - 1.f;
      const float displacement = adjustment * mad(1.5f, abs(adjustment), 0.5f);
      const float3 weight = CInfinityTransition((tonal_stops - TONAL_OFFSET_START_STOPS) * TONAL_OFFSET_INVERSE_RANGE_STOPS);

      tonal_displacement = mad(displacement, weight, tonal_displacement);
    }

    [branch]
    if (shadows != 1.f) {
      const float adjustment = shadows - 1.f;
      const float displacement = adjustment * mad(1.5f, abs(adjustment), 0.5f);
      const float3 weight = CInfinityTransition((-TONAL_OFFSET_START_STOPS - tonal_stops) * TONAL_OFFSET_INVERSE_RANGE_STOPS);

      tonal_displacement = mad(displacement, weight, tonal_displacement);
    }

    graded_normalized *= exp2(tonal_displacement);
  }

  return renodx::math::CopySign(graded_normalized, signed_normalized) * anchor_out;
}

// Linear BT.2020 grading; anchor_y must be positive.
// grading_source drives highlight detection independently of the color being adjusted.
// anchor_y is the input luminance anchor of grading_source, not the output color's anchor.
float3 ApplyAnchoredSaturationGrading(
    float3 color, float3 grading_source,
    float anchor_y,
    float saturation, float highlight_saturation, float dechroma) {
  [branch]
  if (saturation == 1.f && highlight_saturation == 1.f && dechroma == 0.f) {
    return color;
  }

  const float3 anchor_lms = renodx::color::lms::from::BT2020(anchor_y.xxx);
  float effective_purity_scale = saturation;

  [branch]
  if (dechroma != 0.f || highlight_saturation != 1.f) {
    static const float INVERSE_HIGHLIGHT_RANGE_STOPS = 1.f / (2.75f * log2(10.f));
    static const float HIGHLIGHT_ROLLOFF_CUBIC_BLEND = 0.5f;
    static const float HIGHLIGHT_PURITY_STRENGTH = 2.f / 3.f;

    float source_relative_yf = max(
        renodx::color::yf::from::LMS(renodx::color::lms::from::BT2020(grading_source) / anchor_lms)
            / renodx::color::yf::from::LMS(1.f.xxx),
        0.f);
    float rolloff_position = saturate(log2(max(source_relative_yf, 1.f)) * INVERSE_HIGHLIGHT_RANGE_STOPS);
    float rolloff_position_squared = rolloff_position * rolloff_position;

    float rolloff = rolloff_position_squared * rolloff_position * mad(rolloff_position, mad(6.f, rolloff_position, -15.f), 10.f);

    [branch]
    if (dechroma != 0.f) {
      effective_purity_scale *= mad(-dechroma, rolloff, 1.f);
    }

    [branch]
    if (highlight_saturation != 1.f) {
      float highlight_rolloff = rolloff * rolloff * mad(HIGHLIGHT_ROLLOFF_CUBIC_BLEND, rolloff, 1.f - HIGHLIGHT_ROLLOFF_CUBIC_BLEND);

      effective_purity_scale *= mad(highlight_saturation - 1.f, highlight_rolloff * HIGHLIGHT_PURITY_STRENGTH, 1.f);
    }
  }

  [branch]
  if (effective_purity_scale == 1.f) return color;

  // Fixed-Yf MB chromaticity interpolation toward the anchor, evaluated in LMS
  // without dividing by pixel Yf. This also retains signed and zero-Yf states.
  return renodx::color::bt2020::from::LMS(
      renodx::tonemap::psychov::psycho30_ApplyAdaptiveRelativePurity(
          renodx::color::lms::from::BT2020(color), anchor_lms, effective_purity_scale)
      * anchor_lms);
}

// Final output: decode the sRGB-encoded scene; RenoDX tone mapping grades it and rolls it off per channel toward the
// peak in the custom primaries, then grades saturation in BT.2020. Tone mapping off clamps to SDR. Then scales diffuse
// white to graphics white and encodes for the swap chain.
float3 ApplyFinalTonemap(float3 untonemapped) {
  float3 r0 = renodx::color::srgb::DecodeSafe(untonemapped);

  [branch]
  if (RENODX_TONE_MAP_TYPE != 0.f) {
    const float3 exposed = r0.rgb * RENODX_TONE_MAP_EXPOSURE;
    float3 working = mul(BT709_TO_CUSTOM_PRIMARIES_MAT, exposed);
    // The 2.2 encode below and the output pass's sRGB decode undo this in BT.709 before the output pass emulates again.
    [branch]
    if (RENODX_GAMMA_CORRECTION != 0.f) {
      working = renodx::color::correct::GammaSafe(working);
    }
    working = ApplyAnchoredTonalGrading(
        working, 0.18f, 0.18f,
        RENODX_TONE_MAP_CONTRAST, 0.1f * pow(RENODX_TONE_MAP_FLARE, 10.f),
        RENODX_TONE_MAP_CONTRAST_HIGHLIGHTS, RENODX_TONE_MAP_CONTRAST_SHADOWS,
        RENODX_TONE_MAP_HIGHLIGHTS, RENODX_TONE_MAP_SHADOWS);
    working = renodx::tonemap::CInfinityRollOff(working, RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS);

    const float3 bt2020 = ApplyAnchoredSaturationGrading(
        mul(CUSTOM_PRIMARIES_TO_BT2020_MAT, working), renodx::color::bt2020::from::BT709(exposed), 0.18f,
        RENODX_TONE_MAP_SATURATION, RENODX_TONE_MAP_HIGHLIGHT_SATURATION, RENODX_TONE_MAP_DECHROMA);
    r0.rgb = renodx::color::bt709::from::BT2020(max(bt2020, 0.f));
  } else {
    [branch]
    if (RENODX_GAMMA_CORRECTION != 0.f) {
      r0.rgb = renodx::color::correct::GammaSafe(r0.rgb);
    }
    r0.rgb = saturate(r0.rgb);
  }

  r0.rgb *= RENODX_DIFFUSE_WHITE_NITS / RENODX_GRAPHICS_WHITE_NITS;

  [branch]
  if (RENODX_GAMMA_CORRECTION != 0.f) {
    r0.rgb = renodx::color::gamma::EncodeSafe(r0.rgb);
  } else {
    r0.rgb = renodx::color::srgb::EncodeSafe(r0.rgb);
  }

  return r0.rgb;
}

// Native 16x16x16 color LUT stored as a 256x16 strip of blue slices. Input is linear SDR color; the game indexes the
// LUT by its square root (linear below 1/512), blends the two nearest slices and returns gamma-encoded color. RenoDX
// tone mapping reads it tetrahedrally instead, which blends grays from the LUT's gray entries only.
float3 Sample2DLUT(float3 color, Texture2D<float4> lut, SamplerState lut_sampler) {
  const float SIZE = 16.f;
  color = saturate(color);
  const float3 encoded = saturate(color * rsqrt(max(color, 1.f / 512.f)));
  float3 sampled;
  [branch]
  if (RENODX_TONE_MAP_TYPE != 0.f) {
    sampled = renodx::lut::SampleTetrahedral(lut, encoded, 16u);
  } else {
    const float3 cell = encoded * (SIZE - 1.f);
    const float slice = floor(cell.b);
    const float2 uv = (float2(slice * SIZE + cell.r, cell.g) + 0.5f) / float2(SIZE * SIZE, SIZE);
    sampled = lerp(lut.Sample(lut_sampler, uv).rgb, lut.Sample(lut_sampler, uv + float2(1.f / SIZE, 0.f)).rgb, cell.b - slice);
  }
  return sampled;
}

// Remove the LUT's raised black (its output for zero input) from a graded color.
// The removal fades out as the source gets brighter than that offset.
float3 CompensateGradingZeroInputOffset(
    float3 graded,
    float3 source,
    float3 grading_zero_output,
    float half_weight_stops) {
  // Split the grading output at zero into a shared RGB offset and its unequal-channel residual.
  const float common_offset = max(renodx::math::Min(grading_zero_output), 0.f);
  const float3 channel_residual = grading_zero_output - common_offset;

  // Express the relative linear-light RMS source level in units of the chosen half-weight level.
  const float source_magnitude = sqrt(dot(source, source) / 3.f);
  const float source_to_common_offset = renodx::math::DivideSafe(source_magnitude, common_offset, 0.f);
  const float source_half_weight_units = source_to_common_offset * exp2(half_weight_stops);
  // Approximate exp2(-x), matching x = 0, 1, and 2 exactly at weights 1, 1/2, and 1/4.
  const float source_release_denominator = 1.f + 0.5f * source_half_weight_units * (1.f + source_half_weight_units);

  // Reduce compensation when the zero-input output contains unequal-channel structure; never subtract that residual.
  const float common_offset_squared_magnitude = 3.f * common_offset * common_offset;
  // Combine source release and the relative squared RGB residual weight into one division.
  const float compensation_weight = renodx::math::DivideSafe(
      common_offset_squared_magnitude,
      source_release_denominator
          * (common_offset_squared_magnitude + dot(channel_residual, channel_residual)),
      0.f);

  // Subtract one bounded scalar, preserving channel differences and keeping every channel at or above its source.
  const float removable_common_offset = max(renodx::math::Min(graded - source), 0.f);
  const float offset_compensation = min(common_offset * compensation_weight, removable_common_offset);

  return graded - offset_compensation;
}

// LUT lookup with the mod's grading controls; linear in, gamma out. With RenoDX tone mapping the LUT grades a min-max
// compressed copy and the grade is carried back to HDR. Color Grade Scaling removes the LUT's raised black, here and in
// the black the upgrade measures gains from; Color Grade Strength blends toward the ungraded color.
float3 Sample2DLUTWithScaling(float3 color, Texture2D<float4> inColorLUT, SamplerState g_samplerLinear_Clamp_s) {
  const bool upgrade = RENODX_TONE_MAP_TYPE != 0.f;
  const float3 sdr = upgrade ? ApplyAnchoredCInfinityMinMaxShoulder(color, 1.f, 0.18f, 1.5f) : color;
  float3 graded = max(0, Sample2DLUT(sdr, inColorLUT, g_samplerLinear_Clamp_s));

  float3 black = 0.f;
  [branch]
  if (upgrade || RENODX_COLOR_GRADE_SCALING != 0.f) {
    black = Sample2DLUT(0.f, inColorLUT, g_samplerLinear_Clamp_s);
  }

  [branch]
  if (RENODX_COLOR_GRADE_SCALING != 0.f) {
    const float3 black_linear = renodx::color::srgb::DecodeSafe(black);

    [branch]
    if (renodx::math::Min(black_linear) > 0.f) {
      const float3 graded_linear = renodx::color::srgb::DecodeSafe(graded);
      const float3 sdr_linear = renodx::color::srgb::DecodeSafe(renodx::math::SqrtSafe(sdr));
      graded = renodx::color::srgb::EncodeSafe(lerp(
          graded_linear,
          CompensateGradingZeroInputOffset(graded_linear, sdr_linear, black_linear, 1.f),
          RENODX_COLOR_GRADE_SCALING));
      black = renodx::color::srgb::EncodeSafe(lerp(
          black_linear,
          CompensateGradingZeroInputOffset(black_linear, 0.f, black_linear, 1.f),
          RENODX_COLOR_GRADE_SCALING));
    }
  }

  float3 output;
  [branch]
  if (upgrade) {
    const float3 upgraded = UpgradeToneMapMinMaxChannel(color, sdr, graded * graded, black * black);
    output = renodx::math::SqrtSafe(lerp(color, upgraded, RENODX_COLOR_GRADE_STRENGTH));
  } else {
    output = lerp(renodx::math::SqrtSafe(color), graded, RENODX_COLOR_GRADE_STRENGTH);
  }
  return output;
}
