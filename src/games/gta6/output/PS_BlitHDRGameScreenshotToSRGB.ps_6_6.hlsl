// The HDR game screenshot blit: converts the linear AP1 frame to a
// gamma-2.2 BT.709 image for screenshot export.

#include "../color.hlsli"
#include "../tonemap/photocurrent_drt.hlsli"
#include "../tonemap/psychov.hlsli"
#include "../tonemap/vanilla_plus.hlsli"
#include "./output.hlsli"

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 COLOR: COLOR,
    linear float2 TEXCOORD: TEXCOORD) : SV_Target {
  uint slot = GetPassSlot();
  Texture2D<float4> frame_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
  SlotBuffer hdr = LoadSlotBuffer(slot + 32u);

  float3 frame = frame_texture.SampleLevel(s0, TEXCOORD, 0.f).rgb;

  if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA) {
    // RenoDX tone mappers already write final display nits with diffuse white
    // at Game Brightness, so skip the game's brightness mapping and adapt
    // D60 -> D65 when converting AP1 -> BT.709.
    float3 color = frame / RENODX_DIFFUSE_WHITE_NITS;
    float peak_ratio = RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;

    if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_SDR && peak_ratio > 1.f) {
      float3x3 to_space = renodx::color::IDENTITY_MAT;
      float3x3 to_bt709 = renodx::color::AP1_TO_BT709_MAT;
      float3 white = 1.f;

      if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_PHOTOCURRENT_DRT) {
        to_space = mul(photocurrent_drt::BT709_TO_M16, renodx::color::AP1_TO_BT709_MAT);
        to_bt709 = photocurrent_drt::M16_TO_BT709;
        white = photocurrent_drt::WHITE_M16;
      } else if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_PSYCHOV) {
        to_space = mul(renodx::tonemap::psychov::CUSTOM_PSYCHO37_BT709_TO_LMS, renodx::color::AP1_TO_BT709_MAT);
        to_bt709 = renodx::tonemap::psychov::CUSTOM_PSYCHO37_LMS_TO_BT709;
        white = renodx::tonemap::psychov::CUSTOM_PSYCHO37_WHITE_LMS;
      }

      // Mid grey in Game-Brightness-relative display units, shared by Vanilla+,
      // PhotocurrentDRT and PsychoV after the 0.9811 dark -> dim surround power.
      float mid_grey = pow(vanilla_plus::MID_Y / vanilla_plus::SDR_WHITE, 0.9811f);

      color = mul(to_space, color) / white;
      color = renodx::tonemap::CInfinityRollOff(color, 1.f.xxx, mid_grey.xxx, 1.5f, peak_ratio.xxx);
      color = mul(to_bt709, color * white);
    } else {
      color = mul(renodx::color::AP1_TO_BT709_MAT, color);
    }

    return float4(pow(saturate(color), 1.f / 2.2f), 1.f);
  }

  float shoulder_start = hdr.Float(HDR_SHOULDER_START);
  float shoulder_strength = hdr.Float(HDR_SHOULDER_STRENGTH);
  float paper_white = hdr.Float(HDR_LOW_LUMINANCE_SCALE);
  float pivot = hdr.Float(HDR_CURVE_PIVOT);
  float input_scale = hdr.Float(HDR_INPUT_LUMINANCE_SCALE);
  float output_scale = hdr.Float(HDR_OUTPUT_LUMINANCE_SCALE);

  float3 ap1 = max(0.f, mad(output_scale, mad(input_scale, frame, -pivot), pivot));

  float3 weights = GAME_AP1_TO_XYZ_MAT[1];
  float y = mad(weights.b, ap1.b, mad(weights.r, ap1.r, weights.g * ap1.g));
  float start = paper_white * shoulder_start;
  float excess = max(0.f, y - start);
  float shoulder = mad(excess, 1.f / mad(excess * (1.f / max(1e-6f, paper_white - start)), shoulder_strength, 1.f), min(y, start));
  ap1 *= shoulder * (1.f / max(1e-6f, y));

  float3 bt709 = mul(GAME_XYZ_TO_BT709_MAT, mul(GAME_AP1_TO_XYZ_MAT, ap1));
  return float4(pow(saturate(bt709 * (1.f / paper_white)), 1.f / 2.2f), 1.f);
}
