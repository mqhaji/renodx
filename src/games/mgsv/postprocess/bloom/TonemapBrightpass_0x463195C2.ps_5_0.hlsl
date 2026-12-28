// Port of the native bloom bright pass. Enhanced bloom passes linear HDR color
// through without a threshold and keeps the native flare brightness in alpha.
#include "bloom_native.hlsli"

void main(
    float2 texcoord : TEXCOORD0,
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    uint width, height;
    inImage.GetDimensions(width, height);
    const uint2 work_size = min(uint2(width, height), BLOOM_WORK_SIZE);
    // Write only the native working rectangle, which the unchanged final copy reads.
    if (any(position.xy >= float2(work_size))) {
      output = float4(0.f, 0.f, 0.f, 1.f);
      return;
    }
    // Cancel the final copy's half-texel offset so the halo stays on its source.
    const float2 pixel = min(position.xy + 0.5f, float2(work_size) - 0.5f);
    const float4 color = inImage.SampleLevel(g_samplerLinear_Clamp, pixel / float2(width, height), 0.f);
    // Keep native flare selection bounded without limiting the HDR bloom color.
    const float packed_alpha = saturate(color.a);
    const float luminance = max(renodx::color::y::from::BT709(saturate(color.rgb)), 32.f * packed_alpha * packed_alpha);
    const float2 powers = float2(luminance, luminance * luminance);
    const float4 terms = min(float4(powers, powers.y * luminance, powers.y * powers.y), 32.f);
    // Preserve linear color; alpha carries the native flare brightness scale.
    output = float4(color.rgb, max(0.f, dot(g_psObject.m_localParam[0], terms)));
    return;
  }

  float4 color = saturate(inImage.Sample(g_samplerPoint_Wrap, position.xy * g_psSystem.m_renderBuffer.zw));
#if FIX_UNORM_SRGB
  color.rgb = renodx::color::srgb::Decode(color.rgb);
#endif
  // Alpha holds the brightness of what is brighter than the image can store.
  const float luminance = max(color.a * color.a * 32.0, dot(color.rgb, float3(0.2125, 0.7154, 0.0721)));
  // m_localParam[0]: what the luminance and its next three powers are multiplied by.
  const float4 powers = min(float4(luminance, luminance * luminance, luminance * luminance * luminance, luminance * luminance * luminance * luminance), 32.0);
  output = saturate(float4(color.rgb * dot(g_psObject.m_localParam[0], powers), 1.0));
}
