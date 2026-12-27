// The UI as DLSS Frame Generation blends it
// (presentation/output/ui_compose.hpp), made after ReShade's overlay, which
// counts as UI: a color and an opacity such that color + (1 - opacity) x the
// frame without the UI gives the presented frame on the swap chain's values.
#include "swap_chain_encoding.hlsli"

Texture2D<float4> presented : register(t0);
Texture2D<float4> scene_image : register(t1);
Texture2D<float4> ui_color : register(t2);
Texture2D<float4> ui_share : register(t3);

float4 main(float4 position: SV_Position) : SV_Target {
  const int3 pixel = int3(int2(position.xy), 0);
  const float3 frame = presented.Load(pixel).rgb;
  const float3 scene = scene_image.Load(pixel).rgb;
  const float3 color = ui_color.Load(pixel).rgb;
  const float3 share = ui_share.Load(pixel).rgb;
  float opacity = 0.f;
  if (any(color != 0.f) || any(share != 1.f)) {
    // The game blends before the swap chain's encoding, NVIDIA after it. The line through the UI over
    // black and the UI over this scene gives the game's result for both and stays close between them, so
    // generated frames keep little of this frame's scene in the UI color. Its slope, what the UI keeps of
    // the scene, sets the opacity. The scene has a floor so a black one still gives a slope.
    const float3 reference = max(scene, 1.f / 1024.f);
    const float3 over_black = EncodeForSwapChain(color + share * DecodeFromSwapChain(0.f));
    const float3 kept = (EncodeForSwapChain(color + share * DecodeFromSwapChain(reference)) - over_black) / reference;
    opacity = 1.f - min(kept.r, min(kept.g, kept.b));
  }
  if (any(frame != scene)) {
    // NVIDIA needs a nonzero opacity wherever there is UI, additive UI and the overlay included, and
    // the color must not be negative, so where the frame keeps less of the scene than the opacity
    // says, the opacity rises.
    const float3 kept = frame / max(scene, 1e-6f);
    opacity = max(opacity, max(1.f / 255.f, 1.f - min(kept.r, min(kept.g, kept.b))));
  }
  opacity = saturate(opacity);
  return float4(max(frame - (1.f - opacity) * scene, 0.f), opacity);
}
