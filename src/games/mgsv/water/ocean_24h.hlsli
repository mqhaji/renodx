// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_OCEAN_24H_HLSLI_
#define SRC_GAMES_MGSV_WATER_OCEAN_24H_HLSLI_

// The sea the game calls TwentyFourHourOcean (Primitive_Tpp24hOcean.shdr) and the
// board under its waves (Primitive_TppBaseOcean.shdr). It takes its colors from
// constants, tinted toward the sun's. It is not the sea around Mother Base, which is
// ocean.hlsli. One source for two shaders. A shader's file defines its variant:
//   WAVES   the waves, from a table, with the sun's glint, foam, and shallows that
//           show the ground. Without it, the board, which is level.
//
// Mod edits: ApplyTppTonemap skips the game's curve when RenoDX tone mapping is on,
// and the fog volume is read smoothly.

#include "../atmosphere/fog/fog_read.hlsli"
#include "../rendering/game_shader_common.hlsli"
#include "../tonemap/tonemap.hlsli"

Texture2D<float4> inWaveTexture : register(t0);        // The table of waves: one per row, its four values side by side.
Texture2D<float4> inDistortionTexture : register(t1);  // The scene behind the water, sRGB-encoded.
Texture2D<float4> inWhitecapTexture1 : register(t2);   // x: foam. y, z: which of two colors the water and its reflection have.
Texture2D<float4> inNoiseTexture : register(t3);
Texture2D<float4> g_tex_fog : register(t12);
Texture2D<float4> inDepthTexture : register(t13);  // x, y: the scene's depth for each of the two targets.

#ifdef WAVES
// CalcWaveOffset: adds a wave to the surface's two tangents. wave: its amplitude, its
// speed, and its frequency along x and z.
void AddWave(float3 position, float4 wave, float time, inout float3 dPdu, inout float3 dPdv) {
  const float phase = wave.y * time - (position.x * wave.z + position.z * wave.w);
  float s, c;
  sincos(phase, s, c);
  const float ds = c * s + c;
  const float dc = -s * c - s;
  const float3 offset = float3(ds, dc, ds) * (2.0 * pow(abs(wave.x), 0.6));
  dPdu -= wave.z * offset;
  dPdv += wave.w * offset;
}

// A value of the table has 24 bits, 8 in each channel, the highest in x.
float FetchWaveValue(float x, float y) {
  const float4 value = inWaveTexture.Sample(g_samplerLinear_Wrap, float2(x, y));
  return value.x + value.y / 256.0 + value.z / (256.0 * 256.0);
}

// AddWaveInfluence: the normal of the table's 32 waves. The first four are added once
// more as swell, 8 times as high and with x and z exchanged.
float3 GetWaveNormal(float3 position, float time) {
  const float3 scales = g_psMaterial.m_materials[7].xyz;  // Of the amplitude, the speed and the frequency.
  const float2 frequency_scales = scales.z / float2(1.6, 1.8);
  float3 dPdu = float3(1.0, 0.0, 0.0);
  float3 dPdv = float3(0.0, 0.0, -1.0);
  float swell_length = 1.0;
  float y = 0.5 / 32.0;
  for (int i = 0; i < 32; ++i) {
    float4 wave;
    wave.x = FetchWaveValue(0.125, y);
    wave.y = FetchWaveValue(0.375, y);
    wave.z = FetchWaveValue(0.625, y);
    wave.w = FetchWaveValue(0.875, y);
    float4 scaled;
    scaled.x = wave.x * scales.x;
    scaled.y = wave.y * scales.y;
    scaled.z = wave.z * frequency_scales.x - 0.5 * frequency_scales.x;
    scaled.w = wave.w * frequency_scales.y - 0.5 * frequency_scales.y;
    AddWave(position, scaled, time * 0.55, dPdu, dPdv);
    if (i < 4) {
      scaled.x = wave.x * scales.x * 8.0;
      scaled.z = (wave.z - 0.5) * scales.z / (swell_length * 1.5) * 0.6;
      scaled.w = (wave.w - 0.5) * scales.z / (swell_length * 2.25) * 0.6;
      AddWave(position.zyx, scaled, time * 0.6, dPdu, dPdv);
      swell_length += 0.075;
    }
    y += 1.0 / 32.0;
  }
  return normalize(cross(dPdu, dPdv));
}

// NCalcNormal: a noise texture shifts the waves' time from place to place, and the
// waves flatten with distance.
float3 GetNormal(float3 world_position, float3 eye, float distance, float time) {
  const float far_share = clamp(distance / 1000.0, 0.5, 1.5);
  const float3 noise = inNoiseTexture.Sample(g_samplerLinear_Wrap, world_position.xz / 50.0).xyz * far_share;
  const float time_offset = (noise.z + noise.y / 256.0 + noise.x / (256.0 * 256.0)) * 7.0;
  float height = max(0.075, 1.0 - far_share);
  float3 normal = GetWaveNormal(world_position, time + time_offset);
  if (dot(eye, normal) > 0.0) normal = reflect(normal, eye);
  height = max(0.3, sqrt(height));
  return normalize(lerp(float3(0.0, 1.0, 0.0), normal, height));
}
#endif

void main(
    float4 position : SV_Position,
    float3 world_position : TEXCOORD0,
    float view_z : TEXCOORD1,
    float3 base_position : TEXCOORD3,  // z: view depth.
    float4 vertex_color : TEXCOORD4,   // Not read.
    float4 params : TEXCOORD6,         // x: distance. y: time.
    float4 params2 : TEXCOORD7,        // Not read.
    out float4 output : SV_Target0,
    out float4 output_sub : SV_Target1) {
  const float2 pixel = position.xy - 0.5;
  const float2 uv = ScreenToTextureCoordinate(pixel);
  const float2 scene_view_z = g_psScene.m_projectionParam.z / (inDepthTexture.Sample(g_samplerPoint_Clamp, uv).xy - g_psScene.m_projectionParam.w);
  const float3 eye = normalize(world_position - g_psScene.m_eyepos.xyz);
#ifdef WAVES
  const float3 normal = GetNormal(world_position, eye, params.x, params.y);
#else
  const float3 normal = float3(0.0, 1.0, 0.0);
#endif
  const float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, ScreenToClipCoordinate(pixel), view_z, g_psScene.m_fogParam[1].xy, true);

  // NComputeColor
  const float3 sun_color = g_psMaterial.m_materials[2].xyz;
  const float3 sun_direction = g_psMaterial.m_materials[3].xyz;
#ifdef WAVES
  const float adjusted_view_z = view_z * 2.0 / g_psMaterial.m_materials[6].w;  // The game's screenAdjustedViewZ, and screen.
  const float fresnel = 0.02 + 0.98 * pow(1.0 - dot(-eye, normal), 5.0);

  // The sun's glint.
  const float NH = dot(normal, normalize(sun_direction - eye)) * max(1.01, 1.15 - sun_direction.y);
  float3 glint = sun_color * pow(saturate(NH), 400.0);
  glint *= 1.0 + 3.0 * saturate(saturate(NH - 1.0) * 100.0);
  glint *= saturate(sun_direction.y * 5.0 + 0.1);
#endif
  const float3 details = inWhitecapTexture1.Sample(g_samplerLinear_Wrap, (world_position.xz + normal.xz * 10.0) / 300.0).xyz;

  // The sky's color on the water, darker as the exposure rises and tinted toward the
  // sun's when looking that way.
  const float3 bright_sky = float3(0.65, 0.70, 0.85) * 0.4;
  const float3 dark_sky = float3(0.35, 0.40, 0.50) * 0.3;
  const float reflection_blend = saturate(details.z * 40.0);
  float3 sky_color = bright_sky;
  float3 reflection_color = bright_sky * reflection_blend + dark_sky * (1.0 - reflection_blend);
  const float exposure_adaptation = max(0.35, saturate(0.0001 / CUSTOM_TRUE_EXPOSURE(g_psScene.m_exposure.z)));
  sky_color *= exposure_adaptation;
  reflection_color *= exposure_adaptation;
  const float toward_sun = saturate(dot(normalize(float3(eye.x, 0.0, eye.z)), sun_direction) + sun_direction.y);
  const float3 tint = lerp(0.25, normalize(sun_color), toward_sun);
  sky_color *= tint;
  reflection_color *= tint;
  const float3 water_color1 = float3(0.4, 0.9, 0.75) * 0.35 * sky_color;
  const float3 water_color2 = float3(0.6, 0.9, 0.55) * 0.45 * sky_color;
  const float water_blend = saturate(details.y * 10.0);
  const float3 water_color = water_color1 * water_blend + water_color2 * (1.0 - water_blend);

#ifdef WAVES
  // Glint and reflection fade where the scene, read a little up the screen and bent
  // by the waves, is about as deep as the water.
  const float bend = (1.0 - saturate(adjusted_view_z / 500.0)) * 0.95 + 0.05;
  const float2 bent_uv = saturate(uv - bend * (float2(0.0, 0.04) + 0.04 * normal.xz));
  const float bent_view_z = ReconstructViewZ(inDepthTexture.Sample(g_samplerPoint_Clamp, bent_uv).x, g_psScene.m_projectionParam);
  const float near_scene = (bent_view_z < view_z) ? saturate(1.0 - (view_z - bent_view_z) / 50.0) : saturate(1.0 - (bent_view_z - view_z) / (100.0 - 50.0 * eye.y));

  const float3 foam_light = 10.0 * reflection_color;
  const float3 foam_sky = foam_light - foam_light * near_scene;
  const float3 foam_sun = glint - glint * near_scene;
  const float3 foam_color = foam_sun * dot(sun_direction, normal) + foam_sky;
  const float foam = details.x * saturate(adjusted_view_z / 200.0);

  float3 reflected = glint + reflection_color;
  reflected = (reflected - reflected * near_scene) * fresnel;
  const float reflected_share = saturate(1.0 - foam * 5.0);
  const float water_share = 0.85 * (1.0 - foam);
  float3 color = reflected * reflected_share + foam_color * foam + water_color * water_share;
#else
  float3 color = water_color * 0.85;
#endif
  color /= CUSTOM_POST_SCENE_EXPOSURE_SCALE;
  color = color * fog.a + fog.rgb;
  color = GammaCorrection(ApplyTppTonemap(color, g_psMaterial.m_materials[4].xyz));

#ifdef WAVES
  // Shallow water shows the scene behind it. The blend is on sRGB values.
  const float shore_bend = saturate(1.0 - adjusted_view_z / 500.0) * 0.95 + 0.05;
  const float3 behind = inDistortionTexture.Sample(g_samplerLinear_Wrap, saturate(uv - shore_bend * float2(0.0, 0.005))).rgb;
  const float deepest = 30.0 - 26.0 * saturate(-eye.y * 3.0);
  const float clear_depth = 0.01 + deepest * saturate((normal.y - 0.9) * 10.0);
  const float clearness = saturate(1.0 - (scene_view_z.x - view_z) / clear_depth);
  color = behind * clearness + color * (1.0 - clearness);
#endif

  // The second target gets the water only where it is in front of that target's scene.
  const float in_front = (base_position.z <= scene_view_z.y) ? 1.0 : 0.0;
  output = float4(color, 1.0);
  output_sub = float4(color * in_front, in_front);
}

#endif  // SRC_GAMES_MGSV_WATER_OCEAN_24H_HLSLI_
