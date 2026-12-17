// The HDR calibration menu's paper-white page: tone maps the menu's linear
// BT.709 image as the TonemapOnly LUT builders do, for the output pass.

#include "./tonemap.hlsli"

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 COLOR: COLOR,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadParamBuffer(slot);
  Texture2D<float4> scene_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];

  float3 scene = scene_texture.SampleLevel(s0, TEXCOORD, 0.f).rgb;

  return float4(ToneMapForOutput(ap0::from::BT709(scene), params), 1.f);
}
