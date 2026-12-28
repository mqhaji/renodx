// Port of the native second lens flare pass, which adds five tinted ghosts.
// Enhanced bloom keeps them and fades samples to zero outside the working region.
#include "bloom_native.hlsli"

// Each ghost is the first pass's image around the flare's center, larger or
// smaller by its distance and upside down where that is negative.
// m_localParam[2]: the ghosts' color in xyz and their spread in w.
static const uint GHOST_COUNT = 5u;
static const float GHOST_DISTANCES[GHOST_COUNT] = {1.0 / 0.16, -1.0 / 0.26, -1.0 / 0.67, -1.0 / 1.11, -1.0 / 1.43};
static const float3 GHOST_TINTS[GHOST_COUNT] = {float3(0.5, 0.3, 0.4), float3(0.1, 0.4, 0.7), float3(0.1, 0.2, 0.2), float3(0.3, 0.1, 0.1), float3(0.2, 0.2, 0.08)};

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0) {
  if (CUSTOM_BLOOM_TYPE >= 0.5f) {
    uint width, height;
    inImage.GetDimensions(width, height);
    const uint2 work_size = min(uint2(width, height), BLOOM_WORK_SIZE);
    if (any(position.xy >= float2(work_size))) {
      output = 0.f;
      return;
    }
    const float2 center = 0.5f;
    const float2 offset = (position.xy / float2(work_size) - center) * 0.5f * g_psObject.m_localParam[2].w;
    float4 ghosts = 0.f;
    [unroll]
    for (uint i = 0u; i < GHOST_COUNT; ++i) {
      const float2 source_pixel = (center + offset * GHOST_DISTANCES[i]) * float2(work_size);
      // Fade the bilinear footprint to zero instead of repeating an edge texel.
      const float2 coverage = saturate(source_pixel + 0.5f) * saturate(float2(work_size) - source_pixel + 0.5f);
      const float2 pixel = clamp(source_pixel, 0.5f, float2(work_size) - 0.5f);
      const float4 color = inImage.SampleLevel(g_samplerLinear_Clamp, pixel / float2(width, height), 0.f) * (coverage.x * coverage.y);
      ghosts += float4(color.rgb * GHOST_TINTS[i], color.a);
    }
    ghosts.rgb *= g_psObject.m_localParam[2].xyz;
    output = float4(ghosts.rgb, saturate(ghosts.a));
    return;
  }

  const float2 center = g_psObject.m_localParam[0].xy;
  const float2 offset = (position.xy * g_psSystem.m_renderBuffer.zw - center) * 0.5 * g_psObject.m_localParam[2].w;
  output = 0.0;
  [unroll]
  for (uint i = 0u; i < GHOST_COUNT; ++i) {
    output += inImage.Sample(g_samplerLinear_Clamp, offset * GHOST_DISTANCES[i] + center) * float4(GHOST_TINTS[i], 1.0);
  }
  output.rgb *= g_psObject.m_localParam[2].xyz;
  output = saturate(output);
}
