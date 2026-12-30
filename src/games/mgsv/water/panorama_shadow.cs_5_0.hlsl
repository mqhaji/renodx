// SPDX-License-Identifier: MIT
// The structures' shadow on the sea past the game's shadow maps (ocean.hpp,
// ocean.hlsli), in an ocean draw's command list with the draw's constants bound.
// Every surface the panorama holds is moved along the sun's light into a map
// across it, which keeps how far toward the sun the last one there is.
#include "./panorama.hlsli"

Texture2D<float4> panorama : register(t0);
// SeaShadowPosition's distance as its bits, which sort like the numbers.
RWTexture2D<uint> shadow : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  uint size, height;
  panorama.GetDimensions(size, height);
  const float distance = panorama.Load(int3(id.xy, 0)).a;
  if (!(distance > 0.0 && distance < 0.5 * PANORAMA_SKY)) return;
  const float3 direction = SkyEnvironmentDirection((float2(id.xy) + 0.5) / float(size));
  const float3 place = SeaShadowPosition(g_psScene.m_eyepos.xyz + direction * distance, g_psObject.m_localParam[0].xyz);
  if (!(place.z > 0.0)) return;
  // A panorama texel spans about 3.5 / size radians; half as much again closes
  // the gaps between neighbors. The map's edge stays empty, so that past it the
  // sun shines.
  const float2 reach = 2.6 / float(size) * distance / SEA_SHADOW_TEXEL_UNITS;
  const int2 first = max(int2(floor(place.xy - reach)), 1);
  const int2 last = min(min(int2(floor(place.xy + reach)), first + 3), SEA_SHADOW_TEXELS - 2);
  for (int row = first.y; row <= last.y; ++row) {
    for (int column = first.x; column <= last.x; ++column) {
      InterlockedMax(shadow[int2(column, row)], asuint(place.z));
    }
  }
}
