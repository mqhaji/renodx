// SPDX-License-Identifier: MIT
#include "../../../../shaders/color/srgb.hlsl"
#include "../../shared.h"
#include "common.hlsli"

// Run on D3D11 at the game's late reflection compositor, after sky, forward
// lighting and fog have drawn and before the reflections are added. The
// reflections were traced earlier in the frame, on D3D12, from the previous
// frame's scene. This pass:
//   u0 records this frame's scene for the next frame's rays: linear light
//      without the sun's and moon's discs, with the G-buffer's view depth in
//      alpha (0: no usable color);
//   u1 marks the pixels that take the traced result (bound only when this
//      frame was traced).

Texture2D<float4> late_scene : register(t0);
Texture2D<float4> native_depth : register(t1);
// The depth target at the compositor: the G-buffer depth plus every forward
// draw since that wrote depth.
Texture2D<float> scene_depth : register(t2);
// The environment light composition exported; negative alpha: none to replace.
Texture2D<float4> receiver_environment : register(t3);
RWTexture2D<float4> scene_output : register(u0);
RWTexture2D<float> ready_output : register(u1);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  const uint2 size = uint2(buffer_width, buffer_height);
  if (any(id.xy >= size)) return;
  const int2 pixel = id.xy;
  const float depth = native_depth.Load(int3(pixel, 0)).x;
  // The late scene is an FP16 target holding extended sRGB. Decode it once here
  // so tracing works in linear light. It already contains sky, direct light,
  // fog and forward-drawn light.
  const float4 late = late_scene.Load(int3(pixel, 0));
  float3 radiance = late.rgb;
#if FIX_UNORM_SRGB
  radiance = renodx::color::srgb::Decode(max(radiance, 0.0));
#endif
  // Surfaces already reflect the sun and moon in the game's light draws. Where
  // the physical sky drew their discs, alpha is minus the discs' share of the
  // pixel's light, and below -1 where a disc is brighter than the pixel shows
  // (atmosphere/sky/sky.hlsli).
  if (depth <= 0.0) radiance *= 1.0 - saturate(-late.a);
  scene_output[pixel] = all(isfinite(radiance)) ? float4(min(radiance, 65504.0), min(GetReflectionDepth(depth), MAX_STORED_DEPTH)) : 0.0;
  // Every forward draw that wrote depth (forward models, glass, the Fulton
  // wormhole) is nearer in the scene depth than the G-buffer. Such a pixel
  // shows that layer, not the surface the G-buffer describes, so it takes no
  // reflection. A layer within the surface's own thickness is part of it
  // instead (a lamp's cover, the coat over an eye): the surface shows through
  // it, and left out it would keep the game's raw environment light while
  // everything around it takes the traced reflection.
  // Reverse Z: nearer is larger. Without the scene depth every surface counts.
  uint scene_depth_width, scene_depth_height;
  scene_depth.GetDimensions(scene_depth_width, scene_depth_height);
  const float layer_depth = scene_depth.Load(int3(pixel, 0));
  const bool covered = all(uint2(scene_depth_width, scene_depth_height) == size) && layer_depth > depth
                       && GetReflectionDepth(depth) - GetReflectionDepth(layer_depth) > REFLECTION_SURFACE_THICKNESS;
  ready_output[pixel] = !covered && receiver_environment.Load(int3(pixel, 0)).a >= 0.0 ? 1.0 : 0.0;
}
