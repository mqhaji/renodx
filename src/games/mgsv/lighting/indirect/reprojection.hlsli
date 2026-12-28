// SPDX-License-Identifier: MIT
// Copyright and license notices: README.md#credits-and-license.

#ifndef SRC_GAMES_MGSV_LIGHTING_INDIRECT_REPROJECTION_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_INDIRECT_REPROJECTION_HLSLI_

// Where a full-resolution pixel's surface was in the previous frame, for the
// passes that carry results from it (gtvbgi_source, gtvbgi_temporal).
// Include rendering/geometry.hlsli first: FXC ignores its #pragma once, so
// this header cannot include it again.

#include "../../rendering/motion.hlsli"

cbuffer CameraHistory : register(b1) {
  row_major float4x4 current_to_previous_clip;
  float2 current_jitter_uv;
  float2 previous_jitter_uv;
  float velocity_projection_jitter_scale;
  // Whether the diffuse chain's previous results can be read (its D3D12 passes).
  uint history_usable;
  // Whether the previous frame's camera is known, so the matrices here lead to it.
  uint previous_camera_known;
  uint history_padding;
  // Turns a view-space direction of the previous frame into this frame's view.
  row_major float3x4 previous_to_current_view;
}

// A previous-frame tap counts when its recorded view depth is within this
// share of the depth the surface had then, plus how much the surface's depth
// changes between the tap and that point. Object motion gives no previous
// depth, so it is compared with the current depth, more loosely.
static const float CAMERA_DEPTH_TOLERANCE = 0.05;
static const float OBJECT_DEPTH_TOLERANCE = 0.15;
// The most a view depth or its tolerance is stored as, inside the range of the
// 16-bit float images that hold them. The sky lies beyond it.
static const float MAX_STORED_DEPTH = 60000.0;

// The view depth change across spacing pixels in each direction, taken on the
// side that continues the surface so an edge does not widen the test. The cap
// applies where neither side continues it, as on a one-pixel-wide object.
float GetDepthSlope(Texture2D<float4> depth_buffer, int2 pixel, float z, uint2 size, float spacing) {
  float slope = 0.0;
  [unroll] for (uint axis = 0u; axis < 2u; ++axis) {
    const int2 along = int2(axis == 0u, axis == 1u);
    const float before = LinearZ(depth_buffer.Load(int3(clamp(pixel - along, 0, int2(size) - 1), 0)).x);
    const float after = LinearZ(depth_buffer.Load(int3(clamp(pixel + along, 0, int2(size) - 1), 0)).x);
    slope += min(abs(after - z), abs(z - before));
  }
  return min(slope * spacing, 0.5 * z);
}

struct PreviousPoint {
  // In the previous frame's full-resolution pixels, with that frame's jitter;
  // pixel centers are at integers.
  float2 position;
  // The view depth the surface had there.
  float depth;
  // How far a tap's recorded view depth may be from that depth.
  float tolerance;
};

// reach is how much the surface's depth may change between the point and the
// taps read around it. False where the point was behind the previous camera.
bool FindPreviousPoint(int2 pixel, float depth, float z, float reach, uint2 size, float4 object_motion,
                       out PreviousPoint previous) {
  previous = (PreviousPoint)0;
  // This frame's position without its jitter.
  const float2 uv = (float2(pixel) + 0.5) / float2(size);
  float2 previous_uv;
  if (object_motion.r > 0.5) {
    const float2 velocity = MotionPixels(object_motion) / float2(size)
                            - current_jitter_uv * velocity_projection_jitter_scale;
    previous_uv = (uv - current_jitter_uv) - velocity;
    previous.depth = z;
    previous.tolerance = OBJECT_DEPTH_TOLERANCE * z + reach;
  } else {
    const float2 current_ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0) - current_jitter_uv * float2(2.0, -2.0);
    const float4 previous_clip = mul(current_to_previous_clip, float4(current_ndc, depth, 1.0));
    if (!(previous_clip.w > 1e-6)) return false;
    previous_uv = previous_clip.xy / previous_clip.w * float2(0.5, -0.5) + 0.5;
    // The point went in with w = 1 rather than its view depth, so w comes out
    // as the ratio of the two frames' view depths.
    previous.depth = z * previous_clip.w;
    previous.tolerance = (CAMERA_DEPTH_TOLERANCE * z + reach) * previous_clip.w;
  }
  previous.position = (previous_uv + previous_jitter_uv) * float2(size) - 0.5;
  return true;
}

#endif  // SRC_GAMES_MGSV_LIGHTING_INDIRECT_REPROJECTION_HLSLI_
