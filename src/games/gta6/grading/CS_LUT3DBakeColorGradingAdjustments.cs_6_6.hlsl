// Builds the grading LUT from white balance and color grading adjustments,
// one texel per thread, all in linear BT.709:
//   1. White balance: adapts from a source temperature and tint to a
//      destination white (Bradford), optionally split by tonal range.
//   2. Linear color grading per tonal range (shadows, midtones, highlights).
//   3. Log color grading, with the tonal ranges blended by weight.

#include "./grading.hlsli"

// White balance parameters (postfx_white_balance_*).
static const uint WB_ENABLED = 0;              // uint
static const uint WB_SRC_COLOR_TEMP = 4;       // float, kelvin
static const uint WB_SRC_COLOR_TINT = 8;       // float
static const uint WB_DST_COLOR_TEMP = 12;      // float, kelvin
static const uint WB_AUTO_BLEND = 20;          // float2: color_temp_blend, color_tint_blend
static const uint WB_AUTO_TEMP_RANGE = 28;     // float2: color_temp_min, max
static const uint WB_WEATHER_TEMP = 36;        // float2: temperature, weather_temp_blend
static const uint WB_TONAL_RANGES = 44;        // float3 per range: src_temp, dst_temp, src_tint
static const uint WB_TONAL_RANGE_BOUNDS = 80;  // float4: shadows_end, midtones, highlights_start, end
static const uint WB_USE_TONAL_RANGE = 96;     // uint
static const uint WB_AUTO_MODE_PARAMS = 100;   // float2: blend_scale, blend_bias (mired)
static const uint WB_USE_AUTO_MODE = 108;      // uint
static const uint WB_AUTO_MODE_BLEND = 112;    // float
static const uint WB_AUTO_TINT_REMAP = 116;    // float2: tint_scale, tint_bias

// Color grading tonal ranges (postfx_color_grading_*): shadows, midtones,
// highlights, then the range bounds.
static const uint TONAL_RANGE_SIZE = 96;
static const uint RANGE_OFFSET = 0;       // float4: rgb + a
static const uint RANGE_GAMMA = 16;       // float4: rgb * a
static const uint RANGE_GAIN = 32;        // float4: rgb * a (linear), or exposure rgb + a (log)
static const uint RANGE_SATURATION = 48;  // float4: rgb * a
static const uint RANGE_CONTRAST = 64;    // float4: rgb * a
static const uint RANGE_PIVOT = 80;       // float
static const uint TONAL_RANGE_BOUNDS = 3 * TONAL_RANGE_SIZE;

static const float2 D65_WHITE = float2(0.31272f, 0.32903f);
static const float3 BT709_LUMA = float3(0.2126f, 0.7152f, 0.0722f);

static const float3x3 SRGB_TO_XYZ = float3x3(
    0.4124564f, 0.3575761f, 0.1804375f,
    0.2126729f, 0.7151522f, 0.0721750f,
    0.0193339f, 0.1191920f, 0.9503041f);
static const float3x3 XYZ_TO_SRGB = renodx::math::Invert3x3(SRGB_TO_XYZ);
static const float3x3 XYZ_TO_LMS = renodx::color::XYZ_D65_TO_BRADFORD_LMS_MAT;
static const float3x3 LMS_TO_XYZ = renodx::math::Invert3x3(XYZ_TO_LMS);

// CIE daylight locus (Kang et al. 2002), with the temperature corrected for
// the revised second radiation constant.
float2 ComputeDaylightChromaticity(float temperature) {
  temperature *= 1.4388f / 1.438f;
  float t = 1.f / temperature;
  float x = temperature > 7000.f
                ? 0.23704f + 247.48f * t + 1.9018e6f * t * t - 2.0064e9f * t * t * t
                : 0.244063f + 99.11f * t + 2.9678e6f * t * t - 4.607e9f * t * t * t;
  return float2(x, mad(-3.f, x * x, mad(x, 2.87f, -0.275f)));
}

// Planckian locus in CIE 1960 uv (Krystek 1985), and its slope.
float2 ComputePlanckianUv(float t, out float2 slope) {
  float u_num = mad(t, mad(t, 1.28641212e-7f, 1.54118254e-4f), 0.860117757f);
  float u_den = mad(t, mad(t, 7.08145163e-7f, 8.42420235e-4f), 1.f);
  float v_num = mad(t, mad(t, 4.20481691e-8f, 4.22806245e-5f), 0.317398726f);
  float v_den = mad(t, mad(t, 1.61456053e-7f, -2.89741816e-5f), 1.f);
  slope = float2(
      (mad(t, 2.f * 1.28641212e-7f, 1.54118254e-4f) * u_den - u_num * mad(t, 2.f * 7.08145163e-7f, 8.42420235e-4f)) / (u_den * u_den),
      (mad(t, 2.f * 4.20481691e-8f, 4.22806245e-5f) * v_den - v_num * mad(t, 2.f * 1.61456053e-7f, -2.89741816e-5f)) / (v_den * v_den));
  return float2(u_num / u_den, v_num / v_den);
}

float2 ConvertUvToXy(float2 uv) {
  return float2(3.f * uv.x, 2.f * uv.y) / mad(-8.f, uv.y, mad(uv.x, 2.f, 4.f));
}

float2 ComputeWhiteChromaticity(float temperature) {
  float2 slope;
  return temperature >= 4000.f ? ComputeDaylightChromaticity(temperature) : ConvertUvToXy(ComputePlanckianUv(temperature, slope));
}

float2 ComputeReferenceWhite(float temperature) {
  return temperature == 6500.f ? D65_WHITE : ComputeWhiteChromaticity(temperature);
}

// The white of a temperature, moved along its isotherm by the tint.
float2 ComputeTintedWhite(float temperature, float tint) {
  float2 slope;
  float2 uv = ComputePlanckianUv(temperature, slope);
  float2 tinted_uv = uv + 0.05f * tint * float2(slope.y, -slope.x) * rsqrt(dot(slope, slope));
  return ComputeWhiteChromaticity(temperature) + ConvertUvToXy(tinted_uv) - ConvertUvToXy(uv);
}

float3 ConvertXyToXyz(float2 xy) {
  return xy.y < 1e-6f ? 0.f : float3(xy.x / xy.y, 1.f, (1.f - xy.x - xy.y) / xy.y);
}

float3 ComputeLmsScale(float2 source_white, float2 target_white) {
  return mul(XYZ_TO_LMS, ConvertXyToXyz(target_white)) / mul(XYZ_TO_LMS, ConvertXyToXyz(source_white));
}

float3 AdaptWhite(float3 color, float3 lms_scale) {
  float3x3 scaled = float3x3(lms_scale.x * XYZ_TO_LMS[0], lms_scale.y * XYZ_TO_LMS[1], lms_scale.z * XYZ_TO_LMS[2]);
  return mul(mul(XYZ_TO_SRGB, mul(mul(LMS_TO_XYZ, scaled), SRGB_TO_XYZ)), color);
}

float3 ApplyWhiteBalance(float3 color, SlotBuffer wb, uint slot) {
  Texture2D<float4> measurement = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  float2 measured = lerp(measurement.Load(int3(1, 0, 0)).xy, measurement.Load(int3(1, 1, 0)).xy, wb.Float(WB_AUTO_MODE_BLEND));
  float2 temp_range = wb.Float2(WB_AUTO_TEMP_RANGE);
  float2 tint_remap = wb.Float2(WB_AUTO_TINT_REMAP);
  float2 auto_blend = wb.Float2(WB_AUTO_BLEND);
  float2 weather_temp = wb.Float2(WB_WEATHER_TEMP);
  float temperature = lerp(wb.Float(WB_SRC_COLOR_TEMP), clamp(measured.x, temp_range.x, temp_range.y), auto_blend.x);
  temperature = lerp(temperature, weather_temp.x, weather_temp.y);
  float tint = lerp(wb.Float(WB_SRC_COLOR_TINT), clamp(mad(tint_remap.x, measured.y, tint_remap.y), -1.f, 1.f), auto_blend.y);

  float2 source_white = ComputeTintedWhite(temperature, tint);
  if (wb.Uint(WB_USE_AUTO_MODE) == 0u) {
    color = AdaptWhite(color, ComputeLmsScale(source_white, ComputeReferenceWhite(wb.Float(WB_DST_COLOR_TEMP))));
  } else {
    // Move the target toward D65 in mired, offset it, and strengthen the
    // adaptation by how far the target was clamped.
    float2 mired_params = wb.Float2(WB_AUTO_MODE_PARAMS);
    float mired = mad(1e6f / max(1.f, temperature) - 1e6f / 6500.f, 1.f - mired_params.x, 1e6f / 6500.f) + 300.f * mired_params.y;
    float target_mired = clamp(mired, 1e6f / 20000.f, 1e6f / 1500.f);
    float strength = 1.f + saturate(abs(mired - target_mired) * (1.f / 80.f));
    float2 target_white = ComputeWhiteChromaticity(1e6f / max(1e-6f, target_mired));
    color = AdaptWhite(color, pow(ComputeLmsScale(source_white, target_white), strength));
  }

  if (wb.Uint(WB_USE_TONAL_RANGE) != 0u) {
    float luma = dot(color, GRADE_LUMA_WEIGHTS);
    float4 bounds = asfloat(wb.Uint4(WB_TONAL_RANGE_BOUNDS));
    float shadows_out = smoothstep(bounds.x, bounds.y, luma);
    float highlights = smoothstep(bounds.z, bounds.w, luma);
    float3 weights = float3(1.f - shadows_out, shadows_out - highlights, highlights);
    float3 balanced = 0.f;
    [unroll]
    for (uint range = 0; range < 3; ++range) {
      float3 white = wb.Float3(WB_TONAL_RANGES + range * 12u);  // src_temp, dst_temp, src_tint
      balanced += weights[range] * AdaptWhite(color, ComputeLmsScale(ComputeTintedWhite(white.x, white.z), ComputeReferenceWhite(white.y)));
    }
    color = balanced;
  }
  return color;
}

float4 LoadRangeFloat4(SlotBuffer params, uint range, uint offset) {
  return asfloat(params.Uint4(range + offset));
}

float3 ApplyLinearColorGrading(float3 color, SlotBuffer params) {
  float luma = dot(color, BT709_LUMA);
  float3 bounds = params.Float3(GRADE_LINEAR_GRADING + TONAL_RANGE_BOUNDS);  // shadows_max, highlights_min, max
  float shadows_out = smoothstep(0.f, bounds.x, luma);
  float highlights = smoothstep(bounds.y, bounds.z, luma);
  float3 weights = float3(1.f - shadows_out, saturate(shadows_out - highlights), highlights);

  float3 graded = 0.f;
  [unroll]
  for (uint r = 0; r < 3; ++r) {
    // In the game's RDNA2 shader, shadows (r = 0) use v_mul_legacy_f32 (0 * NaN = 0)
    // while midtones and highlights use IEEE FMad (0 * NaN = NaN).
    if (r == 0u && weights[0] <= 0.f) continue;
    uint range = GRADE_LINEAR_GRADING + r * TONAL_RANGE_SIZE;
    float4 saturation = LoadRangeFloat4(params, range, RANGE_SATURATION);
    float4 contrast = LoadRangeFloat4(params, range, RANGE_CONTRAST);
    float4 offset = LoadRangeFloat4(params, range, RANGE_OFFSET);
    float4 gamma = LoadRangeFloat4(params, range, RANGE_GAMMA);
    float4 gain = LoadRangeFloat4(params, range, RANGE_GAIN);
    float pivot = params.Float(range + RANGE_PIVOT);
    float3 value = max(0.f, lerp(luma, color, saturation.rgb * saturation.w));
    value = offset.rgb + mad(pivot, pow(value / pivot, contrast.rgb * contrast.w), offset.w);
    value = pow(value, 1.f / (gamma.rgb * gamma.w));
    graded += weights[r] * (gain.rgb * (gain.w * value));
  }
  return graded;
}

float3 ApplyLogColorGrading(float3 color, SlotBuffer params) {
  float luma = dot(color, BT709_LUMA);
  float luma_code = quasilog::Encode(luma.xxx).x;
  float3 bounds = params.Float3(GRADE_LOG_GRADING + TONAL_RANGE_BOUNDS);
  float overlap = 0.33f * max(0.f, bounds.y - bounds.x);
  float shadows_out = smoothstep(0.f, bounds.x + overlap, luma_code);
  float highlights = smoothstep(bounds.y - overlap, bounds.z, luma_code);
  float3 weights = float3(1.f - shadows_out, saturate(shadows_out - highlights), highlights);
  weights /= max(1e-6f, weights.y + weights.x + weights.z);

  float3 saturation = 0.f, offset = 0.f, exposure = 0.f, contrast = 0.f, log_gamma = 0.f;
  float pivot = 0.f;
  [unroll]
  for (uint r = 0; r < 3; ++r) {
    uint range = GRADE_LOG_GRADING + r * TONAL_RANGE_SIZE;
    float4 value = LoadRangeFloat4(params, range, RANGE_SATURATION);
    saturation += weights[r] * value.rgb * value.w;
    value = LoadRangeFloat4(params, range, RANGE_OFFSET);
    offset += weights[r] * (value.rgb + value.w);
    value = LoadRangeFloat4(params, range, RANGE_GAIN);
    exposure += weights[r] * (value.rgb + value.w);
    value = LoadRangeFloat4(params, range, RANGE_CONTRAST);
    contrast += weights[r] * value.rgb * value.w;
    value = LoadRangeFloat4(params, range, RANGE_GAMMA);
    log_gamma += weights[r] * log2(max(1e-6f, value.rgb * value.w));
    pivot += weights[r] * params.Float(range + RANGE_PIVOT);
  }

  color = max(0.f, lerp(luma, color, saturation)) + offset;
  float3 code = quasilog::Encode(exp2(exposure) * color);
  code = pivot * pow(code / pivot, contrast);
  code = pow(max(0.f, code), 1.f / exp2(log_gamma));
  return quasilog::Decode(code);
}

[numthreads(8, 8, 1)]
void main(uint3 SV_DispatchThreadID: SV_DispatchThreadID) {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadSlotBuffer(slot + 96u);
  SlotBuffer wb = LoadSlotBuffer(slot + 64u);

  float3 color = quasilog::Decode(SV_DispatchThreadID * params.Float(GRADE_LUT_SIZE));
  if (wb.Uint(WB_ENABLED) != 0u) color = ApplyWhiteBalance(color, wb, slot);
  if (params.Uint(GRADE_USE_LINEAR_GRADING) != 0u) color = ApplyLinearColorGrading(color, params);
  if (params.Uint(GRADE_USE_LOG_GRADING) != 0u) color = ApplyLogColorGrading(color, params);

  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];
  output[SV_DispatchThreadID] = float4(max(0.f, quasilog::Encode(color)), 1.f);
}
