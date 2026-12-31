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
// GammaControl can map the full HDR range.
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
