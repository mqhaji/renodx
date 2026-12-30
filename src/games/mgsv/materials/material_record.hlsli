// The material record: one decode of a G-buffer pixel and the specular palette
// for the lighting passes, in the form a ray hit will fill. It also reads the
// records that cube-map material ports write: a cube baked into albedo can be
// removed only while its record still describes the visible albedo.
#ifndef SRC_GAMES_MGSV_MATERIALS_MATERIAL_RECORD_HLSLI_
#define SRC_GAMES_MGSV_MATERIALS_MATERIAL_RECORD_HLSLI_

#include "../../../shaders/color.hlsl"

// The engine's material ID (material B) also indexes the palette. ID 43 marked
// every foliage pixel and nothing else where checked; the diffuse copy before
// skin scattering marks IDs 10 and 110 as skin (materials/README.md).
static const uint MATERIAL_ID_FOLIAGE = 43u;

// The engine packs view-space normals as UNORM: enc.xy = normal.xy * 0.5 + 0.5
// and enc.z = sqrt(normal.z * 0.5 + 0.5). Rebuild XY with the game decoder's
// epsilon, then normalize as the second skin-scatter pass does for comparisons.
float3 DecodeNormal(float3 enc) {
  const float2 xy = enc.xy * 2.0 - 1.0;
  const float nz = 2.0 * enc.z * enc.z - 1.0;
  const float w = 1.0 - nz * nz;
  return normalize(float3(xy * w * rsqrt(w * dot(xy, xy) + 1e-7), nz));
}

uint PackMaterialUNorm(float4 value) {
  const uint4 bytes = (uint4)round(saturate(value) * 255.0);
  return bytes.x | (bytes.y << 8u) | (bytes.z << 16u) | (bytes.w << 24u);
}

// Allow one step per byte: the render target's UNORM conversion and shader
// round() can round a value at a tie in different directions.
bool MatchMaterialUNorm(uint stored, uint current) {
  const uint4 shift = uint4(0u, 8u, 16u, 24u);
  return all(abs(int4((stored >> shift) & 255u) - int4((current >> shift) & 255u)) <= 1);
}

// Color bytes only: decals blend albedo color and never write its alpha.
bool MatchAlbedoUNorm(uint stored, uint current) {
  return MatchMaterialUNorm(stored | 0xFF000000u, current | 0xFF000000u);
}

// Only material shaders that bake a cube into albedo write a record: their
// color without the cube, the three values they wrote, and their depth. RGB
// returns linear material color with the cube removed, including native
// diffuse allocation. Alpha is -1 when that color is not known, else how much of the
// surface is the opaque cover of a lamp.
//
// - No record, or a record that is not the visible surface: that surface never
//   had a cube, so its albedo is the answer.
// - A record whose albedo still matches: the capture's cube-free color.
// - A record whose albedo no longer matches, or that has no captured color: a
//   later writer such as a decal changed this surface, or the draw was blended,
//   so the cube's remaining share is unknown.
//
// A record is the visible surface when it was written at this depth. A cube
// draw that does not write depth leaves a record at another depth; it is the
// visible surface only while all three values it wrote are still there.
//
// `albedo` is the native value as decoded by its sRGB view.
float4 LoadCleanMaterial(Texture2D<float4> color, Texture2D<uint4> owner, int2 pixel, uint2 size,
                         float3 albedo, float4 normal, float4 material, float depth) {
  uint width, height;
  color.GetDimensions(width, height);
  if (width != size.x || height != size.y) return float4(albedo, 0.0);
  const uint4 cube_record = owner.Load(int3(pixel, 0));
  if (cube_record.w == 0u) return float4(albedo, 0.0);
  if (cube_record.w == 0xFFFFFFFFu) return float4(0.0, 0.0, 0.0, -1.0);
  const bool albedo_matches = MatchAlbedoUNorm(cube_record.x, PackMaterialUNorm(float4(renodx::color::srgb::Encode(saturate(albedo)), 0.0)));
  if (cube_record.w != asuint(depth)
      && !(albedo_matches && MatchMaterialUNorm(cube_record.y, PackMaterialUNorm(normal)) && MatchMaterialUNorm(cube_record.z, PackMaterialUNorm(material)))) {
    return float4(albedo, 0.0);
  }
  const float4 clean = color.Load(int3(pixel, 0));
  if (albedo_matches && clean.a >= 0.0 && all(isfinite(clean)) && all(clean.rgb >= 0.0)) return clean;
  return float4(0.0, 0.0, 0.0, -1.0);
}

// The G-buffer holds no class beyond the material ID. Hair is not marked: its
// rate holds a highlight for this view and the main light, so it is right only
// from the camera.
struct MaterialRecord {
  float3 albedo;      // Linear: without a baked cube where known, else the native color.
  bool albedo_known;  // False where the cube's share is unknown (LoadCleanMaterial).
  float cover;        // How much is the opaque cover of a lamp.
  float3 normal;      // View space; not finite for non-finite input.
  float4 native;      // Material target: roughness, rate, ID, translucency.
  uint id;            // Material B as an integer.
};

// The G-buffer values as the caller read them: `albedo` through its sRGB view,
// `normal` and `material` as stored.
MaterialRecord LoadMaterialRecord(Texture2D<float4> clean, Texture2D<uint4> owner, int2 pixel, uint2 size,
                                  float3 albedo, float4 normal, float4 material, float depth) {
  const float4 captured = LoadCleanMaterial(clean, owner, pixel, size, albedo, normal, material, depth);
  MaterialRecord result;
  result.albedo_known = captured.a >= 0.0;
  result.albedo = result.albedo_known ? captured.rgb : albedo;
  result.cover = saturate(captured.a);
  result.normal = DecodeNormal(normal.xyz);
  result.native = material;
  result.id = (uint)round(saturate(material.b) * 255.0);
  return result;
}

static const float COVER_F0 = 0.04;

struct SpecularMaterial {
  float3 f0;
  float roughness;  // Perceptual GGX roughness; alpha = roughness squared.
  float rate;       // Native reflection multiplier, separate from F0.
  bool valid;
};

// The specular terms of a record from the palette (256x2; row 0 tint and
// translucency, row 1 F0 and the second roughness).
SpecularMaterial LoadSpecularMaterial(Texture2D<float4> palette, MaterialRecord record) {
  SpecularMaterial result;
  result.f0 = 0.0;
  result.roughness = 0.0;
  result.rate = 0.0;
  result.valid = false;
  uint width, height;
  palette.GetDimensions(width, height);
  if (width != 256u || height != 2u || !all(isfinite(record.native))) return result;
  const float4 tint = palette.Load(int3(record.id, 0, 0));
  const float4 parameters = palette.Load(int3(record.id, 1, 0));
  if (!all(isfinite(tint)) || !all(isfinite(parameters))) return result;
  // The native shader annotations name row 1 red as F0. The game's Fresnel table
  // is Schlick on an endpoint grid, and reading it as a texture adds 8-bit and
  // interpolation error. Use the authored reflectance directly instead.
  result.f0 = saturate(tint.rgb * parameters.r);
  // A lamp's is that of the reflector behind its cover: seen through the cover's
  // color, and not at all where the cover, plastic, is opaque.
  if (record.cover > 0.0) {
    const float3 cover_color = (record.albedo + 1e-4) / (renodx::math::Max(record.albedo) + 1e-4);
    result.f0 = lerp(result.f0 * cover_color, COVER_F0, record.cover);
  }
  // The captured native power table matches this exponent, including row 1
  // alpha (ANISO_ROUGHNESS), which changes lobe width and gain even though no
  // tangent direction is supplied. Normalize that power lobe, then match its
  // peak to GGX: alpha^2 = 2 / (power + 2). This keeps the native width but not
  // the native gain. The two distributions have different tails, so this is an
  // isotropic approximation, not recovered physical surface data (README.md).
  const float native_roughness = max(saturate(record.native.r), saturate(parameters.a));
  const float power = exp2(12.0 - 11.0 * native_roughness);
  result.roughness = pow(2.0 / (power + 2.0), 0.25);
  // Zero reflectance has no interface in this model. In particular, a black
  // native specular tint must not acquire Schlick's white grazing response.
  result.rate = any(result.f0 > 0.0) ? saturate(record.native.g) : 0.0;
  result.valid = true;
  return result;
}

#endif  // SRC_GAMES_MGSV_MATERIALS_MATERIAL_RECORD_HLSLI_
