// Builds the grading LUT from white balance and color correction, one texel
// per thread, all in linear BT.709:
//   1. White balance: adapts from a color temperature and tint to a reference
//      white (Bradford). The temperature and tint can follow a measured value
//      and can be split into shadows, midtones and highlights.
//   2. Color correction on linear values, per shadows, midtones and highlights.
//   3. Color correction on log codes, with the zones blended by weight.

#include "./grading.hlsli"

// White balance parameters.
static const uint WB_ENABLED = 0;                // uint
static const uint WB_TEMPERATURE = 4;            // float, kelvin
static const uint WB_TINT = 8;                   // float
static const uint WB_REFERENCE = 12;             // float, kelvin
static const uint WB_MEASURED_AMOUNT = 20;       // float2: temperature, tint
static const uint WB_MEASURED_RANGE = 28;        // float2: temperature min, max
static const uint WB_OVERRIDE = 36;              // float2: temperature, amount
static const uint WB_ZONES = 44;                 // float3 per zone: temperature, reference, tint
static const uint WB_ZONE_RANGES = 80;           // float4: shadow end, highlight start
static const uint WB_USE_ZONES = 96;             // uint
static const uint WB_MIRED = 100;                // float2: compression, offset
static const uint WB_USE_MIRED = 108;            // uint
static const uint WB_MEASURED_BLEND = 112;       // float
static const uint WB_MEASURED_TINT_REMAP = 116;  // float2: scale, bias

// Color correction zones: shadows, midtones, highlights, then the ranges.
static const uint CORRECTION_ZONE_SIZE = 96;
static const uint ZONE_OFFSET = 0;       // float4: rgb + w
static const uint ZONE_GAMMA = 16;       // float4: rgb * w
static const uint ZONE_GAIN = 32;        // float4: rgb * w (linear), or exposure rgb + w (log)
static const uint ZONE_SATURATION = 48;  // float4: rgb * w
static const uint ZONE_CONTRAST = 64;    // float4: rgb * w
static const uint ZONE_PIVOT = 80;       // float
static const uint CORRECTION_RANGES = 3 * CORRECTION_ZONE_SIZE;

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
  float2 measured = lerp(measurement.Load(int3(1, 0, 0)).xy, measurement.Load(int3(1, 1, 0)).xy, wb.Float(WB_MEASURED_BLEND));
  float2 range = wb.Float2(WB_MEASURED_RANGE);
  float2 tint_remap = wb.Float2(WB_MEASURED_TINT_REMAP);
  float2 amount = wb.Float2(WB_MEASURED_AMOUNT);
  float2 override = wb.Float2(WB_OVERRIDE);
  float temperature = lerp(wb.Float(WB_TEMPERATURE), clamp(measured.x, range.x, range.y), amount.x);
  temperature = lerp(temperature, override.x, override.y);
  float tint = lerp(wb.Float(WB_TINT), clamp(mad(tint_remap.x, measured.y, tint_remap.y), -1.f, 1.f), amount.y);

  float2 source_white = ComputeTintedWhite(temperature, tint);
  if (wb.Uint(WB_USE_MIRED) == 0u) {
    color = AdaptWhite(color, ComputeLmsScale(source_white, ComputeReferenceWhite(wb.Float(WB_REFERENCE))));
  } else {
    // Move the target toward D65 in mired, offset it, and strengthen the
    // adaptation by how far the target was clamped.
    float2 mired_params = wb.Float2(WB_MIRED);
    float mired = mad(1e6f / max(1.f, temperature) - 1e6f / 6500.f, 1.f - mired_params.x, 1e6f / 6500.f) + 300.f * mired_params.y;
    float target_mired = clamp(mired, 1e6f / 20000.f, 1e6f / 1500.f);
    float strength = 1.f + saturate(abs(mired - target_mired) * (1.f / 80.f));
    float2 target_white = ComputeWhiteChromaticity(1e6f / max(1e-6f, target_mired));
    color = AdaptWhite(color, pow(ComputeLmsScale(source_white, target_white), strength));
  }

  if (wb.Uint(WB_USE_ZONES) != 0u) {
    float luma = dot(color, GRADE_LUMA_WEIGHTS);
    float4 ranges = asfloat(wb.Uint4(WB_ZONE_RANGES));
    float shadows_out = smoothstep(ranges.x, ranges.y, luma);
    float highlights = smoothstep(ranges.z, ranges.w, luma);
    float3 weights = float3(1.f - shadows_out, shadows_out - highlights, highlights);
    float3 balanced = 0.f;
    [unroll]
    for (uint zone = 0; zone < 3; ++zone) {
      float3 white = wb.Float3(WB_ZONES + zone * 12u);  // temperature, reference, tint
      balanced += weights[zone] * AdaptWhite(color, ComputeLmsScale(ComputeTintedWhite(white.x, white.z), ComputeReferenceWhite(white.y)));
    }
    color = balanced;
  }
  return color;
}

float4 LoadZoneFloat4(SlotBuffer params, uint zone, uint offset) {
  return asfloat(params.Uint4(zone + offset));
}

float3 ApplyLinearCorrection(float3 color, SlotBuffer params) {
  float luma = dot(color, BT709_LUMA);
  float3 ranges = params.Float3(GRADE_LINEAR_CORRECTION + CORRECTION_RANGES);  // shadow end, highlight start, end
  float shadows_out = smoothstep(0.f, ranges.x, luma);
  float highlights = smoothstep(ranges.y, ranges.z, luma);
  float3 weights = float3(1.f - shadows_out, saturate(shadows_out - highlights), highlights);

  float3 corrected = 0.f;
  [unroll]
  for (uint z = 0; z < 3; ++z) {
    uint zone = GRADE_LINEAR_CORRECTION + z * CORRECTION_ZONE_SIZE;
    float4 saturation = LoadZoneFloat4(params, zone, ZONE_SATURATION);
    float4 contrast = LoadZoneFloat4(params, zone, ZONE_CONTRAST);
    float4 offset = LoadZoneFloat4(params, zone, ZONE_OFFSET);
    float4 gamma = LoadZoneFloat4(params, zone, ZONE_GAMMA);
    float4 gain = LoadZoneFloat4(params, zone, ZONE_GAIN);
    float pivot = params.Float(zone + ZONE_PIVOT);
    float3 value = max(0.f, lerp(luma, color, saturation.rgb * saturation.w));
    value = offset.rgb + mad(pivot, pow(value / pivot, contrast.rgb * contrast.w), offset.w);
    value = pow(value, 1.f / (gamma.rgb * gamma.w));
    corrected += weights[z] * (gain.rgb * (gain.w * value));
  }
  return corrected;
}

float3 ApplyLogCorrection(float3 color, SlotBuffer params) {
  float luma = dot(color, BT709_LUMA);
  float luma_code = quasilog::Encode(luma.xxx).x;
  float3 ranges = params.Float3(GRADE_LOG_CORRECTION + CORRECTION_RANGES);
  float overlap = 0.33f * max(0.f, ranges.y - ranges.x);
  float shadows_out = smoothstep(0.f, ranges.x + overlap, luma_code);
  float highlights = smoothstep(ranges.y - overlap, ranges.z, luma_code);
  float3 weights = float3(1.f - shadows_out, saturate(shadows_out - highlights), highlights);
  weights /= max(1e-6f, weights.y + weights.x + weights.z);

  float3 saturation = 0.f, offset = 0.f, exposure = 0.f, contrast = 0.f, log_gamma = 0.f;
  float pivot = 0.f;
  [unroll]
  for (uint z = 0; z < 3; ++z) {
    uint zone = GRADE_LOG_CORRECTION + z * CORRECTION_ZONE_SIZE;
    float4 value = LoadZoneFloat4(params, zone, ZONE_SATURATION);
    saturation += weights[z] * value.rgb * value.w;
    value = LoadZoneFloat4(params, zone, ZONE_OFFSET);
    offset += weights[z] * (value.rgb + value.w);
    value = LoadZoneFloat4(params, zone, ZONE_GAIN);
    exposure += weights[z] * (value.rgb + value.w);
    value = LoadZoneFloat4(params, zone, ZONE_CONTRAST);
    contrast += weights[z] * value.rgb * value.w;
    value = LoadZoneFloat4(params, zone, ZONE_GAMMA);
    log_gamma += weights[z] * log2(max(1e-6f, value.rgb * value.w));
    pivot += weights[z] * params.Float(zone + ZONE_PIVOT);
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
  if (params.Uint(GRADE_USE_LINEAR_CORRECTION) != 0u) color = ApplyLinearCorrection(color, params);
  if (params.Uint(GRADE_USE_LOG_CORRECTION) != 0u) color = ApplyLogCorrection(color, params);

  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];
  output[SV_DispatchThreadID] = float4(max(0.f, quasilog::Encode(color)), 1.f);
}
