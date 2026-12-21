// The UI blur pyramid's first level: a 3x3 tent of the frame, tone mapped.
// Slots from the pass's first slot: 96 frame, 192 parameters (texel size
// at 0).

#include "./blur.hlsli"

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = GetPassSlot();
  Texture2D<float4> frame = ResourceDescriptorHeap[GetSlotDescriptor(slot + 96u)];
  SlotBuffer params = LoadSlotBuffer(slot + 192u);
  float2 texel = params.Float2(0);

  // Center 1/4; edges 1/8 at 0.75 texels; corners 1/16 at 0.67 texels.
  float2 edge = 0.75f * texel;
  float2 corner = 0.67f * texel;
  float3 edges = frame.Sample(s0, TEXCOORD + float2(-edge.x, 0.f)).rgb + frame.Sample(s0, TEXCOORD + float2(0.f, -edge.y)).rgb
                 + frame.Sample(s0, TEXCOORD + float2(edge.x, 0.f)).rgb + frame.Sample(s0, TEXCOORD + float2(0.f, edge.y)).rgb;
  float3 corners = frame.Sample(s0, TEXCOORD + float2(corner.x, -corner.y)).rgb + frame.Sample(s0, TEXCOORD - corner).rgb
                   + frame.Sample(s0, TEXCOORD + float2(-corner.x, corner.y)).rgb + frame.Sample(s0, TEXCOORD + corner).rgb;
  float3 color = mad(0.0625f, corners, mad(0.125f, edges, 0.25f * frame.Sample(s0, TEXCOORD).rgb));
  return float4(ToneMapForUiBlur(color, params), 1.f);
}
