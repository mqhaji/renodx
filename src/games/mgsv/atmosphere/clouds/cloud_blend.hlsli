// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_

// The ports of the game's two cloud draws. With the scene copy bound they blend
// in linear light. The scene target holds sRGB-encoded values, and the host
// binds a copy of what it held just before the draw (runtime.hpp). Without that
// copy they keep the game's sRGB-encoded output.

#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"
#include "../fog/fog_read.hlsli"
#include "../sky/atmosphere.hlsli"

Texture2D<float4> cloud_scene_behind : register(t20);
// The sky change map (atmosphere/sky/sky_change.cs_5_0.hlsl), which the ports
// put on the clouds' light (SkyChange); null until the sky draw has made it.
Texture2D<float4> cloud_sky_change : register(t21);
// Near-field volumetric shafts and depth (fog/near_field.hpp), bound at t22..t23.
Texture2D<float4> near_fog_resolved : register(t22);
Texture2D<float4> near_fog_depth : register(t23);
// The game's 8 x 8 dither tile, bound with the cloud draws.
Texture2D<float4> inMesh : register(t15);

// The host binds the scene copy only for the Enhanced linear-light path.
bool CloudSceneCopyBound() {
  uint width = 0u;
  uint height = 0u;
  cloud_scene_behind.GetDimensions(width, height);
  return width > 0u;
}

// The game's cloud output: dither in linear light, clamp, sRGB encode, then
// premultiply. The dither stays only without temporal reconstruction, which
// would take its fixed pattern for detail.
float4 VanillaCloudOutput(float2 pixel, float4 color) {
  if (CUSTOM_RECONSTRUCTION_MODE == 0.0) {
    color += (inMesh.Sample(g_samplerPoint_Wrap, frac(pixel * 0.125)).x - 0.5) / 64.0;
  }
  color = max(color, 0.0);
  return float4(GammaCorrection(color.rgb) * color.a, color.a);
}

// Applies cubic B-spline far fog (and near-field volumetric shafts when t22..t23
// are bound in the main view) over cloud color before linear-light blending.
float3 ApplyCloudVolumetricFog(float3 cloud_color, float2 pixel, float2 clip_position, float fog_share, Texture2D<float4> fog_volume) {
  const float4 fog_far = ReadFurthestFog(fog_volume, g_samplerLinear_Clamp, clip_position, g_psScene.m_fogParam[1].y, true);
  uint near_w = 0u, near_h = 0u;
  near_fog_resolved.GetDimensions(near_w, near_h);
  if (near_w > 0u && near_h > 0u && CUSTOM_FOG_NEAR_FIELD_ACTIVE) {
    const float z_max = FogNearFieldMaxDepthRead(g_psScene.m_fogParam[1].x);
    const float2 sky_uv = pixel / g_psSystem.m_renderInfo.xy;
    const float4 near_f = SampleNearFieldFog(near_fog_resolved, near_fog_depth, g_samplerLinear_Clamp, sky_uv, z_max, true, z_max);
    if (CUSTOM_ATMOSPHERE_DEBUG_VIEW == 4.0) return near_f.rgb;
    const float4 vol_z0 = ReadVolumetricFog(fog_volume, g_samplerLinear_Clamp, clip_position, z_max, g_psScene.m_fogParam[1].xy, true);
    const float4 stitched = StitchNearAndFarFog(near_f, fog_far, vol_z0, fog_share);
    return cloud_color * stitched.a + stitched.rgb;
  }
  return cloud_color * (1.0 - (1.0 - fog_far.a) * fog_share) + fog_far.rgb * fog_share;
}

// What the draws' blend (one, inverse source alpha) turns into color over the
// scene by cover, in linear light. Without cover the scene stays as it is, as
// with the game's shaders. Where the physical sky drew the sun or moon, the
// scene's alpha is minus the share of the pixel's light their beams make
// (atmosphere/sky/sky.hlsli): the clouds pass that part as a beam
// (SkyBeamShare), a disc shown below its beam's level stays until the beam
// falls under it, and the alpha written leaves the beams' new share behind.
float4 CloudBlendOutput(float4 position, float3 color, float cover) {
  if (cover <= 0.0) return 0.0;
  const float4 behind = cloud_scene_behind.Load(int3(position.xy, 0));
  const float3 scene = renodx::color::srgb::DecodeSafe(behind.rgb);
  if (behind.a >= 0.0) return float4(renodx::color::srgb::EncodeSafe(lerp(scene, color, cover)) - behind.rgb * (1.0 - cover), cover);
  const float beams = -behind.a * SkyBeamShare(1.0 - cover);
  const float discs_share = min(-behind.a, 1.0);
  const float3 blended = lerp(scene * (1.0 - discs_share), color, cover) + scene * min(beams, discs_share);
  const float alpha = (-behind.a - beams * dot(scene, 1.0) / max(dot(blended, 1.0), 1e-20)) / (1.0 - behind.a);
  return float4(renodx::color::srgb::EncodeSafe(blended) - behind.rgb * (1.0 - alpha), alpha);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_CLOUDS_CLOUD_BLEND_HLSLI_
