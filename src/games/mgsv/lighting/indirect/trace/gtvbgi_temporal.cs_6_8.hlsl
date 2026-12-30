// SPDX-License-Identifier: MIT
// Copyright and license notices: ../README.md#credits-and-license.

// GT-VBGI temporal accumulation, run on D3D12 at the diffuse lighting
// resolution between the trace and the application.
//
// The trace's noise changes with every camera sample. Each lighting pixel
// averages this frame's result with the history found where its receiver was
// in the previous frame, carried through the camera's motion or the object's
// where the engine moved it, as the source pass (gtvbgi_source) carries the
// recorded light. History pixels whose receiver depth does not match are left
// out, so newly revealed surfaces start over. A pixel averages up to
// TEMPORAL_MAX_FRAMES frames with equal weights and then keeps that weight for
// each new frame. The history is held within the range of this frame's
// neighboring results, so light that changes, such as a shadow moving across
// the receiver, is not held back for that many frames. The GI's change with
// facing and the blocked share's direction (indirect_diffuse.hlsli) are
// averaged alongside it, turned with the camera, and scaled with the GI and
// the blocked share where those are held.
//
// The history is at the previous frame's exposure and is brought to this
// frame's.

#include "../../../rendering/geometry.hlsli"
#include "../../../shared.h"
#include "../indirect_diffuse.hlsli"
#include "../reprojection.hlsli"
#include "../signal_exposure.hlsli"

Texture2D<float4> depth_buffer : register(t0);
Texture2D<float4> trace_result : register(t1);
Texture2D<float4> trace_direction : register(t2);
Texture2D<float4> trace_occlusion_direction : register(t3);
// The previous frame's output: averaged GI and ambient visibility, and the
// receiver's view depth with the number of frames averaged (zero depth where
// the trace had no usable result). Read only when history_usable is set.
Texture2D<float4> previous_history : register(t4);
Texture2D<float4> previous_receiver : register(t5);
Texture2D<float4> previous_direction : register(t6);
Texture2D<float4> previous_occlusion_direction : register(t7);
// At lighting resolution: the object motion at each lighting pixel's receiver.
Texture2D<float4> receiver_motion : register(t8);
RWTexture2D<float4> history_output : register(u0);
RWTexture2D<float4> receiver_output : register(u1);
RWTexture2D<float4> direction_output : register(u2);
RWTexture2D<float4> occlusion_direction_output : register(u3);

#define TEMPORAL_MAX_FRAMES 32.0

[numthreads(8, 8, 1)] void main(uint3 thread_id : SV_DispatchThreadID) {
  const int2 lighting_pixel = int2(thread_id.xy);
  uint lighting_width, lighting_height;
  trace_result.GetDimensions(lighting_width, lighting_height);
  const int2 lighting_size = int2(lighting_width, lighting_height);
  if (any(lighting_pixel >= lighting_size)) return;
  const float4 current = trace_result.Load(int3(lighting_pixel, 0));
  const float4 current_direction = trace_direction.Load(int3(lighting_pixel, 0));
  const float4 current_occlusion_direction = trace_occlusion_direction.Load(int3(lighting_pixel, 0));

  // 1. The receiver the trace placed at this lighting pixel (the application
  // pass describes the placement).
  const float scale = max(CUSTOM_MGSV_DIFFUSE_RESOLUTION_DIVISOR, 1.0);
  const uint2 size = uint2(buffer_width, buffer_height);
  const int2 pixel = min(int2(floor((float2(lighting_pixel) + 0.5) * scale)), int2(size) - 1);
  const float depth = depth_buffer.Load(int3(pixel, 0)).x;
  const float z = LinearZ(depth);
  const bool usable = depth > 0.0 && z > 0.0 && z < 1.0e6 && HasDiffuseGI(current) && HasAmbientVisibility(current);
  if (!usable) {
    history_output[lighting_pixel] = current;
    receiver_output[lighting_pixel] = 0.0;
    direction_output[lighting_pixel] = current_direction;
    occlusion_direction_output[lighting_pixel] = current_occlusion_direction;
    return;
  }

  // 2. History at the receiver's previous position, from the lighting pixels
  // around it, whose receivers lie up to one lighting pixel from it.
  float4 history = 0.0;
  float4 direction = 0.0;
  float4 occlusion_direction = 0.0;
  float frames = 0.0;
  float accepted = 0.0;
  PreviousPoint previous;
  if (history_usable != 0u && FindPreviousPoint(pixel, depth, z, GetDepthSlope(depth_buffer, pixel, z, size, scale), size,
                        receiver_motion.Load(int3(lighting_pixel, 0)), previous)) {
    const float2 position = (previous.position - floor(0.5 * scale)) / scale;
    const int2 base = int2(floor(position));
    const float2 fraction = position - float2(base);
    [unroll] for (uint tap = 0u; tap < 4u; ++tap) {
      const int2 offset = int2(tap & 1u, tap >> 1u);
      const int2 at = base + offset;
      if (any(at < 0) || any(at >= lighting_size)) continue;
      const float2 receiver = previous_receiver.Load(int3(at, 0)).xy;
      if (!(receiver.x > 0.0) || abs(receiver.x - previous.depth) > previous.tolerance) continue;
      const float2 bilinear = lerp(1.0 - fraction, fraction, float2(offset));
      const float weight = bilinear.x * bilinear.y;
      history += weight * previous_history.Load(int3(at, 0));
      direction += weight * previous_direction.Load(int3(at, 0));
      occlusion_direction += weight * previous_occlusion_direction.Load(int3(at, 0));
      frames += weight * receiver.y;
      accepted += weight;
    }
  }
  const float stored_z = min(z, 60000.0);
  if (!(accepted > 0.25) || any(!isfinite(history)) || any(!isfinite(direction)) || any(!isfinite(occlusion_direction))) {
    history_output[lighting_pixel] = current;
    receiver_output[lighting_pixel] = float4(stored_z, 1.0, 0.0, 0.0);
    direction_output[lighting_pixel] = current_direction;
    occlusion_direction_output[lighting_pixel] = current_occlusion_direction;
    return;
  }
  history /= accepted;
  direction /= accepted;
  direction.xyz = mul(previous_to_current_view, float4(direction.xyz, 0.0));
  occlusion_direction /= accepted;
  occlusion_direction.xyz = mul(previous_to_current_view, float4(occlusion_direction.xyz, 0.0));
  const float exposure_change = signal_unit / previous_signal_unit;
  history.rgb *= exposure_change;
  direction *= exposure_change;
  frames = min(frames / accepted + 1.0, TEMPORAL_MAX_FRAMES);

  // 3. Hold the history within this frame's results around the pixel. Their
  // noise spreads the range wide enough that a steady average stays inside.
  float4 low = current;
  float4 high = current;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      if (x == 0 && y == 0) continue;
      const float4 neighbor = trace_result.Load(int3(clamp(lighting_pixel + int2(x, y), 0, lighting_size - 1), 0));
      if (!HasDiffuseGI(neighbor) || !HasAmbientVisibility(neighbor)) continue;
      low = min(low, neighbor);
      high = max(high, neighbor);
    }
  }
  const float held_luminance = renodx::color::y::from::BT709(history.rgb);
  const float held_occlusion = 1.0 - history.a;
  history = clamp(history, low, high);
  // A black history that the clamp lifts has no fit to scale; it starts flat.
  const float clamped_luminance = renodx::color::y::from::BT709(history.rgb);
  direction = held_luminance > 1e-8 ? clamp(direction * min(clamped_luminance / held_luminance, 16.0), -65504.0, 65504.0) : float4(0.0, 0.0, 0.0, clamped_luminance);
  // A history with nothing blocked that the clamp darkens has no direction to
  // scale; it takes this frame's.
  const float clamped_occlusion = 1.0 - history.a;
  occlusion_direction = held_occlusion > 1e-6 ? occlusion_direction * min(clamped_occlusion / held_occlusion, 16.0) : current_occlusion_direction;
  float4 next_occ_dir = lerp(occlusion_direction, current_occlusion_direction, 1.0 / frames);
  const float occ_len = length(next_occ_dir.xyz);
  if (occ_len > (2.0 / 3.0)) next_occ_dir.xyz *= (2.0 / 3.0) / occ_len;

  history_output[lighting_pixel] = lerp(history, current, 1.0 / frames);
  receiver_output[lighting_pixel] = float4(stored_z, frames, 0.0, 0.0);
  direction_output[lighting_pixel] = clamp(lerp(direction, current_direction, 1.0 / frames), -65504.0, 65504.0);
  occlusion_direction_output[lighting_pixel] = next_occ_dir;
}
