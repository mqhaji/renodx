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
  float simplified_near_start;
  float simplified_near_range;
  uint2 alloc_half_size;
  float2 inv_alloc_half_size;
};

static const float MAXIMUM_BLUR_PX = 4.0;
static const float BOKEH_RADIUS_SCALE = 1.08;

// Exact decoded MGSV signed CoC radius in output pixels:
// negative = foreground (in front of focus), positive = background (behind focus).
float ComputeSignedCocPx(float raw_depth) {
  const float denom = max(raw_depth - depth_x, 1.0e-7);
  const float view_z = (raw_depth > 0.0) ? (depth_y / denom) : min(1.0e6, -depth_y / min(depth_x, -1.0e-7));
  float coc = 0.0;
  if (coc_scale_px > 1.0e-5) {
    coc = ((view_z - focus_z) / max(view_z, 1.0e-4)) * coc_scale_px;
  }
  if (simplified_near_range > 1.0e-5) {
    // Simplified_DoF (DOF_OnlyNear_CoCInitialization): linear near CoC over [start, start + range].
    const float near_t = 1.0 - saturate((view_z - simplified_near_start) / simplified_near_range);
    const float simplified_near = -near_t * max_near_px;
    coc = (coc > 0.0) ? min(coc, max_far_px) : simplified_near;
  } else {
    coc = clamp(coc, -max_near_px, max_far_px);
  }
  return coc;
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

float3 EncodeSceneSrgb(float3 linear_color) {
  const float3 safe = all(isfinite(linear_color)) ? min(max(0.0, linear_color), 65504.0) : 0.0;
  return renodx::color::srgb::Encode(safe);
}

#endif  // SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_
