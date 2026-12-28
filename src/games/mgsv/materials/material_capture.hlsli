// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_MATERIALS_MATERIAL_CAPTURE_HLSLI_
#define SRC_GAMES_MGSV_MATERIALS_MATERIAL_CAPTURE_HLSLI_

// The entry point of the material ports in native/. Beside the game's three
// outputs, a port records the surface's color without the baked cube map, where a
// lamp's cover is opaque, and the values this draw wrote (LoadCleanMaterial reads
// them). The file that includes this one declares MaterialInput and
// EvaluateMaterial.

#include "./material_record.hlsli"

Texture2D<uint> material_capture_parameters : register(t20);

void main(MaterialInput input,
          out float4 albedo : SV_Target0,
          out float4 normal : SV_Target1,
          out float4 material : SV_Target2,
          out float4 clean_material : SV_Target3,
          out uint4 material_owner : SV_Target4) {
  const MaterialOutput output = EvaluateMaterial(input, true);
  albedo = output.albedo;
  normal = output.normal;
  material = output.material;
  clean_material = float4(0.0, 0.0, 0.0, -1.0);
  // Blended draws get no capture flag and keep this default: depth only, color unknown.
  material_owner = uint4(0u, 0u, 0u, asuint(input.position.z));
  const uint capture = material_capture_parameters.Load(int3(0, 0, 0));
  if ((capture & 1u) == 0u) return;
  // The compiler shares the texture and geometry work of the two evaluations.
  clean_material = float4(renodx::color::srgb::Decode(saturate(EvaluateMaterial(input, false).albedo.rgb)), output.cover);
  material_owner = uint4(PackMaterialUNorm(albedo), PackMaterialUNorm(normal), PackMaterialUNorm(material), asuint(input.position.z));
}

#endif  // SRC_GAMES_MGSV_MATERIALS_MATERIAL_CAPTURE_HLSLI_
