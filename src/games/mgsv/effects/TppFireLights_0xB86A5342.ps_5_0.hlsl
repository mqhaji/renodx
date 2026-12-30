// SPDX-License-Identifier: MIT

// The scorch marks and glowing char that spread over the surfaces around a fire
// (TppFireLights.shdr), drawn over the finished scene.
//
// Mod edits: with Fire on Enhanced, the char gives off the light of real embers. The fog's
// volume is read as in the other ports (fog_read.hlsli).

#include "../atmosphere/fog/fog_read.hlsli"
#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"
#include "./fire.hlsli"

Texture2D<float4> inBurnedTexture : register(t0);
Texture2D<float4> inBurningTexture : register(t1);
Texture2D<float4> inNormalTexture : register(t2);
Texture2D<float4> inMaterialTexture : register(t3);
Texture2D<float4> inDepthTexture : register(t9);
Texture2D<float4> g_tex_fog : register(t12);

float FetchViewZ(float2 uv) {
  return ReconstructViewZ(inDepthTexture.SampleLevel(g_samplerPoint_Clamp, uv, 0).x, g_psScene.m_projectionParam);
}

// TextureTripleTap: the texture projected along the world's axes, by how much the surface
// faces each. drift: added to the coordinates.
float4 SampleAlongAxes(Texture2D<float4> projected, float3 position, float3 weights, float drift, float level) {
  return projected.SampleLevel(g_samplerLinear_Wrap, float2(-position.y, -position.z) + drift, level) * weights.x
         + projected.SampleLevel(g_samplerLinear_Wrap, float2(position.x, -position.z) + drift, level) * weights.y
         + projected.SampleLevel(g_samplerLinear_Wrap, float2(position.x, -position.y) + drift, level) * weights.z;
}

void main(
    float4 vertex_color : COLOR0,  // Not read, like the next.
    float4 vertex_mask : COLOR1,
    float4 position : SV_Position,
    float2 base_uv : TEXCOORD0,  // Nor these.
    float3 base_position : TEXCOORD1,
    float3 tangent : TEXCOORD2,
    out float4 output : SV_Target0,
    out float4 output_sub : SV_Target1) {
  const float4 materials[8] = g_psMaterial.m_materials;
  const float elapsed_time = materials[0].x;
  const float duration = materials[0].y;
  const float inverse_radius = materials[0].z;
  const float strength = materials[0].w;
  const float3 fire_position = materials[1].xyz;
  const float time = materials[1].w;
  const float spread_speed = materials[2].x;

  // The surface at this pixel. Where two texels meet, the farther one counts more.
  const float2 pixel = position.xy - 0.5;
  const float2 clip_position = ScreenToClipCoordinate(pixel);
  const float2 texel_offset = 0.25 * g_psSystem.m_renderBuffer.zw;
  const float2 uv1 = ScreenToTextureCoordinate(pixel) + texel_offset;
  const float2 uv2 = ScreenToTextureCoordinate(pixel) - texel_offset;
  const float depth1 = FetchViewZ(uv1);
  const float depth2 = FetchViewZ(uv2);
  const float depth = (depth1 + depth2) * (0.5 * 0.25) + 0.75 * max(depth1, depth2);
  const float2 uv = depth1 > depth2 ? uv1 : uv2;
  const float3 view_position = float3(clip_position * g_psScene.m_projectionParam.xy * depth, depth);
  const float3 world_position = RotateToWorld(-g_psScene.m_view[3].xyz + view_position);
  const float3 to_fire = fire_position - world_position;

  // The marks spread from the fire's center to its radius.
  const float progress = saturate(elapsed_time / duration);
  const float growth = pow(progress, spread_speed);
  const float3 distance = to_fire * pow(max(inverse_radius, 0.0001), growth);
  float attenuation = saturate(1 - dot(distance, distance));
  attenuation *= attenuation;
  [branch] if (attenuation < 0.01) discard;

  const float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, depth, g_psScene.m_fogParam[1].xy, true);
  const float3 normal = RotateToWorld(DecodeViewSpaceNormal(inNormalTexture.SampleLevel(g_samplerPoint_Clamp, uv, 0)));
  const float3 weights = normal * normal;
  const float3 burned = SampleAlongAxes(inBurnedTexture, world_position * 0.25, weights, 0, 0).rgb;
  const float3 burning = SampleAlongAxes(inBurningTexture, world_position * 0.45, weights, 0, 0).rgb;
  float scorched = attenuation * (0.5 + 0.5 * burned.b);

  // Materials that do not burn.
  const float material_id = inMaterialTexture.SampleLevel(g_samplerPoint_Wrap, uv, 0).b;
  if ((material_id > 7.5 / 255.0 && material_id < 8.5 / 255.0)
      || (material_id > 9.5 / 255.0 && material_id < 11.5 / 255.0)
      || (material_id > 28.5 / 255.0 && material_id < 29.5 / 255.0)
      || (material_id > 34.5 / 255.0 && material_id < 35.5 / 255.0)
      || (material_id > 44.5 / 255.0 && material_id < 46.5 / 255.0)
      || (material_id > 54.5 / 255.0 && material_id < 55.5 / 255.0)
      || material_id > 99.5 / 255.0) {
    scorched = 0;
  }

  float facing = saturate(dot(normal, normalize(to_fire)) * 1.25 + 1);
  facing = saturate(facing + saturate(scorched - 0.5));
  const float mark = sqrt(burning.r + burned.g + burned.b);
  const float alpha = facing * scorched * pow(progress, spread_speed * 0.4) * mark * strength;

  // The glow flickers, and fades in and out over the fire's time.
  const float near_fire = (attenuation * attenuation) * (attenuation * attenuation);
  float flicker = SampleAlongAxes(inBurnedTexture, world_position * 0.45, weights, time * 0.1, 2).r;
  flicker = 2 * (flicker * flicker + 0.5) - 1;
  const float intensity = 75 + flicker * 400 * (1 - progress);
  float3 color = max(burning * (burned.g * burned.b * burned.r * intensity * near_fire * facing * (1 - progress) * progress), 0.01);
  color = color.r < 0.25 ? color * color : color;

  // The game takes this color as gamma encoded.
  if (CUSTOM_ENHANCED_FIRE) {
    const float3 light = ComputeCharLight(renodx::color::srgb::Decode(color)) * GetFireExposure();
    color = renodx::color::srgb::Encode(light * fog.a + fog.rgb);
  } else {
    color = GammaCorrection(GammaDecode(color) / CUSTOM_POST_SCENE_EXPOSURE_SCALE) * fog.a + GammaCorrection(fog.rgb);
  }

  output = float4(color * alpha, alpha);
  output_sub = output;
}
