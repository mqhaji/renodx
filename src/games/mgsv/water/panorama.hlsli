// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_PANORAMA_HLSLI_
#define SRC_GAMES_MGSV_WATER_PANORAMA_HLSLI_

#include "../sky/atmosphere.hlsli"
#include "./water_constants.hlsli"

// The panorama (water.hpp): what the screen has shown around the
// camera, kept by direction in the sky environment map's layout and carried
// along as the camera moves (panorama.cs_5_0.hlsl). A texel holds the scene's
// light there over the light on an upward surface when it showed
// (PanoramaLight), and in alpha its distance from the camera: PANORAMA_SKY
// where the sky showed, 0 where nothing has shown yet.
static const float PANORAMA_SKY = 60000.0;
static const float PANORAMA_TEXELS_PER_RADIAN = 290.0;
// The side of the panorama's cover (panorama_cover.cs_5_0.hlsl), with its
// border, over the panorama's.
static const float PANORAMA_COVER_SPAN = 1.5;

// The structures' shadow on the sea (panorama_shadow.cs_5_0.hlsl): the texels
// along its side, and what one spans across the sun's light, to the side and
// upward.
static const int SEA_SHADOW_TEXELS = 1024;
static const float2 SEA_SHADOW_TEXEL_UNITS = float2(2.4, 1.6);

// What a ray through the panorama finds (MarchPanorama).
#define PANORAMA_UNKNOWN 0
#define PANORAMA_SURFACE 1
#define PANORAMA_OPEN    2

// The light on an upward surface, as the river draws' constants hold it: the
// ambient pair's and the sun's or moon's. The panorama's light is kept over
// it, so a texel follows the exposure and the time of day after it has left
// the screen.
float3 PanoramaLight() {
  return max((g_psLight.m_lightParams[0].xyz + g_psLight.m_lightParams[1].xyz + g_psObject.m_localParam[1].xyz * saturate(g_psObject.m_localParam[0].y)) * g_psScene.m_exposure.z, 1e-3);
}

// The sky's light over pi on level ground, exposed, from the sky environment
// map's level texels: their three matrices at the world's up
// (sky/sky_environment.cs_5_0.hlsl).
float3 SkyLevelLight(Texture2D<float4> sky_level) {
  float3 light;
  [unroll]
  for (int channel = 0; channel < 3; ++channel) {
    light[channel] = dot(sky_level.Load(int3(3 + 4 * channel, 0, 0)).zw + sky_level.Load(int3(4 + 4 * channel, 0, 0)).zw, 1.0);
  }
  return max(light, 0.0) * g_psScene.m_exposure.z;
}

// The light the panorama's is kept over in place of PanoramaLight where the
// sea updates it, whose draws' constants hold no ambient light.
float3 SeaPanoramaLight(Texture2D<float4> sky_level) {
  return max(SkyLevelLight(sky_level), 1e-3);
}

// Where a point lies in the structures' shadow map: its place in texels, and how
// far toward the sun it is, above zero. The map moves with the camera in whole
// texels, so that the shadows' edges hold still.
float3 SeaShadowPosition(float3 world_position, float3 sun_direction) {
  const float3 side = normalize(float3(sun_direction.z, 0.0, -sun_direction.x));
  const float3 up = cross(sun_direction, side);
  const float2 center = floor(float2(dot(g_psScene.m_eyepos.xyz, side), dot(g_psScene.m_eyepos.xyz, up)) / SEA_SHADOW_TEXEL_UNITS);
  return float3(
      float2(dot(world_position, side), dot(world_position, up)) / SEA_SHADOW_TEXEL_UNITS - center + 0.5 * float(SEA_SHADOW_TEXELS),
      dot(world_position - g_psScene.m_eyepos.xyz, sun_direction) + 8192.0);
}

// Whether a ray's point is behind the surface the panorama holds in the
// point's direction. The ray runs from origin, relative to the panorama's
// center, along direction; the point is the one that shows in the direction
// the fraction along the chord from the origin's direction to the ray's, at 1
// infinitely far. texel, stored: the panorama's texel there and its distance.
bool BehindPanorama(Texture2D<float4> panorama, int size, float3 origin, float3 direction, float fraction, out int2 texel, out float stored) {
  const float origin_distance = length(origin);
  const float3 chord = lerp(origin / origin_distance, direction, fraction);
  texel = min(int2(SkyEnvironmentUv(chord) * float(size)), size - 1);
  stored = panorama.Load(int3(texel, 0)).a;
  // The point's distance is origin_distance x |chord| / (1 - fraction).
  return stored > 0.0 && stored < 0.5 * PANORAMA_SKY && origin_distance * length(chord) > stored * (1.0 - fraction);
}

// Marches a ray through the panorama's distances, from first along it, in
// equal steps along the chord of the directions it shows in (BehindPanorama).
// The panorama holds one surface per direction, so the ray meets a surface
// where it gets behind it between two directions that hold the same surface;
// where their distances differ it went behind something nearer and is out of
// sight until it shows again.
// PANORAMA_OPEN: it shows to its end and ends in the sky, through directions
// that have all been seen. met: the texel of the surface met; travel: how far
// along the ray that is, at least first. origin must not be the center.
int MarchPanorama(Texture2D<float4> panorama, float3 origin, float3 direction, float first, uint steps, out int2 met, out float travel) {
  met = 0;
  travel = 0.0;
  uint width, height;
  panorama.GetDimensions(width, height);
  if (width == 0u) return PANORAMA_UNKNOWN;
  const int size = int(width);
  const float first_fraction = first / (first + length(origin));
  int2 texel;
  float stored;
  bool hidden = BehindPanorama(panorama, size, origin, direction, first_fraction, texel, stored);
  bool unseen = !(stored > 0.0);
  float front = first_fraction;
  float front_stored = stored;
  [loop]
  for (uint step = 1u; step <= steps; ++step) {
    float behind = lerp(first_fraction, 1.0, float(step) / float(steps));
    if (!BehindPanorama(panorama, size, origin, direction, behind, texel, stored)) {
      hidden = false;
      unseen = unseen || !(stored > 0.0);
      front = behind;
      front_stored = stored;
    } else if (!hidden) {
      met = texel;
      float behind_stored = stored;
      [unroll]
      for (uint halving = 0u; halving < 6u; ++halving) {
        const float middle = 0.5 * (front + behind);
        if (BehindPanorama(panorama, size, origin, direction, middle, texel, stored)) {
          behind = middle;
          behind_stored = stored;
          met = texel;
        } else {
          front = middle;
          front_stored = stored;
        }
      }
      if (abs(front_stored - behind_stored) <= 0.1 * behind_stored + 0.25) {
        // Where the ray reaches the surface's distance from the center.
        const float along = dot(origin, direction);
        travel = max(sqrt(max(along * along - dot(origin, origin) + behind_stored * behind_stored, 0.0)) - along, first);
        return PANORAMA_SURFACE;
      }
      hidden = true;
    }
  }
  return (hidden || unseen || stored < 0.5 * PANORAMA_SKY) ? PANORAMA_UNKNOWN : PANORAMA_OPEN;
}

#endif  // SRC_GAMES_MGSV_WATER_PANORAMA_HLSLI_
