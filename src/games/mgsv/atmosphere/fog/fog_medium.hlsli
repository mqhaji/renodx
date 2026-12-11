// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_MEDIUM_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_MEDIUM_HLSLI_

// What the fog passes and the sky environment map (sky/sky_environment.cs_5_0.hlsl)
// share: the passes' constants and the game's fog medium (VolFog_TppVolFog).
// materials is the fog draw's material (fog_volume.hlsli).

static const uint FOG_FLAG_SHADOW_MAPS = 1u;        // The view's sun or moon draw has cascade shadow maps.
static const uint FOG_FLAG_CLOUD_SHADOW = 2u;       // And a cloud shadow texture.
static const uint FOG_FLAG_HISTORY = 4u;            // Last frame's visibility is usable.
static const uint FOG_FLAG_WORLD_SHADOW_MASK = 8u;  // That draw fades its shadows to a world shadow mask.
static const uint FOG_FLAG_TERRAIN = 16u;           // The view's map has terrain and its shadow image is filled.
static const uint FOG_FLAG_LOCAL_LIGHTS = 32u;      // The view's local lights are gathered and sorted into bins.
static const uint FOG_FLAG_TERRAIN_MAP = 64u;       // The view's map has terrain, and the terrain draw's constants describe it.
static const uint FOG_FLAG_LOCAL_HISTORY = 128u;    // Last frame's local light is usable.

cbuffer FogPass : register(b10) {
  uint fog_frame;  // Counts the pass's executions.
  uint fog_flags;
  float fog_shadow_strength;  // The Fog Shadow Strength setting, 0 to 1.
  uint fog_debug_view;        // The Fog Debug View setting.
  float fog_local_lights;     // The Local Lights in Fog setting, 0 to 1.
  uint fog_cells_x;           // The volume's cells per slice.
  uint fog_cells_y;
  float fog_height_falloff;  // The Fog Height Falloff setting: the share of the fog lost per unit of height.
  float fog_time;            // Seconds, wrapped to a few hours, for the drift of uneven fog.
  float fog_unevenness;      // The Fog Unevenness setting, 0 to 1.
}

// How far the shadow maps' and the clouds' shadows apply to the fog's light.
// Around dawn and dusk the shadow maps belong to one body (the moon, or a sun
// the engine holds well above the horizon) while the fog is lit from another
// direction (the rising or setting sun). The shadows apply in full while the
// two directions are within 30 degrees and not at all beyond 45.
float FogMapShadows(float3 toward_fog_light, float3 toward_map_light) {
  return (fog_flags & FOG_FLAG_SHADOW_MAPS) != 0u ? fog_shadow_strength * smoothstep(0.7071, 0.8660, dot(toward_fog_light, toward_map_light)) : 0.0;
}

// The light a unit of optical distance scatters toward the camera, and the
// scattering coefficient that light is over.
struct FogSource {
  float3 sunlit;  // The sun's or moon's, where it reaches.
  float3 skylit;
  float3 scattering;
};

// Along a ray at this cosine from the light: the sun's light by the forward
// lobe of this sharpness and the blue term, the sky's by the third.
FogSource FogMediumSource(float4 materials[8], float cosine, float sharpness) {
  const float forward_lobe = 0.0795774683 * (1.0 - sharpness * sharpness) / ((1.0 - sharpness * cosine) * (1.0 - sharpness * cosine));
  FogSource source;
  source.sunlit = (materials[2].xyz * (materials[0].y + (1.0 - materials[0].y) * forward_lobe) + materials[3].xyz * (0.0596831031 * (1.0 + cosine * cosine))) * materials[0].w;
  source.skylit = materials[3].w * materials[1].xyz;
  source.scattering = materials[3].xyz + materials[2].xyz + materials[3].w;
  return source;
}

// The fog's thickness between two distances along a ray. The game's optical
// depth is a scattering coefficient times a power of the distance past the
// start distance; this is that power's part, which the coefficients multiply.
// It falls off with height above a reference: eye_height is the eye's above
// it, climb the ray's rise per unit of distance, falloff the share lost per
// unit of height. Over a stretch whose height changes from a to b the mean of
// exp(-f h) is (exp(-f a) - exp(-f b)) / (f (b - a)). Below the reference the
// density stays the game's, which makes the mean approximate for a stretch
// that crosses it.
float FogMediumThickness(float4 materials[8], float near, float far, float eye_height, float climb, float falloff) {
  const float low = falloff * max(eye_height + climb * near, 0.0);
  const float high = falloff * max(eye_height + climb * far, 0.0);
  return (pow(max(far - materials[0].z, 0.0), materials[1].w) - pow(max(near - materials[0].z, 0.0), materials[1].w))
         * (abs(high - low) > 1.0e-3 ? (exp(-low) - exp(-high)) / (high - low) : exp(-0.5 * (low + high)));
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_MEDIUM_HLSLI_
