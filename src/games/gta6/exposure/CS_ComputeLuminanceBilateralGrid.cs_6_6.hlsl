// The local exposure grid. Each 64x64 screen tile bins its pixels' log
// luminance into 32 bins between the exposure's min and max, and writes one
// 3D texel per tile and bin. The post shader's local exposure reads it.

#include "../post.hlsli"

static const uint BIN_COUNT = 32u;

// One 32-bin histogram per thread. Each entry packs 16.16 fixed point:
// weight in the low half and weight * normalized log luminance in the high.
groupshared uint histograms[64 * BIN_COUNT];

[numthreads(64, 1, 1)]
void main(uint3 SV_GroupID: SV_GroupID, uint SV_GroupIndex: SV_GroupIndex) {
  uint2 thread = uint2(SV_GroupIndex % 8u, SV_GroupIndex / 8u);
  uint histogram = (thread.x * 8u + thread.y) * BIN_COUNT;
  for (uint i = 0; i < BIN_COUNT; ++i) histograms[histogram + i] = 0u;

  uint slot = GetPassSlot();
  Texture2D<float4> exposure = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  Texture2D<float4> scene = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];
  SlotBuffer params = LoadSlotBuffer(slot + 128u);

  // Exposure texel 4 holds the luminance range; texels 2 and 3 feed the gradients.
  float2 luminance_range = exposure.Load(int3(4, 0, 0)).yz;
  float3 exposure_2 = exposure.Load(int3(2, 0, 0)).rgb;
  float3 exposure_3 = exposure.Load(int3(3, 0, 0)).rgb;
  float4 bloom_weights = params.Float4(0);  // x: postfx_intensity_bloom, y: postfx_vignette_bloom_intensity
  float vignette_intensity = params.Float4(32).w;
  float4 screen = params.Float4(240);  // 1 / width, 1 / height, width, height
  uint2 size = asuint(screen.zw);

  float log_min = log2(luminance_range.x + 1e-8f);
  float log_range = max(1e-8f, log2(luminance_range.y + 1e-8f) - log_min);

  // Word 4 is a second slot, not the pass's.
  float scale = LoadParamBuffer(root_constants[1].x + 128u).Float(0);
  bool is_renodx_tone_map = RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA && RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_SDR;
  bool use_gradient_strength = is_renodx_tone_map && RENODX_DYNAMIC_GRADIENT_STRENGTH != 1.f;

  for (uint row = 0; row < 64u; row += 8u) {
    uint y = SV_GroupID.y * 64u + thread.y + row;
    float3 gradient_vertical = ComputeVerticalGradient(params, 16u, exposure_2, y + 0.5f, screen.y);

    for (uint column = 0; column < 64u; column += 8u) {
      uint x = SV_GroupID.x * 64u + thread.x + column;
      if (x >= size.x || y >= size.y) continue;

      float2 position = float2(x, y) + 0.5f;
      float3 gradient_horizontal = ComputeHorizontalGradient(params, 16u, exposure_3, position.x, screen.x);
      float3 color = scene.SampleLevel(s0, position * screen.xy, 0).rgb;
      if (use_gradient_strength) {
        color *= lerp(1.f, gradient_vertical * gradient_horizontal, RENODX_DYNAMIC_GRADIENT_STRENGTH);
      } else {
        color = color * gradient_vertical * gradient_horizontal;
      }

      // Blend toward the bloom pyramid (BloomTexture) by postfx_intensity_bloom
      // and postfx_vignette_bloom_intensity.
      if (asint(bloom_weights.x) != 0) {
        float vignette_mask = asint(vignette_intensity) != 0 ? ComputeVignetteMask(ComputeVignetteDistance(params, 16u, position, screen.xy)) * vignette_intensity : 0.f;
        if (is_renodx_tone_map) vignette_mask *= RENODX_VIGNETTE_STRENGTH;
        Texture2D<float4> bloom_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 64u)];
        float3 bloom = bloom_texture.SampleLevel(s0, position * screen.xy, 0).rgb;
        float bloom_weight = saturate(mad(saturate(vignette_mask), bloom_weights.y, bloom_weights.x));
        if (is_renodx_tone_map) bloom_weight *= RENODX_BLOOM_STRENGTH;
        color = mad(bloom - color, bloom_weight, color);
      }

      float luminance = min(max(luminance_range.x, ComputeExposureLuminance(color * scale)), luminance_range.y);
      float t = (log2(luminance + 1e-8f) - log_min) * (1.f / log_range);

      // Split between the two nearest bins.
      float bin_position = 31.f * saturate(t);
      float high = min(frac(bin_position), 0.99999994f);
      uint low_bin = min((uint)bin_position, BIN_COUNT - 1u);
      histograms[histogram + low_bin] += ((uint)(512.f * t * (1.f - high)) << 16) | ((uint)(512.f * (1.f - high)) & 0xFFFFu);
      histograms[histogram + min(low_bin + 1u, BIN_COUNT - 1u)] += ((uint)(512.f * t * high) << 16) | ((uint)(512.f * high) & 0xFFFFu);
    }
  }
  GroupMemoryBarrierWithGroupSync();

  // One thread per bin sums all histograms, in the game's order. x is the
  // weighted sum of log2 luminance, y the total weight.
  uint bin = SV_GroupIndex;
  if (bin >= BIN_COUNT) return;
  float inverse_range = 1.f / log_range;
  precise float range = 1.f / inverse_range;  // not folded back to log_range
  float log_sum = 0.f;
  float weight = 0.f;
  for (uint i = 0; i < 8u; ++i) {
    for (uint j = 0; j < 8u; ++j) {
      uint packed = histograms[(i + j * 8u) * BIN_COUNT + bin];
      float entry_weight = (packed & 0xFFFFu) * (1.f / 512.f);
      weight += entry_weight;
      log_sum = mad(mad(entry_weight * log_min, inverse_range, (packed >> 16) * (1.f / 512.f)), range, log_sum);
    }
  }
  RWTexture3D<float4> grid = ResourceDescriptorHeap[GetSlotDescriptor(slot + 96u)];
  grid[uint3(SV_GroupID.xy, bin)] = float4(log_sum, weight, log_sum, log_sum);
}
