// The HDR calibration menu's paper-white page: tone maps the menu's linear
// BT.709 image as the AP1 LUT builders do. Output is linear AP1 (D60) nits
// for the output pass.

#include "./tonemap.hlsli"

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 COLOR: COLOR,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = PassSlot();
  SlotBuffer params = LoadParamBuffer(slot);
  Texture2D<float4> scene_texture = ResourceDescriptorHeap[SlotDescriptor(slot + 32u)];

  float3 scene = scene_texture.SampleLevel(s0, TEXCOORD, 0.f).rgb;

  return float4(ToneMapToAp1(ap0::from::BT709(scene), params), 1.f);
}
