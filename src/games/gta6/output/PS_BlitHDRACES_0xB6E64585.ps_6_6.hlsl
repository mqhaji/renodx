// The HDR output pass: takes the frame in linear AP1 (scene and UI), applies
// the brightness mapping and a highlight shoulder, then the ACES ODT's
// display conversion and encoding (always BT.2020 PQ) into the swap chain.

#include "../display.hlsli"
#include "./output.hlsli"

// Display buffer: the display block at 0 and the encoding block here.
static const uint OUTPUT_ENCODING = 80;

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 COLOR: COLOR,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = PassSlot();
  SlotBuffer display = LoadParamBuffer(slot);
  Texture2DArray<float4> noise_texture = ResourceDescriptorHeap[SlotDescriptor(slot + 32u)];
  Texture2D<float4> frame_texture = ResourceDescriptorHeap[SlotDescriptor(slot + 64u)];
  SlotBuffer hdr = LoadSlotBuffer(slot + 96u);
  SlotBuffer draw = LoadSlotBuffer(slot + 128u);

  float4 frame = frame_texture.SampleLevel(s0, TEXCOORD, 0.f);

  if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_SDR) {
    // The frame is the game's SDR image (ToneMapForOutput), shown as on a
    // gamma 2.4 display with white at Game Brightness.
    float3 bt2020 = mul(renodx::color::BT709_TO_BT2020_MAT, pow(saturate(frame.rgb), 2.4f));
    float3 pq = renodx::color::pq::Encode(bt2020, RENODX_DIFFUSE_WHITE_NITS);
    return float4(ApplyDither(pq, uint2(SV_Position.xy), draw, noise_texture), frame.a);
  }

  // --- Brightness mapping (the UI blit applies its inverse) ---
  // The game's values make this black + ratio * (x - black): paper white
  // scales the tone-mapped frame, so the peak only lands at paper white 50.
  float pivot = hdr.Float(HDR_CURVE_PIVOT);
  float input_scale = hdr.Float(HDR_INPUT_LUMINANCE_SCALE);
  float output_scale = hdr.Float(HDR_OUTPUT_LUMINANCE_SCALE);
  float3 ap1 = max(0.f, pivot + output_scale * (input_scale * frame.rgb - pivot));

  // --- Highlight shoulder on AP1 luminance ---
  // Linear up to the start, then excess / (1 + excess / range * strength).
  float peak = hdr.Float(HDR_SHOULDER_PEAK);
  float start = peak * hdr.Float(HDR_SHOULDER_START);
  float strength = hdr.Float(HDR_SHOULDER_STRENGTH);
  float y = renodx::color::y::from::AP1(ap1);
  float excess = max(0.f, y - start);
  float shoulder = min(y, start) + excess / (1.f + excess / max(1e-6f, peak - start) * strength);
  ap1 *= shoulder / max(1e-6f, y);

  float3 output = EncodeForDisplay(ap1, display, 0u, OUTPUT_ENCODING);
  output = ApplyDither(output, uint2(SV_Position.xy), draw, noise_texture);

  return float4(output, frame.a);
}
