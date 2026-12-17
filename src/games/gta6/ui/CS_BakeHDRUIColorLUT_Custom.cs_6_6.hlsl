// Bakes the HDR UI color LUT, one texel per thread, over 0..1 (not log
// encoded): input levels and gamma, lift and gain, output gamma, a contrast
// curve around a pivot, then hue, saturation and value in HSV.

#include "../common.hlsli"

static const uint CC_LIFT = 80;          // float3
static const uint CC_OUTPUT_GAMMA = 96;  // float3
static const uint CC_GAIN = 112;         // float3
static const uint CC_INPUT_BLACK = 128;  // float3
static const uint CC_INPUT_GAMMA = 144;  // float3
static const uint CC_INPUT_WHITE = 160;  // float3
static const uint CC_HSV = 176;          // float4: hue shift, saturation, contrast, contrast pivot
static const uint CC_VALUE = 192;        // float
static const uint CC_LUT_SIZE = 236;     // uint

// Branchless RGB <-> HSV (Sam Hocevar).
float3 ConvertRgbToHsv(float3 rgb) {
  float4 k = float4(0.f, -1.f / 3.f, 2.f / 3.f, -1.f);
  float4 p = lerp(float4(rgb.bg, k.wz), float4(rgb.gb, k.xy), step(rgb.b, rgb.g));
  float4 q = lerp(float4(p.xyw, rgb.r), float4(rgb.r, p.yzx), step(p.x, rgb.r));
  float d = q.x - min(q.w, q.y);
  float e = 1e-10f;
  return float3(abs(q.z + (q.w - q.y) / (6.f * d + e)), d / (q.x + e), q.x);
}

float3 ConvertHsvToRgb(float3 hsv) {
  float4 k = float4(1.f, 2.f / 3.f, 1.f / 3.f, 3.f);
  float3 p = abs(frac(hsv.xxx + k.xyz) * 6.f - k.www);
  return hsv.z * lerp(k.xxx, saturate(p - k.xxx), hsv.y);
}

[numthreads(32, 32, 1)]
void main(uint3 SV_DispatchThreadID: SV_DispatchThreadID) {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadSlotBuffer(slot + 32u);

  float3 black = params.Float3(CC_INPUT_BLACK);
  float3 color = max(0.f, (SV_DispatchThreadID * (1.f / params.Uint(CC_LUT_SIZE)) - black) / (params.Float3(CC_INPUT_WHITE) - black));
  color = pow(color, params.Float3(CC_INPUT_GAMMA));
  float3 lift = mad(params.Float3(CC_LIFT), -0.5f, 0.5f);
  color = mad(params.Float3(CC_GAIN) + lift, color, -lift);
  color = pow(color, 1.f / params.Float3(CC_OUTPUT_GAMMA));

  float4 hsv_params = asfloat(params.Uint4(CC_HSV));
  color = saturate(pow(color / hsv_params.w, hsv_params.z) * hsv_params.w);

  float3 hsv = ConvertRgbToHsv(color);
  hsv.x += hsv_params.x;
  hsv.y = saturate(hsv.y * hsv_params.y);
  hsv.z = saturate(hsv.z * params.Float(CC_VALUE));

  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  output[SV_DispatchThreadID] = float4(ConvertHsvToRgb(hsv), 1.f);
}
