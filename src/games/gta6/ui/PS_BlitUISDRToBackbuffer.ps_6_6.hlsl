// The HDR UI blit: decodes the SDR UI to linear AP1 and applies the inverse
// of the output pass's brightness mapping (0xB6E64585), so the UI keeps its
// own brightness after the frame goes through that pass.

#include "../color.hlsli"
#include "../output/output.hlsli"

// Per-draw buffer: byte offsets (the dither's are in output/output.hlsli).
static const uint DRAW_ALPHA_EXPONENT = 48;
static const uint DRAW_USE_SRGB_DECODE = 52;  // 0: gamma 2.2

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 COLOR: COLOR,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = GetPassSlot();
  Texture2DArray<float4> noise_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  Texture2D<float4> ui_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];
  SlotBuffer hdr = LoadSlotBuffer(slot + 64u);
  SlotBuffer draw = LoadSlotBuffer(slot + 96u);

  float4 ui = ui_texture.SampleLevel(s0, TEXCOORD, 0.f);

  // --- SDR UI -> linear BT.709 -> AP1 ---
  float3 linear_bt709 = draw.Uint(DRAW_USE_SRGB_DECODE) != 0
                            ? renodx::color::srgb::Decode(ui.rgb)
                            : pow(ui.rgb, 2.2f);
  float3 ap1 = mul(renodx::color::AP0_TO_AP1_MAT, ap0::from::BT709(linear_bt709));

  if (RENODX_TONE_MAP_TYPE != renodx::draw::TONE_MAP_TYPE_VANILLA) {
    // The output pass shows the mod's tone mappers' frames as is.
    ap1 *= RENODX_GRAPHICS_WHITE_NITS;
  } else {
    // --- Inverse of the output pass's brightness mapping ---
    // The UI's target brightness blends from the low to the high scale as its
    // luminance rises past the transition start. The output pass maps x to
    // pivot + output_scale * (input_scale * x - pivot), so solve for x.
    float y = renodx::color::y::from::AP1(ap1);
    float transition = smoothstep(hdr.Float(HDR_TRANSITION_START), 1.f, y);
    float luminance_scale = lerp(hdr.Float(HDR_LOW_LUMINANCE_SCALE), hdr.Float(HDR_HIGH_LUMINANCE_SCALE), transition);

    float pivot = hdr.Float(HDR_CURVE_PIVOT);
    float output_scale = max(hdr.Float(HDR_OUTPUT_LUMINANCE_SCALE), 1e-6f);
    float input_scale = max(hdr.Float(HDR_INPUT_LUMINANCE_SCALE), 1e-6f);
    float mapped = pivot + (luminance_scale * y - pivot) / output_scale;
    ap1 *= mapped / (max(y, 1e-6f) * input_scale);
  }

  ap1 = ApplyDither(ap1, uint2(SV_Position.xy), draw, noise_texture);

  return float4(ap1, pow(ui.a, draw.Float(DRAW_ALPHA_EXPONENT)));
}
