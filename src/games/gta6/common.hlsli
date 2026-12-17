#ifndef SRC_GAMES_GTA6_COMMON_HLSLI_
#define SRC_GAMES_GTA6_COMMON_HLSLI_

#include "./shared.h"

// Root constants (b0): the engine's user data for each draw or dispatch,
// eight words in compute shaders and twelve in pixel shaders. Declared as
// uint4 rows: an int[n] would put each element in its own register.
#if __SHADER_TARGET_STAGE == __SHADER_STAGE_COMPUTE
cbuffer cb0 : register(b0) {
  uint4 root_constants[2];
};

// The pass's first slot is word 5.
uint GetPassSlot() {
  return root_constants[1].y;
}
#else
cbuffer cb0 : register(b0) {
  uint4 root_constants[3];
};

// Word 9 picks a row, counted from row 2; the pass's first slot is its .x.
uint GetPassSlot() {
  return root_constants[2u + root_constants[2].y].x;
}
#endif

SamplerState s0 : register(s0);

// The engine's slot table: t252 holds one descriptor-heap index per 32 slot
// units. A negative buffer index selects the engine's fallback buffer, where
// the data starts at index << 4. Parameter buffers keep their base in t253.
ByteAddressBuffer t252_space1 : register(t252, space1);
ByteAddressBuffer t253_space1 : register(t253, space1);

static const uint HEAP_SIZE = 1000000u;  // D3D12 tier 1-2 shader-visible heap limit
static const uint FALLBACK_BUFFER_INDEX = 606783u;
static const uint PARAM_BASE_COUNT = 1u << 21;  // entries in t253

uint GetSlotDescriptor(uint slot) {
  return min(t252_space1.Load((slot >> 5) << 2), HEAP_SIZE - 1u);
}

// A buffer from the slot table, read at byte offsets from its base.
struct SlotBuffer {
  ByteAddressBuffer data;
  uint base;

  uint Uint(uint offset) {
    return data.Load(base + offset);
  }
  uint4 Uint4(uint offset) {
    return data.Load4(base + offset);
  }
  float Float(uint offset) {
    return asfloat(data.Load(base + offset));
  }
  float2 Float2(uint offset) {
    return asfloat(data.Load2(base + offset));
  }
  float3 Float3(uint offset) {
    return asfloat(data.Load3(base + offset));
  }
  float4 Float4(uint offset) {
    return asfloat(data.Load4(base + offset));
  }
  float3x3 Float3x3(uint offset) {
    return float3x3(Float3(offset), Float3(offset + 12), Float3(offset + 24));
  }
};

SlotBuffer LoadSlotBuffer(uint slot) {
  int index = asint(t252_space1.Load((slot >> 5) << 2));
  SlotBuffer buffer;
  buffer.data = ResourceDescriptorHeap[min(index < 0 ? FALLBACK_BUFFER_INDEX : (uint)index, HEAP_SIZE - 1u)];
  buffer.base = index < 0 ? (uint)(index << 4) : 0u;
  return buffer;
}

SlotBuffer LoadParamBuffer(uint slot) {
  SlotBuffer buffer = LoadSlotBuffer(slot);
  int index = asint(t252_space1.Load((slot >> 5) << 2));
  if (index >= 0) buffer.base = t253_space1.Load(min((uint)index, PARAM_BASE_COUNT - 1u) << 2);
  return buffer;
}

// The engine's blue noise (64x64, 32 slices) at a pixel, mapped to -1..1.
// Triangular reshapes it to a triangular distribution.
float SampleBlueNoise(Texture2DArray<float4> noise_texture, uint2 position, uint slice, bool use_triangular) {
  float noise = noise_texture.Load(int4(position & 63u, slice, 0)).x * 2.f - 1.f;
  return use_triangular ? sign(noise) * (1.f - sqrt(1.f - abs(noise))) : noise;
}

#endif  // SRC_GAMES_GTA6_COMMON_HLSLI_
