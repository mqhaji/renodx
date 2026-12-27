// Puts the UI over the scene at Present, after ReShade's effects
// (presentation/output/ui_compose.hpp): takes the scene back to the values the
// game blended its UI on, applies color + share x scene and encodes the result
// for the swap chain again. Where no UI drew, the scene passes through
// unchanged.
#include "swap_chain_encoding.hlsli"

Texture2D<float4> scene_image : register(t0);
Texture2D<float4> ui_color : register(t1);
Texture2D<float4> ui_share : register(t2);

float4 main(float4 position: SV_Position) : SV_Target {
  const int3 pixel = int3(int2(position.xy), 0);
  const float4 scene = scene_image.Load(pixel);
  const float3 color = ui_color.Load(pixel).rgb;
  const float3 share = ui_share.Load(pixel).rgb;
  if (all(color == 0.f) && all(share == 1.f)) return scene;
  return float4(EncodeForSwapChain(color + share * DecodeFromSwapChain(scene.rgb)), scene.a);
}
