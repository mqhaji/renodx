// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_MATERIALS_NATIVE_MATERIAL_STEPS_HLSLI_
#define SRC_GAMES_MGSV_MATERIALS_NATIVE_MATERIAL_STEPS_HLSLI_

// The steps of the game's surface materials that bake a cube map into albedo,
// after the shader graphs embedded in them (fox3ddf_blin.shdr and those that
// extend it). blin.hlsli, metallic_bacteria.hlsli and tpp3ddf_burn_vc_vr chain
// them. A shader's file defines its variant. Textures beyond the common ones are
// named by their slot, which their sampler shares:
//   DIRT_SLOT               dirt, by the vertex color. With DIRT_RUST, rust in place of water
//   LAYER_SLOT              a second color layer (BlendLayer)
//   LAYER_MASK_SLOT         where that layer shows
//   SUB_NORMAL_SLOT         a finer, repeated normal map. SUB_NORMAL_VECTOR: its vector in m_materials
//   SUB_NORMAL_MASK_SLOT    where it shows. Without one, green of the layer's mask
//   TENSION_NORMAL_SLOT     wrinkles where cloth or skin stretches. TENSION_VECTOR: their vector
//   TRANSLUCENT_SLOT        translucency
//   INTERNAL_NORMAL_SLOT    a lamp's reflector, seen through its cover
//   COVER_MASK_SLOT         where the cover is opaque
//   EYE_REFLECTION_SLOT     an eye's reflection, read by the view-space normal
//   EYE_HEIGHT_SLOT         the depth of the iris
//   EYE_BASE_SLOT           the color of the iris
// and the steps that need no texture:
//   MATERIAL_COUNT          the materials that the material map chooses from, up to 4
//   MATERIAL_CLONE          the material given as its ID, 0 to 255
//   TWO_SIDED               back faces turn the normal
//   INCIDENCE_VECTOR        a color at grazing angles: the first of its two vectors
//   MICRO_ROUGHNESS         another roughness at grazing angles
//   REFLECTOR               specular fades at grazing angles
//   REFLECTION_BY_ROUGHNESS the cube's share follows from roughness, not from the SRM map
//   DECAL                   blended by alpha over the G-buffer

#include "../../rendering/game_shader_common.hlsli"

#ifndef MATERIAL_COUNT
#define MATERIAL_COUNT 1
#endif

#define JOIN_TOKENS(a, b)         a##b
#define SLOT_REGISTER(type, slot) register(JOIN_TOKENS(type, slot))
#define MATERIAL_TEXTURE(name, slot)                       \
  Texture2D<float4> g_tex_##name : SLOT_REGISTER(t, slot); \
  SamplerState g_sampler_##name : SLOT_REGISTER(s, slot)

MATERIAL_TEXTURE(diffuse, 0);
MATERIAL_TEXTURE(normal, 1);
// Red: specular. Green: roughness. Blue: the cube's share.
MATERIAL_TEXTURE(srm, 2);
Texture2D<float4> g_MaterialTexture : register(t10);  // The palette (materials/README.md).
TextureCube<float4> g_ReflectionTexture : register(t11);
Texture2D<float4> g_tex_mesh : register(t15);  // An 8 x 8 dither.
#if MATERIAL_COUNT > 1
Texture2D<float4> g_tex_materialmap : register(t3);
#endif
#ifdef DIRT_SLOT
MATERIAL_TEXTURE(Dirty, DIRT_SLOT);
#endif
#ifdef LAYER_SLOT
MATERIAL_TEXTURE(layer, LAYER_SLOT);
#endif
#ifdef LAYER_MASK_SLOT
MATERIAL_TEXTURE(layerMask, LAYER_MASK_SLOT);
#endif
#ifdef SUB_NORMAL_SLOT
MATERIAL_TEXTURE(subNormal, SUB_NORMAL_SLOT);
#endif
#ifdef SUB_NORMAL_MASK_SLOT
MATERIAL_TEXTURE(subNormalMask, SUB_NORMAL_MASK_SLOT);
#endif
#ifdef TENSION_NORMAL_SLOT
MATERIAL_TEXTURE(tensionSubNormal, TENSION_NORMAL_SLOT);
#endif
#ifdef TRANSLUCENT_SLOT
MATERIAL_TEXTURE(translucent, TRANSLUCENT_SLOT);
#endif
#ifdef INTERNAL_NORMAL_SLOT
MATERIAL_TEXTURE(internalNormalMap, INTERNAL_NORMAL_SLOT);
MATERIAL_TEXTURE(coverMask, COVER_MASK_SLOT);
#endif
#ifdef EYE_REFLECTION_SLOT
MATERIAL_TEXTURE(viewReflection, EYE_REFLECTION_SLOT);
MATERIAL_TEXTURE(height, EYE_HEIGHT_SLOT);
MATERIAL_TEXTURE(base2, EYE_BASE_SLOT);
#endif

// The G-buffer's three targets.
struct MaterialOutput {
  float4 albedo;
  float4 normal;
  float4 material;
};

// Where the material is in the palette. The material map's red picks one of up to
// four.
float FetchMaterialIndex(float2 uv) {
  float index = g_psMaterial.m_materials[0].x;
#ifdef MATERIAL_CLONE
  index /= 255.0;
#endif
#if MATERIAL_COUNT > 1
  const float material_map = g_tex_materialmap.Sample(g_samplerPoint_Wrap, uv).x;
  [unroll]
  for (int i = 1; i < MATERIAL_COUNT; ++i) {
    const float picked = step(0.25 * i, material_map);
    index = (1.0 - picked) * index + picked * g_psMaterial.m_materials[0][i];
  }
#endif
  return index;
}

// Normal maps hold x in alpha and y in green.
float3 DecodeNormalTexture(float4 color) {
  float3 normal;
  normal.xy = color.ag * 2.0 - 1.0;
  const float z_squared = saturate(1.0 - normal.x * normal.x - normal.y * normal.y) + 0.0001;
  normal.z = z_squared * rsqrt(z_squared);
  return normal;
}

// Adds the slope of a finer normal map.
float3 BlendSubNormal(float3 normal, float3 sub_normal, float mask, float amount) {
  normal.xy += sub_normal.xy * mask * amount;
  return normalize(normal);
}

float3 TransformTangentToView(float3 normal, float3 tangent_to_view[3]) {
  return normalize(normalize(tangent_to_view[0]) * normal.x + normalize(tangent_to_view[1]) * normal.y + normalize(tangent_to_view[2]) * normal.z);
}

// NFetchNormalMapBlend: the view-space normal. face: -1 on the back faces of
// two-sided materials.
float3 FetchNormalMapBlend(float2 uv, float2 mask_uv, float3 tangent_to_view[3], float face) {
  float3 normal = DecodeNormalTexture(g_tex_normal.Sample(g_sampler_normal, uv));
#ifdef SUB_NORMAL_SLOT
  const float4 sub_normal_parameters = g_psMaterial.m_materials[SUB_NORMAL_VECTOR];  // x: amount. yz: repeats.
#ifdef SUB_NORMAL_MASK_SLOT
  const float mask = g_tex_subNormalMask.Sample(g_sampler_subNormalMask, mask_uv).x;
#else
  const float mask = g_tex_layerMask.Sample(g_sampler_layerMask, mask_uv).y;
#endif
  normal = BlendSubNormal(normal, DecodeNormalTexture(g_tex_subNormal.Sample(g_sampler_subNormal, uv * sub_normal_parameters.yz)), mask, sub_normal_parameters.x);
#endif
#ifdef TENSION_NORMAL_SLOT
  const float4 tension_parameters = g_psMaterial.m_materials[TENSION_VECTOR];  // y: amount. z: moves to the other half of the map.
  const float2 tension_uv = uv * float2(0.5, 1.0) + float2(tension_parameters.z, 0.0);
  normal = BlendSubNormal(normal, DecodeNormalTexture(g_tex_tensionSubNormal.Sample(g_sampler_tensionSubNormal, tension_uv)), 1.0, tension_parameters.y);
#endif
  tangent_to_view[2] *= face;
  return TransformTangentToView(normal, tangent_to_view);
}

// The world-space direction in which a surface mirrors the camera. view_direction,
// from the surface to the camera, and normal are in view space. In these passes
// m_view goes from the world to the view, so on the vector's left it goes back.
float3 GetMirrorDirection(float3 view_direction, float3 normal) {
  return mul(g_psScene.m_view, float4(reflect(-normalize(view_direction), normal), 0.0)).xyz;
}

// NAddReflection: replaces a part of albedo with the cube's reflection, which the
// lights then light like albedo. Most metals lose nearly all of their albedo to it,
// other materials none.
// Mod edit: with_cube is false for the color without the cube.
float3 AddReflection(float3 color, float3 normal, float3 view_direction, float4 srm, float material_index, bool with_cube) {
  const float4 tint = g_MaterialTexture.SampleLevel(g_samplerPoint_Wrap, float2(material_index, 0.25), 0.0);
  const float4 parameters = g_MaterialTexture.SampleLevel(g_samplerPoint_Wrap, float2(material_index, 0.75), 0.0);
  const float f0 = parameters.x;
  const float replaced_albedo = parameters.z;  // ReflectionDependDiffuse, 0.9 for most metals.

#ifdef REFLECTION_BY_ROUGHNESS
  const float roughness_threshold = parameters.y;
  float share = saturate(roughness_threshold - srm.y) / max(0.001, roughness_threshold);
#else
  float share = srm.z;
#endif
  const float3 cube = g_ReflectionTexture.SampleLevel(g_samplerLinear_Wrap, GetMirrorDirection(view_direction, normal), 5.0 * (1.0 - share)).rgb;
  share = lerp(share, 1.0, replaced_albedo);
  const float reflectance = share * f0;
  // x: how much of the cube is added. y: how much of albedo is taken out.
  const float2 rate = share * replaced_albedo * float2(srm.x, lerp(srm.x, 1.0, replaced_albedo));
  color = GammaDecode(color) * (1.0 - rate.y) + (with_cube ? cube : 0.0) * rate.x * reflectance * tint.rgb;
  return GammaCorrection(color);
}

#ifdef LAYER_SLOT
// NBlendLayer. LAYER_MULTIPLY: multiplies. LAYER_LINEAR: covers, blended in linear
// light. Otherwise it covers, blended in gamma space.
float3 BlendLayer(float3 color, float2 layer_uv, float2 mask_uv) {
#if defined(LAYER_MULTIPLY)
  // The game reads each texture through the other's sampler.
  const float mask = g_tex_layerMask.Sample(g_sampler_layer, mask_uv).x;
  const float4 layer = g_tex_layer.Sample(g_sampler_layerMask, layer_uv);
  return lerp(color, color * layer.rgb, mask * layer.a);
#elif defined(LAYER_LINEAR)
  const float4 layer = g_tex_layer.Sample(g_sampler_layer, layer_uv);
  return GammaCorrection(lerp(GammaDecode(color), GammaDecode(layer.rgb), layer.a));
#else
  const float mask = g_tex_layerMask.Sample(g_sampler_layerMask, mask_uv).x;
  const float4 layer = g_tex_layer.Sample(g_sampler_layer, layer_uv);
  return lerp(color, layer.rgb, mask * layer.a);
#endif
}
#endif

#ifdef INCIDENCE_VECTOR
// NAdjustIncidence: toward the color in the second vector, by its alpha.
float3 AdjustIncidence(float3 color, float3 normal, float3 view_direction, float specular) {
  const float4 incidence = g_psMaterial.m_materials[INCIDENCE_VECTOR + 1];
  return lerp(color, incidence.rgb, incidence.a * specular * pow(saturate(1.0 - dot(normal, normalize(view_direction))), g_psMaterial.m_materials[INCIDENCE_VECTOR].x));
}
#endif

#ifdef DIRT_SLOT
// NBlendDirty. Blue: water, darker and smoother (or rust). Green: mud. Red: blood.
void BlendDirt(float2 uv, float3 mask, inout float3 color, inout float roughness) {
  const float3 blend = mask * g_tex_Dirty.Sample(g_sampler_Dirty, uv).rgb;
#ifdef DIRT_RUST
  const float3 first_color = float3(0.505882353, 0.301960784, 0.192156863);
  const float first_roughness = 0.98;
#else
  const float3 first_color = color * min(0.93, max(0.73, (roughness * 255.0 - 205.0) / 25.0 * -0.20 + 0.93));
  const float first_roughness = roughness * min(0.66, saturate((roughness * 255.0 - 170.0) / 60.0 * 0.66));
#endif
  color = lerp(color, first_color, blend.z);
  color = lerp(color, float3(0.2, 0.196078431, 0.192156863), blend.y);
  color = lerp(color, float3(0.2588, 0.04705, 0.043137), blend.x);
  roughness = lerp(roughness, first_roughness, blend.z);
  roughness = lerp(roughness, 0.98, blend.y);
  roughness = lerp(roughness, 0.2, blend.x);
}
#endif

#ifdef EYE_REFLECTION_SLOT
// NGetEyeBlend: the iris lies below the surface, by parallax.
float3 GetEyeBlend(float3 color, float2 uv, float3 view_tangent) {
  view_tangent.y = -view_tangent.y;
  const float height = g_tex_height.Sample(g_sampler_height, uv).y;
  view_tangent = normalize(view_tangent);
  float2 parallax = view_tangent.xy * height * g_psMaterial.m_materials[1].x * 0.25;
  parallax /= view_tangent.z;
  const float3 iris = g_tex_base2.Sample(g_sampler_base2, uv - parallax).rgb;
  return lerp(color, iris, 1.0 - pow(1.0 - height, 4.0));
}

float3 AddEyeReflection(float3 color, float3 normal, float specular) {
  return saturate(color + g_tex_viewReflection.Sample(g_sampler_viewReflection, normal.xy * float2(0.5, -0.5) + 0.5).rgb * specular);
}
#endif

// NAlphaTest2: discards by dither, by the texture's alpha and by the vertex's.
void ClipAlpha(float alpha, float vertex_alpha, float2 position) {
  float4 mask = g_tex_mesh.Sample(g_samplerPoint_Wrap, (position - 0.5) * (1.0 / 8.0));
  mask.w *= g_psSystem.m_param.w;
  clip(float2(alpha, vertex_alpha) - mask.wx);
}

// NEncodeGBufferNormal2 and NNormalGBufferOut.
MaterialOutput PackMaterial(float3 albedo, float alpha, float3 normal, float roughness, float specular, float share, float material_index, float translucency) {
  MaterialOutput output;
  const float3 encoded_normal = float3(normal.xy * 0.5 + 0.5, sqrt(normal.z * 0.5 + 0.5));
#ifdef DECAL
  output.albedo = float4(albedo, alpha);
  output.normal = float4(encoded_normal, alpha);
  output.material = float4(roughness, specular, share, alpha);
#else
  output.albedo = float4(albedo, 1.0);
  output.normal = float4(encoded_normal, share);
  output.material = float4(roughness, specular, material_index, translucency);
#endif
  return output;
}

#endif  // SRC_GAMES_MGSV_MATERIALS_NATIVE_MATERIAL_STEPS_HLSLI_
