// A tone-mapped copy of the frame for the UI blur.
// Slots from the pass's first slot: 0 frame, 32 parameters.

#include "./blur.hlsli"

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = GetPassSlot();
  Texture2D<float4> frame = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  float4 color = frame.Sample(s0, TEXCOORD);
  return float4(ToneMapForUiBlur(color.rgb, LoadSlotBuffer(slot + 32u)), color.a);
}
