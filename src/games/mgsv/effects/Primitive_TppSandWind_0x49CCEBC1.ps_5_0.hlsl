// SPDX-License-Identifier: MIT

// The game's sand that the wind blows along the ground (Primitive_TppSandWind.shdr),
// drawn over the screen where the G-buffer has the sand material.
//
// Mod edit: ApplyTppTonemap skips the game's curve when RenoDX tone mapping is on.

#include "../rendering/game_shader_common.hlsli"
#include "../tonemap/tonemap.hlsli"

Texture2D<float4> inDistortionTexture : register(t0);
Texture2D<float4> inNoiseTexture : register(t1);
Texture2D<float4> inNormalTexture : register(t2);
Texture2D<float4> inMaterialTexture : register(t3);
Texture2D<float4> inHalfDepthTexture : register(t13);

// Attenuation: 1 at the camera, 0 from the radius on.
float GetAttenuation(float3 view_position, float inverse_radius) {
  const float3 distance = view_position * inverse_radius;
  return saturate(1 - dot(distance, distance));
}

float3 FetchFlow(float2 uv) {
  return inDistortionTexture.SampleLevel(g_samplerLinear_Wrap, uv, 2).rgb;
}

// CalculateWorldDirection. In this pass m_view goes from the world to the view.
float3 RotateToWorld(float3 v) {
  return float3(dot(g_psScene.m_view[0].xyz, v), dot(g_psScene.m_view[1].xyz, v), dot(g_psScene.m_view[2].xyz, v));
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
  const float repeats = materials[0].x;
  const float intensity = materials[0].y;
  const float rotation = materials[0].z;
  const float interval = materials[1].x;
  const float time = materials[2].w;
  const float close_speed = materials[3].w;

  // The ground at this pixel.
  const float2 pixel = position.xy - 0.5;
  const float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psSystem.m_renderBuffer.zw;
  const float depth = g_psScene.m_projectionParam.z / (inHalfDepthTexture.SampleLevel(g_samplerPoint_Clamp, uv, 0).x - g_psScene.m_projectionParam.w);
  const float2 clip_position = pixel / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
  const float3 view_position = float3(clip_position * g_psScene.m_projectionParam.xy * depth, depth);
  const float3 world_position = RotateToWorld(-g_psScene.m_view[3].xyz + view_position);
  const float3 normal = RotateToWorld(DecodeViewSpaceNormal(inNormalTexture.SampleLevel(g_samplerPoint_Clamp, uv, 0)));

  float attenuation = GetAttenuation(view_position, 1 / 500.0);
  const float material_id = inMaterialTexture.SampleLevel(g_samplerPoint_Wrap, uv, 0).b;
  attenuation = (material_id <= 19.5 / 255.0 || material_id >= 20.5 / 255.0) ? 0 : attenuation;  // Sand is material 20.

  // Slopes that face the wind get more.
  const float2 wind = float2(cos(rotation), sin(rotation));
  const float facing = saturate(dot(normal, normalize(float3(wind.x, 0, wind.y))) * 0.5 + 0.5);

  // Two flow maps drift with the wind, and each starts over while the other shows.
  const float2 ground_uv = world_position.xz * float2(repeats, repeats * 1.2);
  const float close_share = GetAttenuation(view_position, 1 / 50.0);
  const float main_mask = inDistortionTexture.SampleLevel(g_samplerLinear_Wrap, ground_uv * 0.1 + materials[4].xy * 0.2, 2).z;
  const float2 wind2 = float2(cos(rotation - 0.33), sin(rotation - 0.33));
  const float phase = (time + main_mask * interval) / interval;
  const float phase_offset = materials[1].y * (1 - close_share) * FetchFlow(ground_uv).r;
  const float2 drift = frac(phase_offset + float2(phase, phase + 0.5));
  const float2 flow_uv1 = ground_uv * 0.35 - wind * 0.5 + drift.x * wind;
  const float2 flow_uv2 = ground_uv * 0.42 - wind2 * 0.5 + drift.y * wind2;
  float3 flow1 = FetchFlow(flow_uv1);
  float3 flow2 = FetchFlow(flow_uv2);
  flow1 = FetchFlow(flow_uv1 + 0.1 * flow1.xy);
  flow2 = FetchFlow(flow_uv2 + 0.1 * flow2.xy);
  const float inverse_mask = 1 - main_mask;
  const float3 flow = lerp(flow1 * (main_mask + 0.2 * inverse_mask), flow2 * (0.2 * main_mask + inverse_mask), abs(2 * frac(phase) - 1));
  const float wind_pattern = pow(max(flow.x * flow.x, 0.00001), materials[1].z);

  // Grains, seen near the camera.
  const float2 grain_uv = ground_uv * 5.0;
  const float grains = inNoiseTexture.Sample(g_samplerPoint_Wrap, 0.15 * flow1.xy + grain_uv + materials[4].xy * (16 * close_speed)).r;
  const float grains2 = inNoiseTexture.Sample(g_samplerPoint_Wrap, 0.5 * flow2.xy + grain_uv + materials[4].zw * (4 * close_speed)).r;

  // Farther off, less of it when looking along the wind.
  const float3 view = normalize(world_position - g_psScene.m_eyepos.xyz);
  attenuation *= 1 - pow(saturate(abs(dot(view.xz, wind))), 16) * (1 - close_share);

  const float ln = saturate(dot(g_psObject.m_localParam[0].xyz, normal));
  const float3 ambient = g_psLight.m_lightParams[0].xyz * dot(normal, float3(0, 1, 0)) + g_psLight.m_lightParams[1].xyz;
  float3 color = intensity * float3(1, 0.5, 0.15) * (ln * (g_psObject.m_localParam[1].xyz * g_psScene.m_exposure.z) + ambient);

  const float far_sand = wind_pattern * facing;
  const float low_sand = 0.5 * flow.x * (flow.y - flow.y * facing);
  const float close_sand = 1.5 * materials[1].w * (facing * wind_pattern * grains + low_sand) * grains2;
  float alpha = lerp(far_sand, close_sand, close_share * saturate(1.25 - facing));
  alpha *= attenuation * 0.5 * saturate(intensity);
  alpha *= saturate((depth - 1.0) * 0.5);

  color = GammaCorrection(ApplyTppTonemap(color, materials[2].xyz));
  output = float4(color * alpha, alpha);
  output_sub = output;
}
