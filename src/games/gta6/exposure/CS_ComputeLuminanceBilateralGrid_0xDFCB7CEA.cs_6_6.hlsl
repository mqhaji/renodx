// The local exposure grid. Each 64x64 screen tile bins its pixels' log
// luminance into 32 bins between the exposure's min and max, and writes one
// 3D texel per tile and bin. The post shader's local exposure reads it.

#include "../common.hlsli"

static const uint BIN_COUNT = 32u;

// One 32-bin histogram per thread. Each entry packs 16.16 fixed point:
// weight in the low half and weight * normalized log luminance in the high.
groupshared uint histograms[64 * BIN_COUNT];

[numthreads(64, 1, 1)]
void main(uint3 SV_GroupID: SV_GroupID, uint SV_GroupIndex: SV_GroupIndex) {
  uint2 thread = uint2(SV_GroupIndex % 8u, SV_GroupIndex / 8u);
  uint histogram = (thread.x * 8u + thread.y) * BIN_COUNT;
  for (uint i = 0; i < BIN_COUNT; ++i) histograms[histogram + i] = 0u;

  uint slot = PassSlot();
  Texture2D<float4> exposure = ResourceDescriptorHeap[SlotDescriptor(slot)];
  Texture2D<float4> scene = ResourceDescriptorHeap[SlotDescriptor(slot + 32u)];
  SlotBuffer params = LoadSlotBuffer(slot + 128u);

  // Exposure texel 4 holds the luminance range; texels 2 and 3 feed the tint.
  float2 luminance_range = exposure.Load(int3(4, 0, 0)).yz;
  float3 exposure_2 = exposure.Load(int3(2, 0, 0)).rgb;
  float3 exposure_3 = exposure.Load(int3(3, 0, 0)).rgb;
  float4 p0 = asfloat(params.Uint4(0));
  float4 p1 = asfloat(params.Uint4(16));
  float p2w = asfloat(params.Uint4(32)).w;
  float4 p3 = asfloat(params.Uint4(48));
  float4 p4 = asfloat(params.Uint4(64));
  float4 p5 = asfloat(params.Uint4(80));
  float4 p6 = asfloat(params.Uint4(96));
  float4 p7 = asfloat(params.Uint4(112));
  float4 p8 = asfloat(params.Uint4(128));
  float4 p9 = asfloat(params.Uint4(144));
  float4 p10 = asfloat(params.Uint4(160));
  float4 p11 = asfloat(params.Uint4(176));
  float4 p12 = asfloat(params.Uint4(192));
  float4 p13 = asfloat(params.Uint4(208));
  float tint_floor = asfloat(params.Uint4(224)).x;
  float4 screen = asfloat(params.Uint4(240));  // 1 / width, 1 / height, width, height
  uint2 size = asuint(screen.zw);

  // The post shader's screen-position tint: two three-point curves, one down
  // the screen (top, middle, bottom) and one across it (left, middle, right).
  float3 top = max(tint_floor, mad(p8.z, exposure_2.r, p5.xyz));
  float3 bottom = max(tint_floor, mad(p9.x, exposure_2.b, p7.xyz));
  float3 middle_y = max(tint_floor, mad(p8.w, exposure_2.g, p6.xyz));
  middle_y = mad(p13.z, (bottom + top) * 0.5f - middle_y, middle_y);
  float3 left = max(tint_floor, mad(p12.w, exposure_3.r, p9.yzw));
  float3 right = max(tint_floor, mad(p13.y, exposure_3.b, p11.yzw));
  float3 middle_x = max(tint_floor, mad(p13.x, exposure_3.g, p10.yzw));
  middle_x = mad(p13.w, (right + left) * 0.5f - middle_x, middle_x);

  float log_min = log2(luminance_range.x + 1e-8f);
  float log_range = max(1e-8f, log2(luminance_range.y + 1e-8f) - log_min);

  // Word 4 is a second slot, not the pass's.
  float scale = LoadParamBuffer(root_constants[1].x + 128u).Float(0);

  for (uint row = 0; row < 64u; row += 8u) {
    uint y = SV_GroupID.y * 64u + thread.y + row;
    float v = screen.y * (y + 0.5f);
    float top_weight = saturate(p5.w + saturate(p8.y * v));
    // The game rounds offsets from v as one mad, not from v itself.
    float bottom_weight = saturate(saturate(p8.x * saturate(mad(screen.y, y + 0.5f, -p6.w))) - p7.w);
    float3 upper = mad(middle_y - top, top_weight, top);
    float3 lower = mad(bottom - middle_y, bottom_weight, middle_y);
    float3 tint_y = mad(lower - upper, v, upper);

    for (uint column = 0; column < 64u; column += 8u) {
      uint x = SV_GroupID.x * 64u + thread.x + column;
      if (x >= size.x || y >= size.y) continue;

      float u = screen.x * (x + 0.5f);
      float left_weight = saturate(p10.x + saturate(p12.z * u));
      float right_weight = saturate(saturate(p12.y * saturate(mad(screen.x, x + 0.5f, -p11.x))) - p12.x);
      float3 left_half = mad(middle_x - left, left_weight, left);
      float3 right_half = mad(right - middle_x, right_weight, middle_x);
      float3 tint_x = mad(right_half - left_half, u, left_half);

      float3 color = scene.SampleLevel(s0, float2(u, v), 0).rgb * tint_y * tint_x;

      // Blend toward a second image, by a mask that eases out from an ellipse.
      if (asint(p0.x) != 0) {
        float mask = 0.f;
        if (asint(p2w) != 0) {
          float2 offset = float2(u - p1.x, mad(screen.y, y + 0.5f, -p1.y));
          float2 axes = p1.zw * float2(mad(p3.y, offset.y, p3.x * offset.x), mad(p3.w, offset.y, p3.z * offset.x));
          float radius = max(0.f, p4.w * mad(axes.x, axes.x, mad(axes.y, axes.y, -p4.x)));
          mask = radius < 1.f ? 1.f - exp2(-10.f * radius)
                              : 0.9980499744f + (radius > 1.f ? exp2(10.f * (radius - 2.f)) : 0.f);
          mask *= p2w;
        }
        Texture2D<float4> blend = ResourceDescriptorHeap[SlotDescriptor(slot + 64u)];
        float3 blend_color = blend.SampleLevel(s0, float2(u, v), 0).rgb;
        color = mad(blend_color - color, saturate(mad(saturate(mask), p0.y, p0.x)), color);
      }

      color *= scale;
      // precise keeps the game's order: scale first, then the weights.
      precise float luminance = mad(0.0721f, color.b, mad(0.2125f, color.r, 0.7154f * color.g));
      luminance = min(max(luminance_range.x, luminance), luminance_range.y);
      float t = (log2(luminance + 1e-8f) - log_min) * (1.f / log_range);

      // Split between the two nearest bins.
      float position = 31.f * saturate(t);
      float high = min(frac(position), 0.99999994f);
      uint low_bin = min((uint)position, BIN_COUNT - 1u);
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
  RWTexture3D<float4> grid = ResourceDescriptorHeap[SlotDescriptor(slot + 96u)];
  grid[uint3(SV_GroupID.xy, bin)] = float4(log_sum, weight, log_sum, log_sum);
}
