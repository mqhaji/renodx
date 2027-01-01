// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_MATERIALS_NATIVE_BLIN_HLSLI_
#define SRC_GAMES_MGSV_MATERIALS_NATIVE_BLIN_HLSLI_

// The game's standard surface material (fox3ddf_blin.shdr).
// A shader's file defines the steps it has (material_steps.hlsli) and
// the texture coordinates it gets:
//   NORMAL_UV      the normal map has its own
//   SUB_UV         the layer has its own
//   SUB_UV_MASK    and so do the masks
//   NO_REFLECTION  no cube on the surface, only behind a lamp's cover
//   SKIN_COVERAGE  write only the three game targets, with filtered mask alpha

#include "./material_steps.hlsli"

struct MaterialInput {
  float4 position : SV_Position;
  float4 color : COLOR0;  // rgb: where dirt shows. a: fades the surface, by dither.
#ifdef NORMAL_UV
  float4 base_uv : TEXCOORD0;
#else
  float2 base_uv : TEXCOORD0;
#endif
#if defined(SUB_UV_MASK)
  float4 sub_uv : TEXCOORD1;
#elif defined(SUB_UV)
  float2 sub_uv : TEXCOORD1;
#endif
#ifdef EYE_REFLECTION_SLOT
  float3 parallax_direction : TEXCOORD1;  // Not read.
  float3 view_tangent : TEXCOORD2;
#endif
  float3 view_direction : TEXCOORD4;  // From the surface to the camera.
  float3 tangent_to_view[3] : TEXCOORD5;
#ifdef TWO_SIDED
  bool front_face : SV_IsFrontFace;
#endif
};

MaterialOutput EvaluateMaterial(MaterialInput input, bool with_cube) {
  const float2 uv = input.base_uv.xy;
#ifdef NORMAL_UV
  const float2 normal_uv = input.base_uv.zw;
#else
  const float2 normal_uv = uv;
#endif
#ifdef SUB_UV_MASK
  const float2 mask_uv = input.sub_uv.zw;
#else
  const float2 mask_uv = uv;
#endif
#ifdef TWO_SIDED
  const float face = input.front_face ? 1.0 : -1.0;
#else
  const float face = 1.0;
#endif

  const float material_index = FetchMaterialIndex(uv);
  const float3 normal = FetchNormalMapBlend(normal_uv, mask_uv, input.tangent_to_view, face);
  float4 srm = g_tex_srm.Sample(g_sampler_srm, uv);
#ifdef MICRO_ROUGHNESS
  // NFetchSRMap: grazing angles see another roughness, and the cube's share
  // follows it.
  const float micro_roughness = g_psMaterial.m_materials[1].x * srm.y;
  const float facing = dot(normal, normalize(input.view_direction));
  const float threshold = 0.5 / g_psMaterial.m_materials[1].y;
  const float grazing = saturate(1.0 / (1.0 - threshold) * (threshold - facing));
  const float map_roughness = srm.y;
  srm.y = lerp(srm.y, micro_roughness, grazing);
  srm.z = 1.0 - (1.0 - srm.z) * saturate(srm.y / max(0.001, map_roughness));
#endif
  float specular = srm.x;
#ifdef REFLECTOR
  specular *= pow(saturate(dot(normal, normalize(input.view_direction))), g_psMaterial.m_materials[1].x);
#endif

  const float4 diffuse = g_tex_diffuse.Sample(g_sampler_diffuse, uv);
  float3 color = diffuse.rgb;
#ifdef EYE_REFLECTION_SLOT
  color = GetEyeBlend(color, uv, input.view_tangent);
#endif
#ifdef INTERNAL_NORMAL_SLOT
  // NFetchInnternalReflectionBlend: the cube, mirrored by the lamp's reflector
  // where the cover is clear.
  const float3 internal_normal = DecodeNormalTexture(g_tex_internalNormalMap.Sample(g_sampler_internalNormalMap, uv));
  const float3 mirror = GetMirrorDirection(input.view_direction, TransformTangentToView(internal_normal, input.tangent_to_view));
  const float3 cube = g_ReflectionTexture.Sample(g_samplerLinear_Wrap, mirror).rgb;
  const float cover = g_tex_coverMask.Sample(g_sampler_coverMask, uv).x;
  color = lerp(with_cube ? cube : 0.0, color, cover);
#endif
#ifdef LAYER_SLOT
  color = BlendLayer(color, input.sub_uv.xy, mask_uv);
#endif
#ifdef INCIDENCE_VECTOR
  color = AdjustIncidence(color, normal, input.view_direction, srm.x);
#endif
#ifdef EYE_REFLECTION_SLOT
  color = AddEyeReflection(color, normal, srm.x);
#endif
#ifndef NO_REFLECTION
  color = AddReflection(color, normal, input.view_direction, float4(specular, srm.yzw), material_index, with_cube);
#endif
  float roughness = srm.y;
#ifdef DIRT_SLOT
  BlendDirt(uv, input.color.rgb, color, roughness);
#endif
#ifdef TRANSLUCENT_SLOT
  const float translucency = g_tex_translucent.Sample(g_sampler_translucent, uv).y;
#else
  const float translucency = 0.0;
#endif
  ClipAlpha(diffuse.a, input.color.a, input.position.xy);
  MaterialOutput output = PackMaterial(color, diffuse.a, normal, roughness, specular, srm.z, material_index, translucency);
#ifdef INTERNAL_NORMAL_SLOT
  output.cover = cover;
#endif
  return output;
}

#ifdef SKIN_COVERAGE
void main(MaterialInput input,
          out float4 albedo : SV_Target0,
          out float4 normal : SV_Target1,
          out float4 material : SV_Target2) {
  const MaterialOutput output = EvaluateMaterial(input, false);
  albedo = output.albedo;
  normal = output.normal;
  material = output.material;
}
#else
#include "../material_capture.hlsli"
#endif

#endif  // SRC_GAMES_MGSV_MATERIALS_NATIVE_BLIN_HLSLI_
