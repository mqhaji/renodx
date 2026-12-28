// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_COMMON_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_COMMON_HLSLI_

#include "../../rendering/geometry.hlsli"
#include "../indirect/reprojection.hlsli"
#include "../../materials/brdf.hlsli"
#include "../../third_party/nrd/NRD.hlsli"

// Shared declarations for the enhanced reflection passes, which run on D3D12
// in the diffuse chain's submission. They read the constants that chain binds:
// the scatter's geometry (b0, rendering/geometry.hlsli), the camera's history
// (b1, indirect/reprojection.hlsli) and the exposure (b4,
// indirect/signal_exposure.hlsli).
cbuffer ReflectionConstants : register(b3) {
  uint2 reflection_size;
  uint reflection_sample;
  uint maximum_mip;
  float environment_occlusion_strength;
  // Bit 1: the NRD Validation debug view is active. Bit 2: the previous
  // frame's lit scene, environment and material response can be read. Bit 3: the sky environment
  // map can be read. Bit 4: the Sky Openness debug view is active; the trace
  // writes the openness in place of the visibility.
  uint reflection_flags;
  float2 reflection_padding;
  float3 hit_distance_parameters;
  float reflection_padding2;
  // Turns a view-space direction into world space; NRD takes world normals.
  row_major float3x4 view_to_world;
};

// How deep a surface is taken to be behind the depth the camera sees, in game
// units: the slab a reflection ray can hit, and how far in front of a surface
// a forward-drawn layer still counts as part of it.
static const float REFLECTION_SURFACE_THICKNESS = 0.05;

// Positive linear view depth from native reverse-Z depth.
float GetReflectionDepth(float depth) {
  return projection_parameters.z / max(depth - projection_parameters.w, 1e-7);
}

// pixel is in pixels with centers at half integers. The scatter's camera
// center includes projection jitter; subtracting it gives the true camera ray
// through this depth pixel.
float3 GetReflectionPosition(float2 pixel, float depth) {
  return ViewPos(pixel, GetReflectionDepth(depth));
}

#endif
