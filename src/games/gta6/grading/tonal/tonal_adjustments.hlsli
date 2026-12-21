// Builds the grading LUT from tonal adjustment layers, one texel per thread.
// Each layer is applied to the input on its own: contrast and offset, gamma,
// saturation, then a shadow and midtone tint that fades out in the highlights.
// The output is a weighted sum in linear of the input and every layer's result.
// Each variant sets TONAL_LAYER_COUNT: 4, 8 or 16.

#include "../grading.hlsli"

float3 ApplyTonalLayer(float3 color, uint layer, SlotBuffer params) {
  uint entry = layer * 16u;
  color = max(0.f, mad(params.Float3(GRADE_CONTRAST + entry), color - 0.5f, 0.5f) + params.Float3(GRADE_OFFSET + entry));
  color = pow(color, params.Float(GRADE_GAMMA + entry));
  float luma = dot(color, GRADE_LUMA_WEIGHTS);
  color = max(0.f, lerp(luma, color, params.Float(GRADE_SATURATION + entry)));

  float4 shadows = asfloat(params.Uint4(GRADE_SHADOW_TINT + entry));
  float4 midtones = asfloat(params.Uint4(GRADE_MIDTONE_TINT + entry));
  float3 tint = lerp(shadows.rgb, midtones.rgb, saturate(luma / shadows.w));
  float highlights = saturate((luma + (midtones.w - 1.f)) / max(0.01f, midtones.w));
  return lerp(color * tint, color, highlights);
}

[numthreads(8, 8, 1)]
void main(uint3 SV_DispatchThreadID: SV_DispatchThreadID) {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadSlotBuffer(slot + 32u);
  uint2 size = params.Uint4(GRADE_LUT_SIZE).xy;
  if (any(SV_DispatchThreadID >= size.y)) return;

  float3 color = quasilog::Decode(SV_DispatchThreadID * asfloat(size.x));
  float3 graded = params.Float(GRADE_INPUT_WEIGHT) * color;
  for (uint layer = 0; layer < TONAL_LAYER_COUNT; ++layer) {
    graded += params.Float(GRADE_WEIGHTS + layer * 16u) * ApplyTonalLayer(color, layer, params);
  }

  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  output[SV_DispatchThreadID] = float4(quasilog::Encode(graded), 1.f);
}
