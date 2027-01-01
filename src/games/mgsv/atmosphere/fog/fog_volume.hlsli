// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_VOLUME_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_VOLUME_HLSLI_

// The fog volume's layout and the constants the fog passes read.
//
// The volume holds 128 depth slices as a 32 x 4 grid of tiles. Readers address
// a tile by fractions that put the screen's edges half a native cell (1/32 and
// 1/128 of the tile) inside it, whatever the tile's resolution; cells beyond
// lie outside the screen. Slice s is at view depth 2^(s / 127 / k), with k in
// m_fogParam[1].x, and holds the light gathered from the camera to that depth.

#include "../../rendering/random.hlsli"
#include "../rain_cover.hlsli"
#include "./fog_medium.hlsli"

static const float2 FOG_TILES = float2(32.0, 4.0);
static const float FOG_SLICES = 128.0;
static const float2 FOG_CLIP_SCALE = float2(16.0 / 15.0, 64.0 / 63.0);

// The game's scene constants (cPSScene), as the fog draw and the sun draw bind
// them. Matrices are used with the vector on the left, as the game's shaders do.
struct FogScene {
  float4x4 m_projectionView;
  float4x4 m_projection;
  float4x4 m_view;  // View space to world space.
  float4x4 m_shadowProjection;
  float4x4 m_shadowProjection2;
  float4 m_eyepos;
  float4 m_projectionParam;
  float4 m_viewportSize;
  float4 m_exposure;
  float4 m_fogParam[3];
  float4 m_fogColor;
  float4 m_cameraCenterOffset;
  float4 m_shadowMapResolutions;
};

// The game's object constants (cPSObject and cVSObject).
struct FogObject {
  float4x4 m_viewWorld;
  float4x4 m_world;
  float4 m_useWeightCount;
  float4 m_localParam[4];
};

// From the fog draw.
cbuffer FogDrawSystem : register(b0) {
  float4 m_param;
  float4 m_renderInfo;
  float4 m_renderBuffer;
  float4 m_dominantLightDir;
}

cbuffer FogDrawScene : register(b2) {
  FogScene fog_scene;
}

// The fog material. [0]: density, constant share of the forward lobe, start
// distance, sun intensity. [1]: sky color, distance exponent. [2]: forward
// scattering, lobe sharpness. [3]: blue scattering, sky-lit scattering.
// [4].xyw: the rain cover map's center and top. [7]: self-luminance.
cbuffer FogDrawMaterial : register(b4) {
  float4 fog_materials[8];
}

// m_localParam[0] is the eye position, [1] the direction toward the sun or
// moon as the sky draws it.
cbuffer FogDrawObject : register(b5) {
  FogObject fog_object;
}

// From the shadowed sun or moon draw. Its light constants hold the direction
// toward the light in view space ([0]), its color before exposure ([1].xyz;
// surfaces get pi times it), the sphere the shadows end at ([8].x is its
// center's view depth, [8].y its radius, [6].x the fade's rate) and, for
// SSLighting2_Sun_LargestCascade, the world shadow mask's scale ([3].zw). Its
// scene constants hold the cascade matrices and the exposure.
cbuffer SunDrawLight : register(b3) {
  float4 sun_light_params[11];
}

cbuffer SunDrawScene : register(b6) {
  FogScene sun_scene;
}

// From a terrain draw's vertex stage. The material's first vector holds the
// map's tiles across (xy) and a page's share of the height atlas (zw). The
// object's m_localParam[1] is the map's size in x and z with its height range
// in y, and [2] the map's first corner in x and z with its lowest height in y.
cbuffer TerrainDrawMaterial : register(b1) {
  float4 terrain_tiles;
}

cbuffer TerrainDrawObject : register(b8) {
  FogObject terrain_object;
}

// The clip position (before the perspective divide by view depth) of a point
// at fractions (0 to 1) of a tile.
float2 FogClip(float2 tile_fraction) {
  return (tile_fraction * 2.0 - 1.0) * FOG_CLIP_SCALE;
}

float FogSliceDepth(float slice) {
  return exp2(slice / (FOG_SLICES - 1.0) / fog_scene.m_fogParam[1].x);
}

// The view-space position at a clip position and view depth.
float3 FogViewPosition(float2 clip, float view_depth) {
  return float3(clip * fog_scene.m_projectionParam.xy * view_depth, view_depth);
}

// A pass's points move every frame along this sequence (Roberts' R3), offset
// per cell.
float3 CellPoints(uint2 texel) {
  return frac(Random3(uint3(texel, 0x9E3779B9u)) + float(fog_frame & 1023u) * float3(0.8191725134, 0.6710436067, 0.5497004779));
}

// The forward lobe's sharpness: the fog material's, weakened where a shelter
// keeps the rain off the camera.
float FogLobeSharpness(Texture2D<float4> rain_cover, SamplerState linear_clamp) {
  return fog_materials[2].w * ReadRainOpenness(rain_cover, linear_clamp, fog_object.m_localParam[0].xyz, fog_materials[4], 0.001);
}

// Reprojects a world surface endpoint into the previous frame's depth-tagged
// macro sky openness (rgb = openness, a = linear view Z, 0 = sky or unmeasured)
// using a 2x2 depth-weighted bilateral filter to prevent silhouette bleeding
// and disocclusion leaks, and fades endpoint confidence smoothly to 1 over
// 50..100 m so there is no hard cutoff pop. Sets matched = false when no
// depth-compatible measured surface tap exists in the previous frame.
float SamplePrevSkyOpenness(Texture2D<float4> prev_sky_openness, FogScene previous_scene, float3 world_pos, float endpoint_z, out bool matched) {
  matched = false;
  const float endpoint_fade = smoothstep(50.0, 100.0, endpoint_z);
  if ((fog_flags & FOG_FLAG_SKY_OPENNESS) == 0u || endpoint_fade >= 1.0) return 1.0;
  const float3 prev_view = mul((float3x3)previous_scene.m_view, world_pos - previous_scene.m_view[3].xyz);
  if (prev_view.z <= 1.0e-4) return 1.0;
  const float2 prev_clip = prev_view.xy / (prev_view.z * previous_scene.m_projectionParam.xy);
  const float2 prev_uv = float2((prev_clip.x + previous_scene.m_cameraCenterOffset.x) * 0.5 + 0.5,
                                0.5 - (prev_clip.y + previous_scene.m_cameraCenterOffset.y) * 0.5);
  if (any(prev_uv < 0.0) || any(prev_uv > 1.0)) return 1.0;
  uint open_w = 0u, open_h = 0u;
  prev_sky_openness.GetDimensions(open_w, open_h);
  if (open_w == 0u || open_h == 0u) return 1.0;
  const float2 texel = prev_uv * float2(open_w, open_h) - 0.5;
  const int2 base = int2(floor(texel));
  const float2 f = frac(texel);
  const float z_tol = max(0.10 * prev_view.z, 0.5);
  float sum_open = 0.0;
  float sum_weight = 0.0;
  [unroll]
  for (int dy = 0; dy <= 1; ++dy) {
    [unroll]
    for (int dx = 0; dx <= 1; ++dx) {
      const int2 coord = clamp(base + int2(dx, dy), int2(0, 0), int2(int(open_w) - 1, int(open_h) - 1));
      const float4 tap = prev_sky_openness.Load(int3(coord, 0));
      const float dz = abs(tap.a - prev_view.z);
      if (tap.a > 0.0 && dz <= z_tol) {
        const float w_bi = (dx == 0 ? (1.0 - f.x) : f.x) * (dy == 0 ? (1.0 - f.y) : f.y) + 1.0e-3;
        const float w = w_bi * saturate(1.0 - dz / z_tol);
        sum_open += w * saturate(dot(tap.rgb, float3(0.2126, 0.7152, 0.0722)));
        sum_weight += w;
      }
    }
  }
  if (sum_weight <= 1.0e-5) return 1.0;
  matched = true;
  return lerp(sum_open / sum_weight, 1.0, endpoint_fade);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_VOLUME_HLSLI_
