// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIQUID_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIQUID_HLSLI_

// The game's liquids (Primitive_Liquid2Final.shdr, Primitive_LiqSprt2Final.shdr): splashes,
// drips, spray and blood, and the shards of broken glass. Each particle has a normal map. It
// shows the scene behind it, bent, under the light of the sun or moon, the ambient light and
// two nearby lamps. A shader's file defines its variant:
//   LIQUID_SPRITE   a sprite, with a tangent frame. Else a plane, turned by a quaternion
//
// The game adds a reflection of one gray cube map, the same in every place and weather,
// scaled for each effect. Mod edit: with Global Illumination and Sky on Enhanced, a liquid
// reflects the sky environment map as water does, and a shard as a pane of glass does, by how
// open the sky is there, and the sun, moon and lamps by the same Fresnel.

#include "../../atmosphere/clouds/cloud_shadow.hlsli"
#include "../../atmosphere/sky/sky_light.hlsli"
#include "../../lighting/shadows/cascade_shadow.hlsli"
#include "./particle.hlsli"

Texture2D<float4> inScreenTexture : register(t1);
TextureCube<float4> inReflectionTexture : register(t2);
Texture2D<float4> inShadowTexture : register(t14);

struct LiquidInput {
  float4 position : SV_Position;
  float4 uv : TEXCOORD0;  // xy: this frame of the texture. zw: the next.
#ifdef LIQUID_SPRITE
  float4 reflection_scale_depth_blend : TEXCOORD1;  // xy: as below. z: the view-space depth. w: how far the next frame has faded in.
  float3 normal_turn : TEXCOORD2;                   // z: how far the texture is turned, in radians.
  float3 world_position : TEXCOORD3;
  float4 color : TEXCOORD4;
  float4 shadow_position : TEXCOORD5;
  float3 tangent_to_world[3] : TEXCOORD6;
#else
  float4 depth_blend : TEXCOORD1;  // z: the view-space depth. w: how far the next frame has faded in.
  float4 rotation : TEXCOORD2;
  float4 world_position : TEXCOORD3;
  float4 color : TEXCOORD4;
  float4 shadow_position : TEXCOORD5;   // Not read.
  float2 reflection_scale : TEXCOORD6;  // Of the whole reflection, and of the sun's part in it.
  bool is_front_face : SV_IsFrontFace;  // Not read.
#endif
};

// In meters.
static const float MIRRORED_AIR_DISTANCES[3] = {3.0, 6.0, 12.0};

struct LiquidLight {
  float3 diffuse;
  float3 specular;
};

// calculateLiquidColor
LiquidLight GetLiquidLight(float3 light_direction, float3 light, float3 eye_direction, float3 normal, float transparency, float roughness, bool mirrors_light) {
  const float specular_power = (1.0 - roughness) * 256.0 + 1.0;
  const float3 halfway = normalize(light_direction - eye_direction);
  // Mod edit: a sheet of liquid reflects on both sides.
  const float HN = saturate(max(0.00001, mirrors_light ? abs(dot(normal, halfway)) : dot(normal, halfway)));
  LiquidLight result;
  result.diffuse = light * (saturate(dot(normal, light_direction) * (1.0 - transparency) + transparency) * (1.0 - transparency));
  float strength = ((1.0 - roughness) * (2.0 * renodx::math::PI - 1.0) + 1.0) / (2.0 * renodx::math::PI);
  // Mod edit: the lobe's peak over what a white surface that faces the light shows.
  if (mirrors_light) strength = (specular_power + 2.0) / 8.0 * GetWaterFresnel(dot(light_direction, halfway));
  result.specular = light * (pow(HN, specular_power) * strength);
  return result;
}

// The sun's shadow at a place.
float GetSunShadow(float3 world_position) {
  const float4 view_position = mul(float4(world_position, 1.0), g_psScene.m_view);
  const float view_z = mul(view_position, g_psScene.m_projection).w;
  float4 shadow_position = mul(float4(view_position.xyz, 1.0), g_psScene.m_shadowProjection);
  shadow_position.xyz /= shadow_position.w;
  return CascadeShadow(inShadowTexture, shadow_position, view_z);
}

// Mod edit: how much of the air that a shard mirrors the sun reaches. The sky does too there,
// while the engine's light probes give a shard the light of the room behind its window.
float GetMirroredSunlight(float3 world_position, float3 mirror) {
  mirror.y = max(mirror.y, 0.0);  // The air over the ground it mirrors, not what is under it.
  float sunlit = 0.0;
  [unroll]
  for (int i = 0; i < 3; ++i) {
    sunlit += GetSunShadow(world_position + mirror * MIRRORED_AIR_DISTANCES[i]) / 3.0;
  }
  return sunlit;
}

// GetNormal, blended from one frame to the next, with the texture's alpha.
float4 GetLiquidTexture(float4 uv, float blend) {
  float4 texel = inTexture.Sample(g_samplerLinear_Wrap, uv.xy);
  float4 next = inTexture.Sample(g_samplerLinear_Wrap, uv.zw);
  texel.xyz = normalize(2.0 * texel.xyz - 1.0);
  next.xyz = normalize(2.0 * next.xyz - 1.0);
  texel = texel * (1.0 - blend) + next * blend;
  texel.xyz = normalize(texel.xyz);
  return texel;
}

// The scene behind the particle, bent by its normal and mirrored at the screen's edges.
float3 GetBentScene(float2 pixel, float2 tangent_normal, float bend) {
  const float2 pixel_size = g_psObject.m_localParam[2].zw;
  float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * pixel_size - tangent_normal * float2(1.0, -1.0) * bend * pixel_size;
  const float2 edge = 0.995 * g_psSystem.m_renderInfo.xy / g_psSystem.m_renderBuffer.xy;
  uv = uv >= edge ? edge - fmod(uv, edge) : uv;
  uv = uv <= 0.0 ? abs(uv) : uv;
  return GammaDecode(inScreenTexture.Sample(g_samplerPoint_Wrap, uv).rgb);
}

ParticleOutput main(LiquidInput input) {
  const float2 pixel = input.position.xy - 0.5;
#ifdef LIQUID_SPRITE
  const float2 reflection_scale = input.reflection_scale_depth_blend.xy;
  const float view_z = input.reflection_scale_depth_blend.z;
  const float4 texel = GetLiquidTexture(input.uv, input.reflection_scale_depth_blend.w);
  const float turn = -input.normal_turn.z;
  const float3 tangent_normal = float3(texel.x * cos(turn) - texel.y * sin(turn), texel.x * sin(turn) + texel.y * cos(turn), texel.z);
  const float3 normal = input.tangent_to_world[0] * tangent_normal.x + input.tangent_to_world[1] * tangent_normal.y + input.tangent_to_world[2] * tangent_normal.z;
  float shadow = CascadeShadow(inShadowTexture, input.shadow_position, view_z);
#else
  const float2 reflection_scale = input.reflection_scale;
  const float view_z = input.depth_blend.z;
  const float4 texel = GetLiquidTexture(input.uv, input.depth_blend.w);
  const float3 tangent_normal = texel.xyz;
  // ApplyQuat
  const float4 rotation = input.rotation;
  const float4 turned = float4(rotation.w * tangent_normal + cross(tangent_normal, rotation.xyz), -dot(tangent_normal, rotation.xyz));
  const float3 normal = rotation.w * turned.xyz + turned.w * -rotation.xyz + cross(-rotation.xyz, turned.xyz);
  // The shadow is read half a normal away, in the texture's axes.
  float shadow = GetSunShadow(input.world_position.xyz + tangent_normal * 0.5);
#endif
  const float3 world_position = input.world_position.xyz;
  const float3 eye_direction = normalize(world_position - g_psScene.m_eyepos.xyz);

  // NCalcLiquidColor
  const float transparency = g_psMaterial.m_materials[0].x;
  const float roughness = saturate(g_psMaterial.m_materials[0].y);
  const float4 rates = g_psMaterial.m_materials[2];  // x: of the ambient light. y: of the lamps. z: of the sun. w: how much of the sun has no shadow.
  const float exposure = g_psScene.m_exposure.z;
  float3 sun_light = g_psObject.m_localParam[1].xyz * exposure;
  shadow = min(shadow + rates.w, 1.0);
  // Mod edit.
  const bool mirrors_light = CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING && sky_level.Load(int3(0, 0, 0)).a > 0.5;
  if (mirrors_light) shadow *= CloudShadowWorld(cloud_shadow_map, g_samplerLinear_Wrap, g_psScene.m_eyepos.xyz, world_position - g_psScene.m_eyepos.xyz, g_psObject.m_localParam[0].xyz);

  const bool is_glass = g_psMaterial.m_materials[3].w == GLASS_MATERIAL_MARK;
  const float3 mirror = reflect(eye_direction, normal);
  const float mirror_width = max(length(ddx(mirror)), length(ddy(mirror)));
  const LiquidLight sun = GetLiquidLight(g_psObject.m_localParam[0].xyz, sun_light * shadow, eye_direction, normal, transparency, roughness, mirrors_light);
  float3 diffuse = sun.diffuse * rates.z;
  float3 specular = sun.specular * rates.z;
  // Mod edit: by the liquid's Fresnel, not the effect's rates. A shard is smooth: it mirrors a light at its size.
  float3 reflected = is_glass ? sun_light * shadow * GetMirroredLight(mirror, g_psObject.m_localParam[0].xyz, SKY_SUN_RADIUS, mirror_width) : sun.specular;
  [unroll]
  for (int i = 0; i < 2; ++i) {
    // GetLiquidPointLightParam
    const float4 lamp = g_psLight.m_lightParams[2 + 2 * i];  // xyz: position. w: attenuation.
    const float3 to_lamp = lamp.xyz - world_position;
    const float lamp_distance = max(length(to_lamp), 0.01);
    const float d2 = lamp_distance * lamp_distance;
    const float3 lamp_light = g_psLight.m_lightParams[3 + 2 * i].xyz * exposure * saturate(1.0 / d2 - lamp.w * d2);
    const LiquidLight light = GetLiquidLight(to_lamp / lamp_distance, lamp_light, eye_direction, normal, transparency, roughness, mirrors_light);
    diffuse += light.diffuse * rates.y;
    specular += light.specular * rates.y;
    reflected += is_glass ? lamp_light * GetMirroredLight(mirror, to_lamp / lamp_distance, LAMP_RADIUS / lamp_distance, mirror_width) : light.specular;
  }
  // calculateDistortion
  const float3 scene = GetBentScene(pixel, tangent_normal.xy, g_psMaterial.m_materials[0].w);
  diffuse += scene * (saturate(dot(normal, eye_direction) * (1.0 - transparency) + transparency) * (1.0 - transparency));
  if (mirrors_light) specular = 0.0;
  specular += scene * (transparency * transparency);
  const float3 ambient = (g_psLight.m_lightParams[0].xyz * normal.y + g_psLight.m_lightParams[1].xyz) * rates.x * exposure;
  float4 particle = float4(input.color.rgb * (diffuse + ambient) + specular, texel.a * input.color.a);

  // NCalcCubemapColor
  const float cosine = max(dot(-eye_direction, normal), 0.0);
  const float3 fresnel_shape = g_psMaterial.m_materials[3].xyz;  // x: bias. y: power. z: scale.
  const float fresnel = max(fresnel_shape.x + (1.0 - fresnel_shape.x) * pow(abs(1.0 - cosine), fresnel_shape.y), 0.0);
  const float3 cube = inReflectionTexture.Sample(g_samplerLinear_Wrap, mirror).rgb;
  if (mirrors_light) {
    // Mod edit.
    const float two_sided_cosine = abs(dot(eye_direction, normal));
    float reflectance = GetWaterFresnel(two_sided_cosine);
    float openness = GetSkyOpenness();
    [branch]
    if (is_glass) {
      // Both faces of a pane reflect.
      const float face = lerp(0.04, 1.0, pow(1.0 - saturate(two_sided_cosine), 5.0));
      reflectance = 2.0 * face / (1.0 + face);
      openness = max(openness, GetMirroredSunlight(world_position, mirror));
      reflected *= reflectance;
    }
    particle.rgb = particle.rgb * (1.0 - reflectance) + ReadSky(mirror, mirror_width) * (openness * reflectance) + reflected;
  } else {
    particle.rgb += (cube * sun_light * reflection_scale.y + cube * cube / CUSTOM_POST_SCENE_EXPOSURE_SCALE) * fresnel * fresnel_shape.z * reflection_scale.x;
  }

  return DrawParticle(particle, pixel, view_z, IsParticleAdditive(), true, true, true, LINEAR_LIGHT_NONE);
}

#endif  // SRC_GAMES_MGSV_EFFECTS_PARTICLES_LIQUID_HLSLI_
