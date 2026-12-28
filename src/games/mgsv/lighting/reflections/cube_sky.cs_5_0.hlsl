// SPDX-License-Identifier: MIT
// Where a cube map of a place shows sky (rendering/texture_maps.hpp), once per cube:
// per texel of a 64 x 64 cube, the share of the cube's texels there that show sky
// in alpha, and their decoded color times that share. A texel shows sky at or
// above the horizon when it is bluer than red with some light, or near white
// (clouds, haze, the baked sun). On Enhanced, water and glass take the sky there
// from the sky environment map and relight the rest (area_cube.hlsli).
TextureCube<float4> cube : register(t0);
SamplerState point_clamp : register(s0);
RWTexture2DArray<float4> sky : register(u0);

// CUBE_SKY_TEXELS in rendering/texture_maps.hpp.
static const uint CUBE_SKY_TEXELS = 64u;

// The faces in Direct3D's order (+x, -x, +y, -y, +z, -z): the direction
// through the face's center and the directions of its texel columns and rows.
static const float3 FACE_FORWARD[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };
static const float3 FACE_RIGHT[6] = { float3(0, 0, -1), float3(0, 0, 1), float3(1, 0, 0), float3(1, 0, 0), float3(1, 0, 0), float3(-1, 0, 0) };
static const float3 FACE_DOWN[6] = { float3(0, -1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1), float3(0, -1, 0), float3(0, -1, 0) };

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  uint cube_size, cube_height, cube_levels;
  cube.GetDimensions(0u, cube_size, cube_height, cube_levels);
  // Every cube texel under this texel, up to 8 x 8.
  const uint samples = clamp(cube_size / CUBE_SKY_TEXELS, 1u, 8u);
  float4 sum = 0.0;
  for (uint row = 0u; row < samples; ++row) {
    for (uint column = 0u; column < samples; ++column) {
      const float2 square = (float2(id.xy * samples + uint2(column, row)) + 0.5) / float(CUBE_SKY_TEXELS * samples) * 2.0 - 1.0;
      const float3 direction = normalize(FACE_FORWARD[id.z] + square.x * FACE_RIGHT[id.z] + square.y * FACE_DOWN[id.z]);
      float3 color = cube.SampleLevel(point_clamp, direction, 0.0).rgb;
#ifndef SRGB_VIEW
      // The river's decode of the cube (DecodeIshiyama in water/river_native.hlsli).
      color = 0.0159964 * color + 0.668276 * color * color + 0.317465 * color * color * color;
#endif
      const bool blue = color.b > 1.05 * color.r && dot(color, float3(0.2126, 0.7152, 0.0722)) > 0.04;
      const float shows_sky = (direction.y > -0.02 && (blue || all(color > 0.603))) ? 1.0 : 0.0;
      sum += float4(color, 1.0) * shows_sky;
    }
  }
  sky[id] = sum / float(samples * samples);
}
