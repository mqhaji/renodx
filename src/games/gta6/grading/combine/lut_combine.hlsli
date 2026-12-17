// Blends look LUTs into the grading LUT, one texel per thread. All LUTs are
// QuasiLog encoded. The input is the texel's own color, or that color through a
// base LUT. Each look LUT is sampled with the input, and the output is a
// weighted sum in linear of the input and the looks.
// Each variant sets:
//   LOOK_LUT_COUNT: 4, 8, 15 or 16 (LUTs 0 to count - 1).
//   USE_BASE_LUT: 1 runs the input through LUT 15 first.

#include "../grading.hlsli"

static const uint BASE_LUT = 15;

// Slot of each LUT, in the engine's descriptor order.
static const uint LUT_SLOTS[16] = { 96, 0, 224, 320, 64, 384, 416, 128, 448, 192, 480, 288, 352, 160, 256, 32 };

float3 SampleLut(uint slot, uint lut, float3 code, SlotBuffer params) {
  Texture3D<float4> texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + LUT_SLOTS[lut])];
  float2 remap = params.Float2(GRADE_LUT_REMAP + lut * 16u);
  return quasilog::Decode(texture.SampleLevel(s0, mad(remap.x, code, remap.y), 0.f).rgb);
}

[numthreads(8, 8, 1)]
void main(uint3 SV_DispatchThreadID: SV_DispatchThreadID) {
  uint slot = GetPassSlot();
  SlotBuffer params = LoadSlotBuffer(slot + 544u);
  uint2 size = params.Uint4(GRADE_LUT_SIZE).xy;
  if (any(SV_DispatchThreadID >= size.y)) return;

  float3 code = SV_DispatchThreadID * asfloat(size.x);
#if USE_BASE_LUT
  float3 input = SampleLut(slot, BASE_LUT, code, params);
  code = quasilog::Encode(input);
#else
  float3 input = quasilog::Decode(code);
#endif

  float3 graded = params.Float(GRADE_INPUT_WEIGHT) * input;
  [unroll]
  for (uint lut = 0; lut < LOOK_LUT_COUNT; ++lut) {
    graded += params.Float(GRADE_WEIGHTS + lut * 16u) * SampleLut(slot, lut, code, params);
  }

  RWTexture3D<float4> output = ResourceDescriptorHeap[GetSlotDescriptor(slot + 512u)];
  output[SV_DispatchThreadID] = float4(quasilog::Encode(graded), 1.f);
}
