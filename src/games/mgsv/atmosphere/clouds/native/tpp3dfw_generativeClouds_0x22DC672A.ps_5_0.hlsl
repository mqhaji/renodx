// SPDX-License-Identifier: MIT

// Port of the game's cloud shader (tpp3dfw_generativeClouds). It always
// replaces the game's shader. With Sky on Enhanced and the scene copy bound
// (atmosphere/clouds), the clouds blend in linear light under the sky's
// change. Otherwise the port keeps the game's light, bilinear far fog,
// sRGB-encoded blend, and output, and leaves the 8 x 8 dither out under
// temporal reconstruction.

#include "../../../rendering/game_shader_common.hlsli"
#include "../../fog/fog_read.hlsli"
#include "../cloud_blend.hlsli"
#include "../cloud_march.hlsli"

Texture2D<float4> inLowEnergyTexture : register(t0);
Texture2D<float4> inPotentialTexture : register(t2);
Texture2D<float4> g_tex_fog : register(t12);

void main(
    float4 opacity : COLOR0,  // In x.
    float4 texcoord : TEXCOORD0,
    float4 world_position : TEXCOORD1,
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  float3 ray = normalize(world_position.xyz - g_psScene.m_eyepos.xyz);
  ray.y = max(0.0, ray.y);
  const float2 marched = CloudMarch(inLowEnergyTexture, inPotentialTexture, g_samplerLinear_Wrap, g_psMaterial.m_materials, world_position.xyz, ray, opacity.x);
  const float cover = opacity.x * (1.0 - marched.y);
  const float2 pixel = position.xy - 0.5;
  const float2 clip_position = ScreenToClipCoordinate(pixel);
  const bool linear_blend = CloudSceneCopyBound();
  float3 local_light = g_psObject.m_localParam[1].xyz;
  float4 sky_change = float4(1.0, 1.0, 1.0, SKY_CHANGE_NO_LIMIT);
  if (linear_blend) {
    // The whole sun or moon lights the clouds, not the share left under them.
    local_light /= CUSTOM_MGSV_SUN_BEAM_SHARE;
    sky_change = SkyChange(cloud_sky_change, g_samplerLinear_Clamp, ray);
  }
  const float3 light = CloudLight(g_psMaterial.m_materials, local_light, g_psScene.m_exposure.z, ray, marched.x, sky_change);
  if (linear_blend) {
    const float fog_share = CloudFogShare(g_psMaterial.m_materials, ray);
    output = CloudBlendOutput(position, max(0.0, ApplyCloudVolumetricFog(light, pixel, clip_position, fog_share, g_tex_fog)), cover);
    return;
  }
  const float4 fog = ReadFurthestFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, g_psScene.m_fogParam[1].y, false);
  const float3 fogged = ApplyFurthestFog(light, fog, ray.y, g_psMaterial.m_materials[4].x, g_psMaterial.m_materials[4].y, g_psMaterial.m_materials[4].z, g_psMaterial.m_materials[4].w);
  output = VanillaCloudOutput(pixel, float4(fogged, cover));
}
