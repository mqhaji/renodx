// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_
#define SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_

#include "../../shared.h"

// Shared constants and helpers for Block 2 D3D12 Enhanced Depth of Field.
// Operates directly on the reconstruction output (sRGB-encoded linear HDR +
// rain + scene alpha) and output-size reverse-Z FP32 depth.
cbuffer DofConstants : register(b0) {
  uint2 output_size;
  uint2 half_size;
  uint2 tile_size;
  float2 inv_output_size;
  float2 inv_half_size;
  float depth_x;
  float depth_y;
  float focus_z;
  float coc_scale_px;
  float max_near_px;
  float max_far_px;
  float smallest_blur_px;
  uint dilate_tiles;
  float highlight_peak;
  float dof_pad0;
  uint2 alloc_half_size;
  float2 inv_alloc_half_size;
  float4 dof_end_pad;
};

static const float MAXIMUM_BLUR_PX = 4.0;
static const float3 HIGHLIGHT_LUMA = float3(0.2125, 0.7154, 0.0721);

// Exact decoded MGSV signed CoC radius in output pixels:
// negative = foreground (in front of focus), positive = background (behind focus).
float ComputeSignedCocPx(float raw_depth) {
  const float denom = max(raw_depth - depth_x, 1.0e-7);
  const float view_z = (raw_depth > 0.0) ? (depth_y / denom) : min(1.0e6, -depth_y / min(depth_x, -1.0e-7));
  float coc = 0.0;
  if (coc_scale_px > 1.0e-5) {
    coc = ((view_z - focus_z) / max(view_z, 1.0e-4)) * coc_scale_px;
  }
  return clamp(coc, -max_near_px, max_far_px);
}

// Exact MGSV scatter blur ramp (DOF_ScatterCompositeNear/Far):
// 0 for |CoC| <= smallest_blur_px (1.7 px at 4K, 0.85 px at 1080p),
// reaching 1 at 0.5 * (smallest_blur_px + MAXIMUM_BLUR_PX) (2.85 px at 4K).
float ComputeBlurMask(float abs_coc_px) {
  const float ramp = max((MAXIMUM_BLUR_PX - smallest_blur_px) * 0.5, 1.0e-4);
  return saturate((abs_coc_px - smallest_blur_px) / ramp);
}

float3 DecodeSceneLinear(float3 encoded) {
  const float3 safe = all(isfinite(encoded)) ? max(0.0, encoded) : 0.0;
  return min(renodx::color::srgb::DecodeSafe(safe), 65504.0);
}

// Vanilla scatter ColorDecode. Limited Scatter sets highlight_peak to 0, so this
// leaves the decoded RGB unchanged. Full Scatter rebuilds HDR from scene alpha.
float3 DecodeScatterHighlight(float3 linear_color, float scene_alpha) {
  if (highlight_peak <= 0.0) return linear_color;
  const float luma = max(dot(linear_color, HIGHLIGHT_LUMA), 1.0e-6);
  const float hdr = min(scene_alpha * scene_alpha * 32.0, highlight_peak);
  return (hdr >= 1.0) ? (linear_color * (hdr / luma)) : linear_color;
}

float3 EncodeSceneSrgb(float3 linear_color) {
  const float3 safe = all(isfinite(linear_color)) ? min(max(0.0, linear_color), 65504.0) : 0.0;
  return renodx::color::srgb::Encode(safe);
}

#endif  // SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_
