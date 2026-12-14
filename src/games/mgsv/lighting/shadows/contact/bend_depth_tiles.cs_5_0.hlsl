// SPDX-License-Identifier: MIT
// MGSV depth ranges for culling Bend shadow tiles. See bend_classify.cs_5_0.hlsl.

#include "bend_common.hlsli"

Texture2D<float4> bend_depth : register(t0);

groupshared float3 block_ranges[64];

[numthreads(8, 8, 1)]
void main(uint3 thread: SV_DispatchThreadID, uint3 group: SV_GroupID, uint lane: SV_GroupIndex) {
  // One thread per block of BEND_DEPTH_BLOCK pixels a side. Depth is reversed,
  // and the trace reads a bad depth as the sky's 0, so this does too. x and y
  // are the block's lowest and highest depths, and z the lowest of its
  // surfaces alone (BEND_NO_SURFACE where the block is all sky).
  const uint2 size = uint2(bend_viewport.xy + 0.5);
  const uint2 first = thread.xy * BEND_DEPTH_BLOCK;
  float3 range = float3(BEND_NO_SURFACE, 0.0, BEND_NO_SURFACE);
  if (all(first < size)) {
    [loop]
    for (uint index = 0u; index < BEND_DEPTH_BLOCK * BEND_DEPTH_BLOCK; ++index) {
      float depth = bend_depth.Load(int3(min(first + uint2(index % BEND_DEPTH_BLOCK, index / BEND_DEPTH_BLOCK), size - 1u), 0)).x;
      depth = isfinite(depth) && depth > 0.0 ? depth : 0.0;
      range = float3(min(range.x, depth), max(range.y, depth), depth > 0.0 ? min(range.z, depth) : range.z);
    }
    bend_output[thread.xy] = float4(range, 0.0);
  }
  block_ranges[lane] = range;
  GroupMemoryBarrierWithGroupSync();
  if (lane != 0u) return;
  // The group's 64 blocks together, in the rows below the blocks'.
  [loop]
  for (uint block = 1u; block < 64u; ++block) {
    range = float3(min(range.x, block_ranges[block].x), max(range.y, block_ranges[block].y), min(range.z, block_ranges[block].z));
  }
  bend_output[uint2(group.x, (size.y + BEND_DEPTH_BLOCK - 1u) / BEND_DEPTH_BLOCK + group.y)] = float4(range, 0.0);
}
