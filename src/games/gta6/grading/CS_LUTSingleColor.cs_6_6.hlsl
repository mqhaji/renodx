// Writes a grading LUT that fades every color toward one color.

#include "./grading.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 SV_DispatchThreadID: SV_DispatchThreadID) {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadSlotBuffer(slot + 32u);
  uint2 size = params.Uint4(GRADE_LUT_SIZE).xy;
  if (any(SV_DispatchThreadID >= size.y)) return;

  float3 color = quasilog::Decode(SV_DispatchThreadID * asfloat(size.x));
  float4 fade = asfloat(params.Uint4(GRADE_FADE));
  color = lerp(color, fade.rgb, fade.a);

  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  output[SV_DispatchThreadID] = float4(quasilog::Encode(color), 1.f);
}
