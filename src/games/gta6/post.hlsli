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

// The postfx gradient is two three-point curves: vertical (top, middle,
// bottom) and horizontal (left, center, right). Each point is a color plus
// a dynamic multiplier times one exposure channel, floored at gradient_min;
// the middle/center can smooth toward the ends' average. Parameters start
// at `base`.
float3 ComputeVerticalGradient(SlotBuffer params, uint base, float3 exposure, float position, float texel_size) {
  float4 top_point = params.Float4(base + 64u);     // w: top weight offset
  float4 middle_point = params.Float4(base + 80u);  // w: where the lower half starts
  float4 bottom_point = params.Float4(base + 96u);  // w: bottom weight offset
  float4 gains = params.Float4(base + 112u);        // x, y: weight scales; z, w: top, middle dynamic mults
  float bottom_gain = params.Float(base + 128u);
  float smooth_t = params.Float(base + 200u);
  float gradient_min = params.Float(base + 208u);

  float3 top = max(gradient_min, mad(gains.z, exposure.r, top_point.rgb));
  float3 middle = max(gradient_min, mad(gains.w, exposure.g, middle_point.rgb));
  float3 bottom = max(gradient_min, mad(bottom_gain, exposure.b, bottom_point.rgb));
  middle = mad(smooth_t, (bottom + top) * 0.5f - middle, middle);

  float v = texel_size * position;
  float top_weight = saturate(top_point.w + saturate(gains.y * v));
  float bottom_weight = saturate(saturate(gains.x * saturate(mad(texel_size, position, -middle_point.w))) - bottom_point.w);
  float3 upper = mad(middle - top, top_weight, top);
  float3 lower = mad(bottom - middle, bottom_weight, middle);
  return mad(lower - upper, v, upper);
}

float3 ComputeHorizontalGradient(SlotBuffer params, uint base, float3 exposure, float position, float texel_size) {
  float4 left_point = params.Float4(base + 128u);    // x: the vertical curve's bottom dynamic mult
  float4 center_point = params.Float4(base + 144u);  // x: left weight offset
  float4 right_point = params.Float4(base + 160u);   // x: where the right half starts
  float4 weights = params.Float4(base + 176u);       // x: right weight offset; y, z: weight scales; w: left dynamic mult
  float4 gains = params.Float4(base + 192u);         // x, y: center, right dynamic mults; w: smooth_t
  float gradient_min = params.Float(base + 208u);

  float3 left = max(gradient_min, mad(weights.w, exposure.r, left_point.yzw));
  float3 center = max(gradient_min, mad(gains.x, exposure.g, center_point.yzw));
  float3 right = max(gradient_min, mad(gains.y, exposure.b, right_point.yzw));
  center = mad(gains.w, (right + left) * 0.5f - center, center);

  float u = texel_size * position;
  float left_weight = saturate(center_point.x + saturate(weights.z * u));
  float right_weight = saturate(saturate(weights.y * saturate(mad(texel_size, position, -right_point.x))) - weights.x);
  float3 left_half = mad(center - left, left_weight, left);
  float3 right_half = mad(right - center, right_weight, center);
  return mad(right_half - left_half, u, left_half);
}

// Scaled squared distance from a rotated vignette ellipse, offset so its
// inner radius is 0: center and axis scales at `base`, rotation at +32,
// inner radius and scale at +48 (x, w).
float ComputeVignetteDistance(SlotBuffer params, uint base, float2 position, float2 texel_size) {
  float4 center = params.Float4(base);
  float4 rotation = params.Float4(base + 32u);
  float4 edge = params.Float4(base + 48u);
  float2 offset = float2(texel_size.x * position.x - center.x, mad(texel_size.y, position.y, -center.y));
  float2 axes = center.zw * float2(mad(rotation.y, offset.y, rotation.x * offset.x), mad(rotation.w, offset.y, rotation.z * offset.x));
  return edge.w * mad(axes.x, axes.x, mad(axes.y, axes.y, -edge.x));
}

// Eases out from the vignette's inner radius: 1 - 2^(-10 d) up to d = 1, then
// nearly 1 plus 2^(10 (d - 2)).
float ComputeVignetteMask(float distance) {
  distance = max(0.f, distance);
  return distance < 1.f ? 1.f - exp2(-10.f * distance)
                        : 0.9980499744f + (distance > 1.f ? exp2(10.f * (distance - 2.f)) : 0.f);
}

#endif  // SRC_GAMES_GTA6_POST_HLSLI_
