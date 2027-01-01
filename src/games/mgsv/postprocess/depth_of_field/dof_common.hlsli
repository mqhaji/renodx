// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_
#define SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_

#include "../../shared.h"

// Shared constants and helpers for Block 2 D3D12 Enhanced Depth of Field.
// Operates on the exposed linear working image and output-size reverse-Z FP32 depth.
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
  float2 jitter_uv;
  uint2 alloc_half_size;
  float2 inv_alloc_half_size;
  uint pyramid_mips;
  float3 dof_end_pad;
};

static const float MAXIMUM_BLUR_PX = 4.0;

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


#endif  // SRC_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DOF_COMMON_HLSLI_
