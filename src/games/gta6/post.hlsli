#ifndef SRC_GAMES_GTA6_POST_HLSLI_
#define SRC_GAMES_GTA6_POST_HLSLI_

#include "./common.hlsli"

// Math the post composite shares with the local exposure grid, which
// rebuilds the composite's color to bin it.
//
// Screen positions are position * texel_size: the grid passes pixel centers
// and its texel size, the composite UVs and 1, so each rounds the offsets as
// the game does (some as one mad from the pixel position).

// Luminance with the exposure's weights (SMPTE 240M), in the game's order.
float ComputeExposureLuminance(float3 color) {
  precise float luminance = mad(0.0721f, color.b, mad(0.2125f, color.r, 0.7154f * color.g));
  return luminance;
}

// The screen tint is two three-point curves, one down the screen (top,
// middle, bottom) and one across it (left, middle, right). Each point is a
// color plus a gain times one exposure channel, floored; the middle can be
// pulled toward the ends' average. The parameters start at `base`.
float3 ComputeScreenTintDown(SlotBuffer params, uint base, float3 exposure, float position, float texel_size) {
  float4 top_point = params.Float4(base + 64u);     // w: top weight offset
  float4 middle_point = params.Float4(base + 80u);  // w: where the lower half starts
  float4 bottom_point = params.Float4(base + 96u);  // w: bottom weight offset
  float4 gains = params.Float4(base + 112u);        // x, y: weight scales; z, w: top, middle gains
  float bottom_gain = params.Float(base + 128u);
  float pull = params.Float(base + 200u);
  float tint_floor = params.Float(base + 208u);

  float3 top = max(tint_floor, mad(gains.z, exposure.r, top_point.rgb));
  float3 middle = max(tint_floor, mad(gains.w, exposure.g, middle_point.rgb));
  float3 bottom = max(tint_floor, mad(bottom_gain, exposure.b, bottom_point.rgb));
  middle = mad(pull, (bottom + top) * 0.5f - middle, middle);

  float v = texel_size * position;
  float top_weight = saturate(top_point.w + saturate(gains.y * v));
  float bottom_weight = saturate(saturate(gains.x * saturate(mad(texel_size, position, -middle_point.w))) - bottom_point.w);
  float3 upper = mad(middle - top, top_weight, top);
  float3 lower = mad(bottom - middle, bottom_weight, middle);
  return mad(lower - upper, v, upper);
}

float3 ComputeScreenTintAcross(SlotBuffer params, uint base, float3 exposure, float position, float texel_size) {
  float4 left_point = params.Float4(base + 128u);    // x: the down curve's bottom gain
  float4 middle_point = params.Float4(base + 144u);  // x: left weight offset
  float4 right_point = params.Float4(base + 160u);   // x: where the right half starts
  float4 weights = params.Float4(base + 176u);       // x: right weight offset; y, z: weight scales; w: left gain
  float4 gains = params.Float4(base + 192u);         // x, y: middle, right gains; w: pull
  float tint_floor = params.Float(base + 208u);

  float3 left = max(tint_floor, mad(weights.w, exposure.r, left_point.yzw));
  float3 middle = max(tint_floor, mad(gains.x, exposure.g, middle_point.yzw));
  float3 right = max(tint_floor, mad(gains.y, exposure.b, right_point.yzw));
  middle = mad(gains.w, (right + left) * 0.5f - middle, middle);

  float u = texel_size * position;
  float left_weight = saturate(middle_point.x + saturate(weights.z * u));
  float right_weight = saturate(saturate(weights.y * saturate(mad(texel_size, position, -right_point.x))) - weights.x);
  float3 left_half = mad(middle - left, left_weight, left);
  float3 right_half = mad(right - middle, right_weight, middle);
  return mad(right_half - left_half, u, left_half);
}

// Scaled squared distance from a rotated ellipse, offset so its edge is 0:
// center and axis scales at `base`, the rotation at +32, the edge and the
// scale at +48 (x, w).
float ComputeEllipseDistance(SlotBuffer params, uint base, float2 position, float2 texel_size) {
  float4 center = params.Float4(base);
  float4 rotation = params.Float4(base + 32u);
  float4 edge = params.Float4(base + 48u);
  float2 offset = float2(texel_size.x * position.x - center.x, mad(texel_size.y, position.y, -center.y));
  float2 axes = center.zw * float2(mad(rotation.y, offset.y, rotation.x * offset.x), mad(rotation.w, offset.y, rotation.z * offset.x));
  return edge.w * mad(axes.x, axes.x, mad(axes.y, axes.y, -edge.x));
}

// Eases out from the ellipse's edge: 1 - 2^(-10 d) up to d = 1, then nearly 1
// plus 2^(10 (d - 2)).
float ComputeEllipseMask(float distance) {
  distance = max(0.f, distance);
  return distance < 1.f ? 1.f - exp2(-10.f * distance)
                        : 0.9980499744f + (distance > 1.f ? exp2(10.f * (distance - 2.f)) : 0.f);
}

#endif  // SRC_GAMES_GTA6_POST_HLSLI_
