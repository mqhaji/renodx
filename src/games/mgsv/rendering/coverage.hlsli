// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_RENDERING_COVERAGE_HLSLI_
#define SRC_GAMES_MGSV_RENDERING_COVERAGE_HLSLI_

// In the game's 8 x 8 ordered mask, rows y and 7 - y have complementary
// alpha ranks in each column. Their average is the tile mean. Keep the red
// threshold at the original pixel so vertex fades retain fractional coverage.
float4 SampleMeshCoverage(Texture2D<float4> mesh, SamplerState samp, float2 position) {
  float4 mask = mesh.Sample(samp, (position - 0.5) * (1.0 / 8.0));
  const uint2 pixel = uint2(position) & 7u;
  mask.a = 0.5 * (mask.a + mesh.Load(int3(pixel.x, 7u - pixel.y, 0)).a);
  return mask;
}

#endif  // SRC_GAMES_MGSV_RENDERING_COVERAGE_HLSLI_
