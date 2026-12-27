// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_RENDERING_RANDOM_HLSLI_
#define SRC_GAMES_MGSV_RENDERING_RANDOM_HLSLI_

// Three values in [0, 1) per seed (Jarzynski and Olano's pcg3d).
float3 Random3(uint3 seed) {
  uint3 v = seed * 1664525u + 1013904223u;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  return float3(v) * (1.0 / 4294967296.0);
}

#endif  // SRC_GAMES_MGSV_RENDERING_RANDOM_HLSLI_
