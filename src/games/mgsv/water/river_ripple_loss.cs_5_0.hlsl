// SPDX-License-Identifier: MIT
// What a river's normal map loses with distance (river.hpp), once per map: for
// each of its levels, the variance of the slopes along a direction that the
// level has averaged away. The river blurs what it reflects by it (river.hlsli).
Texture2D<float4> normal_map : register(t0);
RWTexture2D<float> ripple_loss : register(u0);

static const uint THREADS = 16u;
// The texels a thread reads along each side of a level, spread over it.
static const uint THREAD_SAMPLES = 8u;

groupshared float losses[THREADS * THREADS];

// A thread's part of a level's variance.
float SumVariance(uint level, uint2 thread) {
  uint2 size;
  uint levels;
  normal_map.GetDimensions(level, size.x, size.y, levels);
  float sum = 0.0;
  for (uint index = 0u; index < THREAD_SAMPLES * THREAD_SAMPLES; ++index) {
    const uint2 place = thread + THREADS * uint2(index % THREAD_SAMPLES, index / THREAD_SAMPLES);
    // x in alpha and y in green, as DecodeNormalTexture; their means are zero.
    const float2 slope = normal_map.Load(uint3((2u * place + 1u) * size / (2u * THREADS * THREAD_SAMPLES), level)).ag * 2.0 - 1.0;
    sum += 0.5 * dot(slope, slope);
  }
  return sum;
}

// A group per level.
[numthreads(THREADS, THREADS, 1)]
void main(uint3 group: SV_GroupID, uint3 thread: SV_GroupThreadID, uint index: SV_GroupIndex) {
  losses[index] = SumVariance(0u, thread.xy) - SumVariance(group.x, thread.xy);
  GroupMemoryBarrierWithGroupSync();
  if (index != 0u) return;
  float sum = 0.0;
  for (uint other = 0u; other < THREADS * THREADS; ++other) {
    sum += losses[other];
  }
  ripple_loss[uint2(group.x, 0u)] = max(sum / float(THREADS * THREADS * THREAD_SAMPLES * THREAD_SAMPLES), 0.0);
}
