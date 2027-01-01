// SPDX-License-Identifier: MIT

// The game's painted cloud layers (tpp3dfw_constant_sky.shdr): three layers on
// a dome that follows the camera and one on a cylinder around it, drawn just
// before the generative clouds. This port always replaces the game's shader.
// With Sky on Enhanced and the scene copy bound, the clouds follow the sky's
// change and blend in linear light. Otherwise the port keeps the game's light,
// bilinear far fog, sRGB-encoded blend, and output, and leaves the 8 x 8
// dither out under temporal reconstruction.

#include "../../../rendering/game_shader_common.hlsli"
#include "../../clouds/cloud_blend.hlsli"
#include "../../fog/fog_read.hlsli"

Texture2D<float4> inCloudTexture : register(t0);
Texture2D<float4> inCylCloudTexture : register(t1);
SamplerState inCloudSampler : register(s0);
SamplerState inCylCloudSampler : register(s1);
Texture2D<float4> g_tex_fog : register(t12);

// phaseFunctionM_Approx: how much light a cloud scatters toward the camera (Schlick 1993).
float GetMiePhase(float mu, float mieK) {
  return 1.0 / (4.0 * 3.141592654) * (1.0 - mieK * mieK) / ((1.0 - mieK * mu) * (1.0 - mieK * mu));
}

// NCloudColor, NDom2CloudColor, NDom3CloudColor: a dome layer's optical depth.
// The texture holds it in color and, in alpha, how much detail wears it away. The
// two scroll apart.
float GetDomeOpticalDepth(float2 uv, float repeats, float scroll, float detail_scroll, float detail_power) {
  float depth = 0.33333 * dot(1.0, inCloudTexture.Sample(inCloudSampler, repeats * (uv + float2(0.0, scroll))).rgb);
  depth *= pow(abs(depth), detail_power * inCloudTexture.Sample(inCloudSampler, repeats * (uv + float2(0.0, detail_scroll))).a);
  return depth * 3.0;
}

void main(
    float4 layer_opacity : COLOR0,      // x, y, z, w: the first dome's, the cylinder's, the second and the third dome's.
    float4 uv : TEXCOORD0,              // xy: on the dome. zw: on the cylinder.
    float4 world_position : TEXCOORD1,  // In kilometers.
    float4 dome_light : TEXCOORD2,      // xyz: ambient light. w: the sun's or moon's gain.
    float4 cylinder_light : TEXCOORD3,
    float2 light : TEXCOORD5,  // x: brightness. y: what full cover leaves of it.
    float4 position : SV_Position,
    out float4 output : SV_Target0) {
  const float4 materials[8] = g_psMaterial.m_materials;
  const float2 pixel = position.xy - 0.5;
  const float2 clip_position = ScreenToClipCoordinate(pixel);
  const float3 ray = world_position.xyz - 0.001 * g_psScene.m_eyepos.xyz;
  float3 view = normalize(ray);
  view.y = max(view.y, 0.0);
  const bool linear_blend = CloudSceneCopyBound();

  const float nu = dot(view, materials[0].xyz);
  // The whole sun or moon, not the share left under the clouds, on the Enhanced path.
  float3 sun_color = g_psObject.m_localParam[1].xyz * g_psScene.m_exposure.z;
  if (linear_blend) sun_color /= CUSTOM_MGSV_SUN_BEAM_SHARE;

  // NCylScatteringColor, NCylCloudColor
  const float3 cylinder_color = sun_color * (cylinder_light.w * GetMiePhase(nu, materials[3].w)) + cylinder_light.rgb;
  const float2 cylinder_uv = uv.zw + float2(0.0, materials[5].y);
  float cylinder_depth = inCylCloudTexture.Sample(inCylCloudSampler, float2(cylinder_uv.y * 2.0, cylinder_uv.x)).a;
  const float cylinder_detail = inCylCloudTexture.Sample(inCylCloudSampler, float2(2.0 * (materials[7].y + uv.w), uv.z)).g;
  cylinder_depth *= cylinder_depth < 1e-4 ? 0.0 : pow(abs(cylinder_depth), materials[7].z * cylinder_detail);
  cylinder_depth = materials[4].x * cylinder_depth * layer_opacity.y;

  // NInCloudScatteringColor
  const float phase = GetMiePhase(nu, materials[2].w);
  const float3 dome_color = sun_color * (0.5 * dome_light.w * (phase + phase * phase)) + dome_light.rgb;
  const float dome3_depth = materials[5].z * GetDomeOpticalDepth(uv.xy, 2.0, materials[0].w, materials[3].z, materials[4].z) * layer_opacity.w;
  const float dome2_depth = materials[2].y * GetDomeOpticalDepth(uv.xy, 3.0, materials[4].y, materials[2].z, materials[3].x) * layer_opacity.z;
  const float dome1_depth = materials[1].z * GetDomeOpticalDepth(uv.xy, 2.0, materials[1].y, materials[1].x, materials[5].x) * layer_opacity.x;

  // NLighting: the cylinder's clouds are in front of the dome's.
  const float dome_depth = dome1_depth + dome2_depth + dome3_depth + 1e-4;
  const float dome_cover = 1.0 - exp(-dome_depth);
  const float3 domes = (dome_color * dome1_depth + dome_color * dome2_depth + dome_color * dome3_depth) / dome_depth;
  const float cylinder_cover = 1.0 - exp(-cylinder_depth);
  float4 color = float4(cylinder_color * cylinder_cover + domes * (1.0 - cylinder_cover), max(cylinder_cover, dome_cover));
  color.rgb *= light.x;
  color.rgb *= light.y + (1.0 - light.y) * (1.0 - color.a);
  color *= color.a * color.a;

  if (linear_blend) {
    const float fog_height = saturate((view.y - 1.0) * materials[6].y);
    const float fog_share = materials[7].x + materials[5].w * ((materials[6].x * fog_height + fog_height) / (materials[6].x * fog_height + 1.0));
    color.rgb *= SkyChange(cloud_sky_change, g_samplerLinear_Clamp, ray).rgb;
    color.rgb = ApplyCloudVolumetricFog(color.rgb, pixel, clip_position, fog_share, g_tex_fog);
    output = CloudBlendOutput(position, max(0.0, color.rgb), max(0.0, color.a));
    return;
  }
  const float4 fog = ReadFurthestFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, g_psScene.m_fogParam[1].y, false);
  color.rgb = ApplyFurthestFog(color.rgb, fog, view.y, materials[7].x, materials[5].w, materials[6].x, materials[6].y);
  output = VanillaCloudOutput(pixel, color);
}
