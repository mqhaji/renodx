// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_MATERIALS_NATIVE_METALLIC_BACTERIA_HLSLI_
#define SRC_GAMES_MGSV_MATERIALS_NATIVE_METALLIC_BACTERIA_HLSLI_

// The materials that metallic archaea spread over (tpp3ddf_MetalicBacteria.shdr):
// a metal layer that grows from a point, and an alpha that goes with it. One
// source for its three shaders. A shader's file defines its steps
// (material_steps.hlsli) and:
//   BACTERIA_SLOT   the pattern the metal grows by
//   METAL_SLOT      the metal layer
//
// What m_materials hold, with places and distances in tenths of a unit:
//   [3].xy    how alpha changes toward edges: the power, and what it is scaled by
//   [4].xyz   the point in the world that the metal grows from
//   [5].xy    the distances from it over which the metal ends
//   [5].zw    those over which it leaves the surface again, from inside
//   [6].xyz   the distances over which alpha changes, and by how much

#include "./material_steps.hlsli"

#ifdef BACTERIA_SLOT
MATERIAL_TEXTURE(metalicBacteria, BACTERIA_SLOT);  // The game's spelling.
#endif
#ifdef METAL_SLOT
MATERIAL_TEXTURE(metalicLayer, METAL_SLOT);
#endif

struct MaterialInput {
  float4 position : SV_Position;
  float4 color : COLOR0;  // rgb: where dirt shows. a: fades the surface, by dither.
  float2 base_uv : TEXCOORD0;
#ifdef EYE_REFLECTION_SLOT
  float3 parallax_direction : TEXCOORD1;  // Not read.
  float3 view_tangent : TEXCOORD2;
  float3 world_position : TEXCOORD3;
#else
  float3 world_position : TEXCOORD1;
#endif
  float3 view_direction : TEXCOORD4;  // From the surface to the camera.
  float3 tangent_to_view[3] : TEXCOORD5;
};

// How far origin_distance lies between two of the material's distances.
float GetRangeShare(float origin_distance, float2 range) {
  return (origin_distance - range.x * 0.1) / (range.y * 0.1 - range.x * 0.1);
}

MaterialOutput EvaluateMaterial(MaterialInput input, bool with_cube) {
  const float2 uv = input.base_uv;
  const float material_index = FetchMaterialIndex(uv);
  const float3 normal = FetchNormalMapBlend(uv, uv, input.tangent_to_view, 1.0);
  const float4 srm = g_tex_srm.Sample(g_sampler_srm, uv);
  float roughness = srm.y;

  // NFetchAlbedoMap2
  const float4 diffuse = g_tex_diffuse.Sample(g_sampler_diffuse, uv);
  const float origin_distance = length(input.world_position - g_psMaterial.m_materials[4].xyz * 0.1);
  const float4 fronts = g_psMaterial.m_materials[5];
#ifdef BACTERIA_SLOT
  const float bacteria = g_tex_metalicBacteria.Sample(g_sampler_metalicBacteria, uv).y;
  const float bare = saturate(bacteria + saturate(GetRangeShare(origin_distance, fronts.xy)) * 2 - 1);
#else
  const float bare = saturate(GetRangeShare(origin_distance, fronts.xy));
#endif
#ifdef METAL_SLOT
  float metal_gap = bare;
#ifdef BACTERIA_SLOT
  if (fronts.w != 0) {
    metal_gap += bacteria * saturate(1.0 - GetRangeShare(origin_distance, fronts.zw));
  }
#endif
  const float4 metal = g_tex_metalicLayer.Sample(g_sampler_metalicLayer, uv);
  const float metal_share = saturate(1 - metal_gap) * metal.a;
#endif
  const float3 alpha_parameters = g_psMaterial.m_materials[6].xyz;
  const float alpha_change = (1.0 - GetRangeShare(origin_distance, alpha_parameters.xy) - bare) * alpha_parameters.z;
#ifdef EYE_REFLECTION_SLOT
  float alpha = saturate(diffuse.a + alpha_change);
#else
  float alpha = saturate(diffuse.a * saturate(1 + alpha_change));
#endif

  float3 color = diffuse.rgb;
#ifdef EYE_REFLECTION_SLOT
  color = GetEyeBlend(color, uv, input.view_tangent);
#endif
#ifdef METAL_SLOT
  color = lerp(color, metal.rgb, metal_share);
#endif
#ifdef DIRT_SLOT
  BlendDirt(uv, input.color.rgb, color, roughness);
#endif
#ifdef TRANSLUCENT_SLOT
  const float translucency = g_tex_translucent.Sample(g_sampler_translucent, uv).y;
#else
  const float translucency = 0.0;
#endif

  // NAdjustAlpha2. The game leaves this normal and view direction at the length they
  // arrive in.
  const float2 edge = g_psMaterial.m_materials[3].xy;
  alpha = (edge.x == 0) ? 0 : lerp(alpha, alpha * edge.y, pow(saturate(1 - dot(input.tangent_to_view[2], input.view_direction)), edge.x));
  ClipAlpha(alpha, input.color.a, input.position.xy);

#ifdef INCIDENCE_VECTOR
  color = AdjustIncidence(color, normal, input.view_direction, srm.x);
#endif
#ifdef EYE_REFLECTION_SLOT
  color = AddEyeReflection(color, normal, srm.x);
#endif
  color = AddReflection(color, normal, input.view_direction, srm, material_index, with_cube);
  return PackMaterial(color, alpha, normal, roughness, srm.x, srm.z, material_index, translucency);
}

#include "../material_capture.hlsli"

#endif  // SRC_GAMES_MGSV_MATERIALS_NATIVE_METALLIC_BACTERIA_HLSLI_
