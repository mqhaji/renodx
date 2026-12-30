// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_FORWARD_GLASS_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_FORWARD_GLASS_HLSLI_

// The game's glass: windows, windshields, lamps, lenses and corroded helicopter
// glass. It mirrors a cube map, by the angle, over what is behind it. A shader's
// file defines its variant:
//   USE_COMMONREFLECTION   it mirrors the area's cube, not one of its material's
//   USE_GLASSCOLOR         its texture colors the reflection, and hides by its alpha
//   USE_METALLIC_BACTERIA  layers metallic archaea corrosion over the glass
//   USE_PRIMITIVE          drawn with the effects, to two targets
//
// The game lights that cube as if it were paint, and the cube always shows a clear noon.
// Mod edit: with Global Illumination and Sky on Enhanced, glass mirrors light. The sky
// environment map takes the place of the sky in an open-air cube, by how open the sky is
// there, and today's light relights the rest. Any pane reflects at least what clear glass
// does, the sun and lamps are mirrored as the bodies they are, and what passes through is
// added in linear light.

#include "../../atmosphere/clouds/cloud_shadow.hlsli"
#include "../../atmosphere/fog/fog_read.hlsli"
#include "../../atmosphere/sky/sky_light.hlsli"
#include "../../rendering/game_shader_common.hlsli"
#include "../../rendering/linear_light_blend.hlsli"
#include "../../shared.h"
#include "../reflections/area_cube.hlsli"
#include "../shadows/cascade_shadow.hlsli"

Texture2D<float4> inDiffuseTexture : register(t0);
SamplerState inDiffuseSampler : register(s0);
Texture2D<float4> inNormalTexture : register(t1);
SamplerState inNormalSampler : register(s1);
#ifdef USE_METALLIC_BACTERIA
Texture2D<float4> g_tex_metalicLayer : register(t2);
SamplerState g_sampler_metalicLayer : register(s2);
Texture2D<float4> g_tex_metalicBacteria : register(t3);
SamplerState g_sampler_metalicBacteria : register(s3);
#endif
#ifdef USE_COMMONREFLECTION
TextureCube<float4> reflection_cube : register(t11);
#else
TextureCube<float4> reflection_cube : register(t2);
#endif
Texture2D<float4> inShadowTexture : register(t8);
Texture2D<float4> g_MaterialTexture : register(t10);
Texture2D<float4> g_tex_fog : register(t12);
Texture2D<float4> inDepthTexture : register(t13);  // y: the scene's depth for the second target.
Texture2D<float4> inMesh : register(t15);          // Dither.
// Mod edit: the scene before the list's first flame or glass (glass.hpp).
Texture2D<float4> scene_behind : register(t21);

// The cubes of open places show sky over about half of their faces, those of rooms and
// hangars over less than a third, most of it white ceilings and lamps.
static const float OPEN_AIR_CUBE_SKY = 0.37;
// The least that glass reflects head on: 4% at each side of a pane.
static const float GLASS_F0 = 0.04;

struct GlassInput {
  float4 position : SV_Position;
  float2 base_uv : TEXCOORD0;
  float4 world_position : TEXCOORD3;  // w: the vertex's alpha.
  float4 shadow_position : TEXCOORD4;
  float3 tangent_to_world[3] : TEXCOORD5;
  float2 fog_factor : TEXCOORD1;  // y: the view-space depth.
};

struct GlassOutput {
  float4 color : SV_Target0;
#ifdef USE_PRIMITIVE
  float4 color_sub : SV_Target1;
#endif
};

// NLightCalculate: a light's diffuse (x) and specular (y) factors.
float2 GetLightFactors(float3 normal, float3 light_direction, float3 eye_direction, float specular_power) {
  const float LN = saturate(dot(light_direction, normal));
  const float HN = max(dot(normalize(light_direction - eye_direction), normal), 0.0001);
  const float4 factors = lit(LN, HN, specular_power);
  return float2(factors.y, factors.y * factors.z);
}

// GetFresnelSpecularFactor: Schlick's approximation.
float GetFresnel(float cosine, float f0) {
  return f0 + (1.0 - f0) * exp2((-5.55473 * cosine - 6.98316) * cosine);
}

GlassOutput main(GlassInput input) {
  const float2 pixel = input.position.xy - 0.5;
  const float3 world_position = input.world_position.xyz;
  const float view_z = input.fog_factor.y;
  const float3 reflection_color = g_psMaterial.m_materials[1].xyz;
  const float4 glass_color = g_psMaterial.m_materials[2];  // w: how much it paints where the glass does not mirror.

  const float f0 = g_MaterialTexture.SampleLevel(g_samplerPoint_Wrap, float2(g_psMaterial.m_materials[0].x, 0.75), 0.0).x;
  const float3 local_normal = DecodeNormalTexture(inNormalTexture.Sample(inNormalSampler, input.base_uv));
  const float3 normal = normalize(normalize(input.tangent_to_world[0]) * local_normal.x + normalize(input.tangent_to_world[1]) * local_normal.y + normalize(input.tangent_to_world[2]) * local_normal.z);
  const float4 diffuse_texel = inDiffuseTexture.Sample(inDiffuseSampler, input.base_uv);
  const float3 eye_direction = normalize(world_position - g_psScene.m_eyepos.xyz);

  // NGetGlassTrans
  const float3 mirror = reflect(eye_direction, normal);
  const float3 cube = reflection_cube.Sample(g_samplerLinear_Wrap, mirror).rgb;
  const float cosine = saturate(dot(normalize(mirror - eye_direction), mirror));
  const float fresnel = saturate(GetFresnel(cosine, f0));
#ifdef USE_GLASSCOLOR
  const float3 tint = diffuse_texel.rgb * reflection_color;
  const float mask = diffuse_texel.a;
#else
  const float3 tint = reflection_color;
  const float mask = diffuse_texel.r;
#endif

  // Mod edit.
  const bool mirrors_light = CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING && sky_level.Load(int3(0, 0, 0)).a > 0.5;
  const float mirror_width = max(length(ddx(mirror)), length(ddy(mirror)));

#ifdef USE_METALLIC_BACTERIA
  // Metallic archaea corrosion layer advancing from g_psMaterial.m_materials[5].
  const float bacteria_distance = length(world_position - g_psMaterial.m_materials[5].xyz * 0.1);
  const float bacteria_tex = g_tex_metalicBacteria.Sample(g_sampler_metalicBacteria, input.base_uv * g_psMaterial.m_materials[3].zw).y;
  const float alpha_base = saturate(bacteria_tex + saturate((bacteria_distance - g_psMaterial.m_materials[6].x * 0.1) / (g_psMaterial.m_materials[6].y * 0.1 - g_psMaterial.m_materials[6].x * 0.1)) * 2.0 - 1.0);
  float bacteria_alpha = alpha_base;
  if (g_psMaterial.m_materials[6].w != 0.0) {
    bacteria_alpha += bacteria_tex * saturate(1.0 - (bacteria_distance - g_psMaterial.m_materials[6].z * 0.1) / (g_psMaterial.m_materials[6].w * 0.1 - g_psMaterial.m_materials[6].z * 0.1));
  }
  float4 rust_layer = g_tex_metalicLayer.Sample(g_sampler_metalicLayer, input.base_uv * g_psMaterial.m_materials[3].xy);
  rust_layer.xyz = GammaDecode(rust_layer.xyz);
  const float blend_rate = step(0.5, saturate(1.0 - bacteria_alpha) * rust_layer.a);
  const float alpha_rate = 1.0 - (bacteria_distance - g_psMaterial.m_materials[7].x * 0.1) / (g_psMaterial.m_materials[7].y * 0.1 - g_psMaterial.m_materials[7].x * 0.1) - alpha_base;
  const float specular_mask = lerp(1.0, 0.0, blend_rate);
  const float specular_power = exp2(lerp(12.0, 1.0, g_psMaterial.m_materials[4].z));
#else
  const float specular_mask = 1.0;
  const float specular_power = exp2(lerp(12.0, 1.0, g_psMaterial.m_materials[3].y));
#endif
  const float alpha_sq = 2.0 / (specular_power + 2.0);
  // The lamps, the sun or moon, and the ambient light.
  float3 lamp_diffuse[3];
  float3 lamp_specular[3];
  [unroll]
  for (int i = 2; i >= 0; --i) {
    // NGetLightParam1 to 3
    const float4 lamp = g_psLight.m_lightParams[2 + 2 * i];        // xyz: position. w: attenuation.
    const float4 lamp_color = g_psLight.m_lightParams[3 + 2 * i];  // w: added to the distance.
    const float3 to_lamp = lamp.xyz - world_position;
    const float lamp_distance = length(to_lamp);
    const float softened = max(lamp_distance, g_psObject.m_localParam[2][i]) + lamp_color.w;
    const float d2 = softened * softened;
    const float3 lamp_light = lamp_color.rgb * max(1.0 / d2 - lamp.w * d2, 0.0);
    const float3 lamp_direction = to_lamp / max(lamp_distance, 1e-4);
    float2 factors = GetLightFactors(normal, lamp_direction, eye_direction, specular_power);
    // Mod edit: use hemisphere-gated, roughness-aware GGX with Karis sphere-area
    // widening for local lights so invisible interior fill lights do not reflect
    // as bare glowing bulbs on cabin glass.
    if (mirrors_light) {
      const float no_l = saturate(dot(normal, lamp_direction));
      const float no_v = saturate(dot(normal, -eye_direction));
      if (no_l > 0.0 && no_v > 0.0) {
        const float3 half_vec = normalize(lamp_direction - eye_direction);
        const float no_h = saturate(dot(normal, half_vec));
        const float a = max(sqrt(alpha_sq), 0.06);
        const float a_prime = saturate(a + 0.5 * (LAMP_RADIUS / max(softened, 1e-3)));
        const float a2 = a_prime * a_prime;
        const float denom = no_h * no_h * (a2 - 1.0) + 1.0;
        const float ggx_ndf = (a * a) / max(denom * denom, 1e-6);
        const float vis = 0.5 / max(no_l * sqrt(no_v * no_v * (1.0 - a2) + a2) + no_v * sqrt(no_l * no_l * (1.0 - a2) + a2), 1e-6);
        factors.y = ggx_ndf * vis * no_l;
      } else {
        factors.y = 0.0;
      }
    }
    lamp_diffuse[i] = factors.x * lamp_light;
    lamp_specular[i] = factors.y * lamp_light * specular_mask;
  }
#ifdef USE_PRIMITIVE
  const float3 sun_direction = g_psObject.m_localParam[0].xyz;
#else
  const float3 sun_direction = -g_psObject.m_localParam[0].xyz;
#endif
  const float shadow = CascadeShadow(inShadowTexture, input.shadow_position, view_z);
  const float sun_fade = 1.0 - saturate((view_z - g_psObject.m_localParam[0].w) * g_psObject.m_localParam[1].w);
  float3 sun_light = g_psObject.m_localParam[1].xyz * (sun_fade * sun_fade);
  float2 sun_factors = GetLightFactors(normal, sun_direction, eye_direction, specular_power);
  // Mod edit: hemisphere-gate sun/moon reflection and respect authored glass roughness.
  if (mirrors_light) {
    sun_light *= CloudShadowWorld(cloud_shadow_map, g_samplerLinear_Wrap, g_psScene.m_eyepos.xyz, world_position - g_psScene.m_eyepos.xyz, sun_direction);
    sun_factors.y = (sun_factors.x > 0.0) ? GetMirroredLight(mirror, sun_direction, SKY_SUN_RADIUS, max(mirror_width, 2.0 * sqrt(alpha_sq))) : 0.0;
  }
  const float3 diffuse = sun_factors.x * sun_light * shadow + lamp_diffuse[0] + lamp_diffuse[1] + lamp_diffuse[2];
  const float3 specular = sun_factors.y * sun_light * shadow * specular_mask + lamp_specular[0] + lamp_specular[1] + lamp_specular[2];
  const float3 ambient = g_psLight.m_lightParams[0].xyz * dot(normal, float3(0, 1, 0)) + g_psLight.m_lightParams[1].xyz;

  // Base glass reflection/tint, plus corrosion layer and edge-alpha blending below.
  const float3 reflection = cube * tint;
  const float3 glass_base = lerp(reflection, lerp(glass_color.rgb, reflection, fresnel), glass_color.w);
  float3 light = glass_base * (diffuse + ambient) + specular;
  float opacity = fresnel;
  // Mod edit.
  [branch]
  if (mirrors_light) {
    // The game mirrors the cube sharply at any roughness and only widens the highlights by
    // it, so the glass is taken as smooth.
    float3 mirrored = cube * (diffuse + ambient) + specular;
    const float4 cube_sky_mean = GetCubeSkyMean();
    if (cube_sky_mean.a > OPEN_AIR_CUBE_SKY) {
      const float3 upward_ambient = g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz;
      const float openness = GetSkyOpenness();
      const float3 surroundings = RelightCube(cube, cube_sky_mean, upward_ambient + sun_light * (openness * saturate(sun_direction.y)), true);
      mirrored = specular + lerp(surroundings, ReadSky(mirror, mirror_width) * (openness / g_psScene.m_exposure.z), GetCubeSkyShare(mirror, mirror_width));
    }
    // A pane reflects at both sides, and again between them. The game's paint is behind that.
    const float side = GetFresnel(cosine, GLASS_F0);
    const float pane = 2.0 * side / (1.0 + side);
    const float paint = saturate(glass_color.w) * fresnel * (1.0 - fresnel);
    opacity = max(fresnel, pane + paint * (1.0 - pane));
    light = (mirrored * max(tint * (fresnel - paint), pane) + glass_color.rgb * (diffuse + ambient) * (paint * (1.0 - pane))) / opacity;
  }
#ifdef USE_METALLIC_BACTERIA
  const float glass_alpha = opacity * mask;
  const float edge_alpha = g_psMaterial.m_materials[4].x == 0.0
      ? 0.0
      : lerp(saturate(glass_alpha + alpha_rate * g_psMaterial.m_materials[7].z),
             saturate(glass_alpha + alpha_rate * g_psMaterial.m_materials[7].z) * g_psMaterial.m_materials[4].y,
             pow(saturate(1.0 - dot(normal, eye_direction)), g_psMaterial.m_materials[4].x));
  opacity = min(saturate(glass_alpha + alpha_rate * g_psMaterial.m_materials[7].z) * lerp(glass_alpha, 1.0, blend_rate), edge_alpha);
  light = lerp(light, rust_layer.rgb * (diffuse + ambient), blend_rate);
#else
  opacity *= mask;
#endif
  opacity *= input.world_position.w;
  light *= g_psScene.m_exposure.z;

  // NApplyVolFog
  const float2 clip_position = pixel / g_psScene.m_viewportSize.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
  float4 fog = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, view_z, g_psScene.m_fogParam[1].xy, true);
  if (CUSTOM_RECONSTRUCTION_MODE == 0.0 && !mirrors_light) {
    fog.rgb += inMesh.Sample(g_samplerPoint_Wrap, frac(pixel * 0.125)).w / (128.0 * CUSTOM_POST_SCENE_EXPOSURE_SCALE);
  }
  light = light * fog.a + fog.rgb;

  GlassOutput output;
#ifdef USE_PRIMITIVE
  // The depth test covers the first target.
  const float scene_view_z = ReconstructViewZ(inDepthTexture.Sample(g_samplerPoint_Clamp, ScreenToTextureCoordinate(pixel)).y, g_psScene.m_projectionParam);
  const float in_front = view_z <= scene_view_z ? 1.0 : 0.0;
#endif
  // Mod edit.
  if (mirrors_light) {
    output.color = BlendInLinearLight(light, opacity, scene_behind.Load(int3(pixel, 0)).rgb, LINEAR_LIGHT_COVER);
#ifdef USE_PRIMITIVE
    output.color_sub = BlendInLinearLight(light, opacity * in_front, 0.0, LINEAR_LIGHT_COVER);
#endif
    return output;
  }
  light = GammaCorrection(light);
  output.color = float4(light * opacity, opacity);
#ifdef USE_PRIMITIVE
  output.color_sub = float4(light * (opacity * in_front), opacity * in_front);
#endif
  return output;
}

#endif  // SRC_GAMES_MGSV_LIGHTING_FORWARD_GLASS_HLSLI_
