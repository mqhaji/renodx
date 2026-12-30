// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_WORMHOLE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_WORMHOLE_HLSLI_

// The game's surfaces that vanish into a wormhole (tpp3dfw_Wormhole.shdr): they
// burn away along a glowing line that moves over their height. One source for four
// shaders. A shader's file defines its variant:
//   FOR_BIG_THINGS   vehicles and the like: brighter fire, and no small sparks
//   MOVING_EFFECT    the line stays at one height while the surface moves through it
//
// Mod edit: ApplyTppTonemap skips the game's curve when RenoDX tone mapping is on.

#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"
#include "../tonemap/tonemap.hlsli"

Texture2D<float4> inDiffuseTexture : register(t0);
Texture2D<float4> inNormalTexture : register(t1);
Texture2D<float4> inSpecularTexture : register(t2);  // y: roughness. z: specular.
Texture2D<float4> inFireTexture : register(t5);
SamplerState inDiffuseSampler : register(s0);
SamplerState inNormalSampler : register(s1);

struct WormholeInput {
  float4 color : COLOR0;
  float2 base_uv : TEXCOORD0;
  float2 fog_factor : TEXCOORD1;  // Not read.
  float4 world_position : TEXCOORD3;
  float4 shadow_position : TEXCOORD4;  // Not read.
  float3 tangent_to_world[3] : TEXCOORD5;
};

// The surface lit by the sun or moon and by ambient light from above and all around.
float3 GetSurfaceLight(float3 albedo, float2 specular, float3 normal, float3 eye) {
  const float3 light_direction = -g_psMaterial.m_materials[4].xyz;
  const float3 light_color = g_psMaterial.m_materials[3].rgb;
  const float specular_power = exp2(lerp(12.0, 1.0, specular.x));
  const float3 ambient = g_psMaterial.m_materials[1].xyz * dot(normal, float3(0, 1, 0)) + g_psMaterial.m_materials[2].xyz;
  const float ln = saturate(dot(light_direction, normal));
  const float hn = max(dot(normalize(light_direction - eye), normal), 0.0001);
  const float3 specular_light = light_color * (specular.y * pow(hn, specular_power));
#ifdef FOR_BIG_THINGS
  albedo *= 0.04;
#endif
  return albedo * (light_color * ln + ambient) + specular_light;
}

void main(WormholeInput input, out float4 output : SV_Target0) {
  const float height = g_psMaterial.m_materials[6].x;
  const float foot_y = g_psMaterial.m_materials[6].y;
  const float completion = g_psMaterial.m_materials[7].y;
  const float completion_gamma = g_psMaterial.m_materials[7].z;  // The same, on a curve.

  float4 albedo = inDiffuseTexture.Sample(inDiffuseSampler, input.base_uv);
  albedo.rgb = GammaDecode(albedo.rgb);
  const float2 specular = inSpecularTexture.Sample(g_samplerLinear_Wrap, input.base_uv).yz;
  const float3 eye = normalize(input.world_position.xyz - g_psScene.m_eyepos.xyz);
  float3 normal = DecodeNormalTexture(inNormalTexture.Sample(inNormalSampler, input.base_uv));

  // NWormhole. burnt: 1 where the surface is gone.
  const float time = g_psMaterial.m_materials[5].w * g_psMaterial.m_materials[7].x;
  const float above_foot = input.world_position.y - foot_y;
  const float2 fire_uv = input.base_uv * 1.5;
  const float distortion = inFireTexture.Sample(g_samplerLinear_Wrap, fire_uv).r;
#ifdef MOVING_EFFECT
  float detail = inFireTexture.Sample(g_samplerLinear_Wrap, fire_uv + 0.028753 * time).r;
  detail *= detail;
  const float shown = saturate(height + distortion * 0.3 - above_foot);
  float alpha = shown * 20;
#else
#ifdef FOR_BIG_THINGS
  const float burn_layer = 0.35 * distortion + 1.0;
#else
  const float burn_layer = 0.15 * distortion + 1.0;
#endif
  const float above_line = above_foot - (height - height * burn_layer * completion_gamma);
  float burnt = saturate(above_line * 85 - 21);
  float detail = inFireTexture.Sample(g_samplerLinear_Wrap, fire_uv + 0.028753 * time).r;
  detail *= detail;
#ifndef FOR_BIG_THINGS
  float sparks = detail * pow(max(detail, 0.0001), 18.0);
  const float sparks_range = saturate(1 - above_line * 1.6);
  sparks = saturate(saturate(sparks - 0.001) * 10000.0);
  burnt = saturate(burnt - distortion * sparks * (0.8 - completion_gamma) * sparks_range);
#endif
  float alpha = 1 - burnt;
#endif
  alpha *= albedo.a * input.color.a;

  [branch]
  if (alpha < 0.1) {
    discard;
    output = 0;
  } else {
    normal = normalize(normal);
    normal = input.tangent_to_world[0] * normal.x + (input.tangent_to_world[1] * normal.y + input.tangent_to_world[2] * normal.z);
    normal = normalize(normal);
    float3 color = GetSurfaceLight(albedo.rgb, specular, normal, eye) * g_psScene.m_exposure.z;

    // The glow near the line and the fire on it.
#ifdef FOR_BIG_THINGS
    const float intensity = 2;
#else
    const float intensity = 1;
#endif
#ifdef MOVING_EFFECT
    const float glow = saturate((0.15 * completion_gamma + (1 - shown)) * 0.0025);
#else
    const float glow = saturate((0.15 * completion_gamma + above_line - 0.1 * distortion) * 0.05);
#endif
    color += detail * glow * (float3(25, 5, 0.1) * intensity) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    const float3 fire_color = distortion * distortion * float3(5, 2.5, 1);
#ifdef MOVING_EFFECT
    color += fire_color * saturate((1 - shown) * 270 - 230) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
#else
    color += fire_color * saturate(above_line * 270 - 67.5) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
#endif

    color = GammaCorrection(ApplyTppTonemap(color, g_psMaterial.m_materials[5].xyz));
    const float fade = pow(saturate(completion * 1.65), 8);
    const float facing = dot(input.tangent_to_world[2], eye);
    color = (alpha > 0.95 && facing > 0.25) ? GammaCorrection(GammaDecode(fire_color * 3) / CUSTOM_POST_SCENE_EXPOSURE_SCALE) : color;
    output = float4(color * fade, fade);
  }
}

#endif  // SRC_GAMES_MGSV_EFFECTS_WORMHOLE_HLSLI_
