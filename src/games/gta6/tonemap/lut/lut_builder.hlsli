// Bakes the game's ACES tone map into a 3D LUT, one texel per thread.
// Each LUT builder sets:
//   LUT_SHAPER: how a texel's coordinates decode to linear BT.709 (LUT_SHAPER_*).
//   LUT_GAMUT_COMPRESSION: 1 runs ACES reference gamut compression first.
//   LUT_DISPLAY_OUTPUT: 1 encodes for the display (ACES 1.0 splines only);
//     0 writes ToneMapForOutput for the post shader and the output pass.

#include "../../quasilog.hlsli"
#include "../tonemap.hlsli"

#define LUT_SHAPER_QUASI_LOG 0  // quasilog::Decode(coordinate)
#define LUT_SHAPER_LINEAR    1  // (coordinate - offset) / scale
#define LUT_SHAPER_LOG2      2  // exp2((coordinate - offset) / scale)
#define LUT_SHAPER_PQ        3  // (PQ nits - offset) / scale

// LUT description buffer.
static const uint LUT_CODING = 0;             // float4: 1 / (size - 1), unused, scale, offset
static const uint LUT_GAMUT_LIMITS = 16;      // float3: cyan, magenta, yellow
static const uint LUT_GAMUT_THRESHOLDS = 28;  // float3
static const uint LUT_GAMUT_EXPONENT = 40;

[numthreads(16, 16, 1)]
void main(uint3 SV_DispatchThreadID: SV_DispatchThreadID) {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadParamBuffer(slot);
  SlotBuffer lut = LoadSlotBuffer(slot + 64u);
  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];

  // --- Texel coordinates -> linear BT.709 ---
  float4 coding = asfloat(lut.Uint4(LUT_CODING));
  float3 coord = SV_DispatchThreadID * coding.x;
#if LUT_SHAPER == LUT_SHAPER_QUASI_LOG
  float3 scene = max(1e-12f, quasilog::Decode(coord));
#elif LUT_SHAPER == LUT_SHAPER_LINEAR
  float3 scene = (coord - coding.w) / coding.z;
#elif LUT_SHAPER == LUT_SHAPER_LOG2
  float3 scene = exp2((coord - coding.w) / coding.z);
#else
  float3 scene = (renodx::color::pq::Decode(coord, 1.f) - coding.w) / coding.z;
#endif

  float3 aces = ap0::from::BT709(scene);
#if LUT_GAMUT_COMPRESSION
  // PhotocurrentDRT and PsychoV handle wide-gamut input themselves.
  if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_PHOTOCURRENT_DRT && RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_PSYCHOV) {
    float3 ap1 = ApplyAcesGamutCompression(
        mul(renodx::color::AP0_TO_AP1_MAT, aces),
        lut.Float3(LUT_GAMUT_LIMITS), lut.Float3(LUT_GAMUT_THRESHOLDS), lut.Float(LUT_GAMUT_EXPONENT));
    aces = mul(renodx::color::AP1_TO_AP0_MAT, ap1);
  }
#endif

#if LUT_DISPLAY_OUTPUT
  // --- ACES 1.0 ODT: tone scale, black..white -> 0..1, surround, saturation ---
  // The chroma boost reads the 48-nit cinema range as 100 nits.
  float3 linear_cv = ToneMapToLinearCv(aces, LoadToneMapConfig(params, ODT_C9, 100.f / 48.f), params);
  output[SV_DispatchThreadID] = float4(EncodeForDisplay(linear_cv, params, PARAM_DISPLAY, PARAM_ENCODING), 1.f);
#else
  output[SV_DispatchThreadID] = float4(ToneMapForOutput(aces, params), 1.f);
#endif
}
