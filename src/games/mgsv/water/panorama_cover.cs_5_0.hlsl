// SPDX-License-Identifier: MIT
// What stands between the sea and the sky (water.hpp, ocean.hlsli): a small
// copy of the panorama (panorama.hlsli) that filters. Per texel, the share of
// the directions in it that hold a surface, and the means of one over their
// distances and of their light times that share, so all read back right from
// a blurred level. The panorama's edges meet below the camera. A border past them
// repeats what lies across, so that blurred reads leave no line there.
#include "./panorama.hlsli"

Texture2D<float4> panorama : register(t0);
RWTexture2D<float2> cover : register(u0);
// The light, and the share again.
RWTexture2D<float4> cover_light : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  uint size, height, cover_size;
  panorama.GetDimensions(size, height);
  cover.GetDimensions(cover_size, height);
  const uint samples = uint(PANORAMA_COVER_SPAN * float(size)) / cover_size;
  const int border = int((cover_size * samples - size) / 2u);
  const int last = int(size) - 1;
  float2 sum = 0.0;
  float3 light = 0.0;
  for (uint row = 0u; row < samples; ++row) {
    for (uint column = 0u; column < samples; ++column) {
      int2 texel = int2(id.xy * samples + uint2(column, row)) - border;
      // Past an edge the panorama goes on turned by half around its middle.
      if (texel.x < 0 || texel.x > last) texel = int2(texel.x < 0 ? -1 - texel.x : 2 * last + 1 - texel.x, last - texel.y);
      if (texel.y < 0 || texel.y > last) texel = int2(last - texel.x, texel.y < 0 ? -1 - texel.y : 2 * last + 1 - texel.y);
      const float4 seen = panorama.Load(int3(texel, 0));
      if (seen.a > 0.0 && seen.a < 0.5 * PANORAMA_SKY) {
        sum += float2(1.0, 1.0 / seen.a);
        light += seen.rgb;
      }
    }
  }
  cover[id.xy] = sum / float(samples * samples);
  cover_light[id.xy] = float4(light, sum.x) / float(samples * samples);
}
