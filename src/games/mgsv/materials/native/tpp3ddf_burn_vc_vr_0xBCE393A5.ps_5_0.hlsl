// SPDX-License-Identifier: MIT

// The game's burning surfaces (tpp3ddf_burn_vc_vr.shdr). Red of the vertex color
// takes them from intact at 0, over burning at 0.5, to charcoal at 1, and the burn
// texture's alpha sets which parts go first.

#include "./material_steps.hlsli"

MATERIAL_TEXTURE(SubNorm, 3);
MATERIAL_TEXTURE(Burn, 4);
MATERIAL_TEXTURE(Charcoal, 5);

struct MaterialInput {
  float4 position : SV_Position;
  float4 color : COLOR0;       // r: how far it has burnt. a: fades the surface, by dither.
  float4 base_uv : TEXCOORD0;  // zw: of the normal maps.
  float2 burn_uv : TEXCOORD1;
  float3 view_direction : TEXCOORD4;  // From the surface to the camera.
  float3 tangent_to_view[3] : TEXCOORD5;
  float4 screen_position : TEXCOORD8;  // Not read, like the next. The game computes a velocity from them and drops it.
  float2 screen_position_w : TEXCOORD9;
};

MaterialOutput EvaluateMaterial(MaterialInput input, bool with_cube) {
  const float2 uv = input.base_uv.xy;
  const float material_index = FetchMaterialIndex(uv);
  const float4 srm = g_tex_srm.Sample(g_sampler_srm, uv);
  const float4 diffuse = g_tex_diffuse.Sample(g_sampler_diffuse, uv);

  // NFetchBurn
  const float4 burn_parameters = g_psMaterial.m_materials[2];  // x: the burn texture's share. y: what burning adds to roughness.
  const float4 burn = g_tex_Burn.Sample(g_sampler_Burn, input.burn_uv);
  const float3 charcoal = g_tex_Charcoal.Sample(g_sampler_Charcoal, input.burn_uv).rgb;
  const float burning = saturate((input.color.r - 0.25) * 4.0 + burn.a);
  const float burnt = saturate((input.color.r - 0.75) * 4.0 + burn.a);
  const float roughness = saturate(burn_parameters.y * burning + srm.y);
  float3 color = lerp(diffuse.rgb, lerp(diffuse.rgb, burn.rgb, burn_parameters.x), burning);
  color = lerp(color, charcoal, burnt);

  ClipAlpha(diffuse.a, input.color.a, input.position.xy);

  // NFetchNormalMapBlendBurn
  const float4 sub_normal_parameters = g_psMaterial.m_materials[1];  // x: amount. yz: repeats.
  float3 normal = DecodeNormalTexture(g_tex_normal.Sample(g_sampler_normal, input.base_uv.zw));
  normal = BlendSubNormal(normal, DecodeNormalTexture(g_tex_SubNorm.Sample(g_sampler_SubNorm, input.base_uv.zw * sub_normal_parameters.yz)), 1.0, sub_normal_parameters.x * burning);
  normal = TransformTangentToView(normal, input.tangent_to_view);

  color = AddReflection(color, normal, input.view_direction, srm, material_index, with_cube);
  return PackMaterial(color, diffuse.a, normal, roughness, srm.x, srm.z, material_index, 0.0);
}

#include "../material_capture.hlsli"
