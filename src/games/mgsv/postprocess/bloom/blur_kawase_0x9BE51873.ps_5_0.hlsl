// Port of the native Kawase bloom blur. Enhanced bloom averages four taps a quarter
// pixel from the center in linear light.
#include "bloom_native.hlsli"

// The native UNORM blend clamped each texel before the first blur sampled it.
float4 SampleVanillaBloom(float2 uv) {
  if (g_psObject.m_localParam[3].z == 1.f) {
    return inImage.Sample(g_samplerLinear_Clamp, uv);
  }
  uint width, height;
  inImage.GetDimensions(width, height);
  const float2 position = uv * float2(width, height) - 0.5f;
  const int2 base = int2(floor(position));
  const int2 last = int2(width, height) - 1;
  const int2 lower = clamp(base, 0, last);
  const int2 upper = clamp(base + 1, 0, last);
  const float2 fraction = frac(position);
  const float4 a = saturate(inImage.Load(int3(lower, 0)));
  const float4 b = saturate(inImage.Load(int3(upper.x, lower.y, 0)));
  const float4 c = saturate(inImage.Load(int3(lower.x, upper.y, 0)));
  const float4 d = saturate(inImage.Load(int3(upper, 0)));
  return lerp(lerp(a, b, fraction.x), lerp(c, d, fraction.x), fraction.y);
}

void main(
    float2 texcoord : TEXCOORD0,
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    uint width, height;
    inImage.GetDimensions(width, height);
    const uint2 work_size = min(uint2(width, height), BLOOM_WORK_SIZE);
    if (any(position.xy >= float2(work_size))) {
      output = float4(0.f, 0.f, 0.f, 1.f);
      return;
    }
    const float2 inverse_texture_size = rcp(float2(width, height));
    // Keep the glow tight and prevent taps from reading the cleared padding.
    const float2 lower_uv = max(position.xy - 0.25f, 0.5f) * inverse_texture_size;
    const float2 upper_uv = min(position.xy + 0.25f, float2(work_size) - 0.5f) * inverse_texture_size;
    precise float3 color = inImage.SampleLevel(g_samplerLinear_Clamp, lower_uv, 0.f).rgb;
    color += inImage.SampleLevel(g_samplerLinear_Clamp, float2(upper_uv.x, lower_uv.y), 0.f).rgb;
    color += inImage.SampleLevel(g_samplerLinear_Clamp, float2(lower_uv.x, upper_uv.y), 0.f).rgb;
    color += inImage.SampleLevel(g_samplerLinear_Clamp, upper_uv, 0.f).rgb;
    // Average in linear light without clipping highlights.
    output = float4(color * 0.25f, 1.f);
    return;
  }

  // m_localParam[3]: one over the image's size in xy, and the brightness in z.
  // [0]: the taps' offsets, left and right in xy and up and down in zw.
  const float2 uv = position.xy * g_psObject.m_localParam[3].xy;
  const float4 offsets = g_psObject.m_localParam[0];
  const float4 upper = uv.xyxy + offsets.xzyz;
  output = SampleVanillaBloom(upper.xy);
  output += SampleVanillaBloom(upper.zw);
  const float4 lower = uv.xyxy + offsets.xwyw;
  output += SampleVanillaBloom(lower.xy);
  output += SampleVanillaBloom(lower.zw);
  output = saturate(output * (0.25 * g_psObject.m_localParam[3].z));
}
