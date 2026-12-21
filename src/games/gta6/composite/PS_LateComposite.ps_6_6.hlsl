// The late composite (PS_LateComposite): after the menu blur, the vignette
// and film grain again on the linear frame in nits. With RenoDX's tone
// mappers they run on SDR's values, as in the post composite.
//
// Slots from the pass's first slot: 0 vignette, 64 scene, 128 parameters.

#include "./effects.hlsli"

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 TEXCOORD: TEXCOORD,
    linear float TEXCOORD1: TEXCOORD1) : SV_Target {
  uint slot = root_constants[2u + root_constants[2].z].y;
  float2 uv = TEXCOORD.xy;
  Texture2D<float4> scene = ResourceDescriptorHeap[GetSlotDescriptor(slot + 64u)];
  float4 color = scene.Sample(s0, uv);
  SlotBuffer params = LoadSlotBuffer(slot + 128u);

  bool use_sdr_effects = RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA;
  if (use_sdr_effects) color.rgb = EncodeForSdrEffects(color.rgb);
  color.rgb = ApplyVignette(color.rgb, params, slot, s0, uv, use_sdr_effects);
  color.rgb = ApplyFilmGrain(color.rgb, params, uv, use_sdr_effects);
  if (use_sdr_effects) color.rgb = DecodeFromSdrEffects(color.rgb);
  return color;
}
