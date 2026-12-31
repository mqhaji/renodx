// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_MEDIUM_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_MEDIUM_HLSLI_

// What the fog passes share: the passes' constants and the shared atmosphere
// medium helpers (../medium.hlsli).

#include "../medium.hlsli"

static const uint FOG_FLAG_SHADOW_MAPS = 1u;        // The view's sun or moon draw has cascade shadow maps.
static const uint FOG_FLAG_CLOUD_SHADOW = 2u;       // And a cloud shadow texture.
static const uint FOG_FLAG_HISTORY = 4u;            // Last frame's visibility is usable.
static const uint FOG_FLAG_WORLD_SHADOW_MASK = 8u;  // That draw fades its shadows to a world shadow mask.
static const uint FOG_FLAG_TERRAIN = 16u;           // The view's map has terrain and its shadow image is filled.
static const uint FOG_FLAG_LOCAL_LIGHTS = 32u;      // The view's local lights are gathered and sorted into bins.
static const uint FOG_FLAG_TERRAIN_MAP = 64u;       // The view's map has terrain, and the terrain draw's constants describe it.
static const uint FOG_FLAG_LOCAL_HISTORY = 128u;    // Last frame's local light is usable.
static const uint FOG_FLAG_PHYSICAL_MEDIUM = 256u;  // Physical sky tables and sky material are bound.
static const uint FOG_FLAG_SKY_LEVEL = 512u;        // Sky environment level texels are bound.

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
  // What the engine multiplies the fog's light by in place of the scene's
  // exposure (engine/sky_state.hpp); 0 until it is known.
  float fog_exposure;
  // Post-scene exposure scale (true_exposure / SCENE_SCALE); 1 while off.
  float fog_post_exposure_scale;
  float fog_mist_strength;
  float fog_cloudiness;
  float fog_beam_share;
  uint fog_location;
}

float FogNearFieldMaxDepth(float slice_scale) {
  const float far_depth = exp2(1.0 / max(slice_scale, 1.0e-4));
  return min(140.0, 0.9 * far_depth);
}

float FogLightsMatch(float3 toward_fog_light, float3 toward_map_light) {
  return AtmosphereLightsMatch((fog_flags & FOG_FLAG_SHADOW_MAPS) != 0u, toward_fog_light, toward_map_light);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_MEDIUM_HLSLI_
