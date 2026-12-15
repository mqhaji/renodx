// The engine's geometry constants (bound at b0 for the skin-scatter passes) and
// view depth and position reconstruction, shared by the screen-space lighting
// trace and its filters. Normals decode in materials/material_record.hlsli.

#pragma once

cbuffer MGSVGeometryConstants : register(b0) {
  uint buffer_width : packoffset(c0);
  uint buffer_height : packoffset(c0.y);
  uint tiles_x : packoffset(c0.z);
  uint tiles_y : packoffset(c0.w);
  float2 half_fov_recip : packoffset(c1);
  float2 camera_center_offset : packoffset(c1.z);
  float4 projection_parameters : packoffset(c2);
  float2 tweak_parameters : packoffset(c3);
  float fade : packoffset(c3.z);
  float padding : packoffset(c3.w);
}

// Linear view depth, using the same expression as the game's passes.
float LinearZ(float depth) {
  return projection_parameters.z / max(depth - projection_parameters.w, 1e-6);
}

// View position from the integer coordinates used to load a full-resolution texel.
// Like the native second skin-scatter pass (0xB2601810), divide them by the buffer
// size without adding a half pixel. Flip screen Y before subtracting the camera
// center offset, and keep the signed projection factors, including the engine's
// negative X scale. The center offset already includes this scene's jitter.
float3 ViewPos(float2 pixel, float z) {
  const float2 ndc = pixel / float2(buffer_width, buffer_height) * 2.0 - 1.0;
  return float3((float2(ndc.x, -ndc.y) - camera_center_offset.xy)
                    * projection_parameters.xy * z,
                z);
}
