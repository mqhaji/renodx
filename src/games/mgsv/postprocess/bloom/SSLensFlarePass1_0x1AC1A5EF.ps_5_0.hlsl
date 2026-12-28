// Port of the native first lens flare pass. Enhanced bloom keeps its shape and
// reads only the bloom working region.
#include "bloom_native.hlsli"

// Clamp the source color, scale it by the brightness in alpha, and clamp the result
// to the native flare signal's range.
float3 PrepareFlareSource(float4 color) {
  return saturate(saturate(color.rgb) * color.a);
}

// Apply the brightness stored in alpha before bilinear interpolation.
float3 SampleFlareSource(float2 uv, uint2 work_size) {
  const float2 position = uv * float2(work_size) - 0.5f;
  const int2 base = int2(floor(position));
  const int2 last = int2(work_size) - 1;
  const int2 lower = clamp(base, 0, last);
  const int2 upper = clamp(base + 1, 0, last);
  const float2 fraction = frac(position);
  const float4 a = inImage.Load(int3(lower, 0));
  const float4 b = inImage.Load(int3(upper.x, lower.y, 0));
  const float4 c = inImage.Load(int3(lower.x, upper.y, 0));
  const float4 d = inImage.Load(int3(upper, 0));
  return lerp(lerp(PrepareFlareSource(a), PrepareFlareSource(b), fraction.x), lerp(PrepareFlareSource(c), PrepareFlareSource(d), fraction.x), fraction.y);
}

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0) {
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    uint width, height;
    inImage.GetDimensions(width, height);
    const uint2 work_size = min(uint2(width, height), BLOOM_WORK_SIZE);
    if (any(position.xy >= float2(work_size))) {
      output = float4(0.f, 0.f, 0.f, 1.f);
      return;
    }
    const float2 center = 0.5f;
    const float2 offset = (position.xy / float2(work_size) - center) * 2.f;
    const float radial_squared = dot(offset, offset) * (2.f * 1.4f * 1.4f);
    [branch]  // The flare is zero outside this circle; skip its source reads.
    if (radial_squared >= 1.f) {
      output = float4(0.f, 0.f, 0.f, 1.f);
      return;
    }
    const float2 edge = 1.f - saturate(abs(offset) * 64.f - 31.f);
    const float radial_fourth = radial_squared * radial_squared;
    const float falloff = radial_fourth * (1.f - radial_fourth * radial_fourth) * edge.x * edge.y;
    const float red = SampleFlareSource(center + offset * 0.94f, work_size).r;
    const float green = SampleFlareSource(center + offset, work_size).g;
    const float blue = SampleFlareSource(center + offset * 1.05f, work_size).b;
    output = float4(saturate(float3(red, green, blue) * falloff), 1.f);
    return;
  }

  // m_localParam[0]: the flare's center in xy, and in z what a distance is
  // multiplied by. [1].xy: the same for each axis at the image's edge.
  const float2 center = g_psObject.m_localParam[0].xy;
  const float2 offset = (position.xy * g_psSystem.m_renderBuffer.zw - center) * 2.0;
  const float distance = length(offset) * g_psObject.m_localParam[0].z * 1.4;
  const float2 edge = 1.0 - saturate(abs(offset) * g_psObject.m_localParam[1].xy * 32.0 - 31.0);
  // A ring: dark in the middle and outside.
  float inner = saturate(distance * distance);
  inner *= inner;
  const float outer = saturate(1.0 - pow(max(1.0e-6, abs(distance)), 8.0));
  // Red and blue from a little nearer and farther, for color fringes.
  output = inImage.Sample(g_samplerLinear_Clamp, offset + center);
  output.r = inImage.Sample(g_samplerLinear_Clamp, offset * 0.94 + center).r;
  output.b = inImage.Sample(g_samplerLinear_Clamp, offset * 1.05 + center).b;
  output.rgb *= inner * outer * edge.x * edge.y;
  output = saturate(output);
}
