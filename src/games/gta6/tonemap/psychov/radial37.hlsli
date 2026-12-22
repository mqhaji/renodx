#ifndef RENODX_SHADERS_TONEMAP_PSYCHOV_RADIAL37_HLSL_
#define RENODX_SHADERS_TONEMAP_PSYCHOV_RADIAL37_HLSL_

// Copyright (C) 2026 Carlos Lopez
// SPDX-License-Identifier: MIT
// Bounded compensated arithmetic and radial-boundary API for PsychoV37.
// Inputs are trusted. Boundary directions have unit Euclidean length;
// weights are nonnegative and normalized, target maps normalized cones to
// white-relative target RGB, and peak_ratio > 1. Radius is capped at 128.
// The arithmetic is specialized to normal-range face evaluations, not a
// general-purpose replacement for double precision.
namespace renodx {
namespace tonemap {
namespace psychov {
namespace radial37 {

float2 Add(float2 a, float2 b) {
  precise float sum = a.x + b.x;
  precise float displacement = sum - a.x;
  precise float error = (a.x - (sum - displacement)) + (b.x - displacement);
  precise float tail = error + (a.y + b.y);
  precise float high = sum + tail;
  precise float low = tail - (high - sum);
  return float2(high, low);
}

float2 Multiply(float2 a, float2 b) {
  precise float split_a = 4097.f * a.x;
  precise float split_b = 4097.f * b.x;
  precise float high_a = split_a - (split_a - a.x);
  precise float high_b = split_b - (split_b - b.x);
  precise float low_a = a.x - high_a;
  precise float low_b = b.x - high_b;
  precise float product = a.x * b.x;
  precise float error = ((high_a * high_b - product) + high_a * low_b + low_a * high_b) + low_a * low_b;
  precise float tail = error + (a.x * b.y + a.y * b.x) + a.y * b.y;
  precise float high = product + tail;
  precise float low = tail - (high - product);
  return float2(high, low);
}

float2 Exp2(float slope, float radius) {
  static const float2 table[16] = {
      float2(1.f, 0.f), float2(1.0442737340927124, 4.8334701574503924e-8),
      float2(1.0905077457427979, -1.3077539939843064e-8), float2(1.1387885808944702, 5.3862223126088793e-8),
      float2(1.1892070770263672, 3.7976352729174323e-8), float2(1.2418577671051025, 4.4968381018861692e-8),
      float2(1.2968395948410034, -4.0189995331729733e-8), float2(1.3542555570602417, -1.0123349269974824e-8),
      float2(1.4142135381698608, 2.4203234971764687e-8), float2(1.4768261909484863, -4.5008988536210381e-8),
      float2(1.5422108173370361, 8.0709048333460487e-9), float2(1.6104903221130371, 9.8362171740973281e-9),
      float2(1.6817928552627563, -2.4755326677450284e-8), float2(1.7562521696090698, -9.2357703707079963e-9),
      float2(1.8340080976486206, -1.1239277952768134e-8), float2(1.9152065515518188, 9.845328108326612e-9)};
  float2 exponent = Multiply(float2(slope, 0.f), float2(radius, 0.f));
  float cell = floor(exponent.x * 16.f + .5f);
  float integral = floor(cell / 16.f);
  int index = int(cell - integral * 16.f);
  float2 reduced = Add(exponent, float2(-cell / 16.f, 0.f));
  float2 t = Multiply(reduced, float2(.693147182464599609375, -1.904654299957768e-9));
  precise float tail = t.x * t.x * (.5f + t.x * (1.f / 6.f + t.x * (1.f / 24.f + t.x * (1.f / 120.f + t.x / 720.f))));
  return Multiply(table[index], Add(float2(1.f, 0.f), Add(t, float2(tail, 0.f)))) * exp2(integral);
}

// Shared powers evaluate all six faces. Public for independent probe kernels.
float Margin(float3 equation[6], float2 slopes, float radius) {
  float2 powers = exp2(slopes * radius);
  float minimum = 1e30f;
  [unroll]
  for (int face = 0; face < 6; ++face) {
    minimum = min(minimum, equation[face].x + equation[face].y * powers.x + equation[face].z * powers.y);
  }
  return minimum;
}

// Returns the first cube exit along direction, including stationary-point
// leave/re-enter pockets. diagnostic_long_search selects 48 ordinary float32
// bisections, NOT a higher-precision ground truth.
float Boundary(float3 direction, float3 weights, float3x3 target, float peak_ratio, bool diagnostic_long_search = false) {
  int3 order = int3(0, 1, 2);
  int temporary;
  if (direction[order.x] < direction[order.y]) { temporary = order.x; order.x = order.y; order.y = temporary; }
  if (direction[order.y] < direction[order.z]) { temporary = order.y; order.y = order.z; order.z = temporary; }
  if (direction[order.x] < direction[order.y]) { temporary = order.x; order.x = order.y; order.y = temporary; }
  float2 slopes = float2(direction[order.y] - direction[order.x], direction[order.z] - direction[order.x]);
  float3 equation[6];
  float high = 128.f;
  [unroll]
  for (int face = 0; face < 6; ++face) {
    float3 row = target[face % 3];
    if (face >= 3) row = peak_ratio * weights - row;
    float3 coefficients = float3(row[order.x], row[order.y], row[order.z]);
    equation[face] = coefficients;
    float term = coefficients.y * (1.f - slopes.x / slopes.y);
    [branch]
    if (coefficients.x > 0.f && coefficients.y < 0.f && coefficients.z > 0.f
        && coefficients.y * slopes.x + coefficients.z * slopes.y < 0.f && coefficients.x < -term) {
      float turn = log2(-coefficients.z * slopes.y / (coefficients.y * slopes.x)) / (slopes.x - slopes.y);
      [branch]
      if (turn > 0.f && turn < high) {
        if (coefficients.x + term * exp2(slopes.x * turn) < 0.f) high = turn;
      }
    }
  }
  float low = 0.f;
  if (diagnostic_long_search) {
    [loop]
    for (int step = 0; step < 48; ++step) {
      float midpoint = (low + high) * .5f;
      if (Margin(equation, slopes, midpoint) >= 0.f) low = midpoint;
      else high = midpoint;
    }
    return low;
  }
  float probe = min(1.f, high);
  if (Margin(equation, slopes, probe) >= 0.f) low = probe;
  else high = probe;
  [loop]
  for (int step = 0; step < 8; ++step) {
    float midpoint = (low + high) * .5f;
    if (Margin(equation, slopes, midpoint) >= 0.f) low = midpoint;
    else high = midpoint;
  }
  float center = (low + high) * .5f;
  float2 center_powers = exp2(slopes * center);
  float2 upper_powers = exp2(slopes * high);
  float2 lower_powers = exp2(slopes * low);
  float boundary = 128.f;
  bool found = false;
  [loop]
  for (int crossing_face = 0; crossing_face < 6; ++crossing_face) {
    float3 coefficients = equation[crossing_face];
    float upper_value = coefficients.x + coefficients.y * upper_powers.x + coefficients.z * upper_powers.y;
    if (upper_value == 0.f) { boundary = min(boundary, high); found = true; }
    [branch]
    if (upper_value < 0.f) {
      float2 terms = coefficients.yz * center_powers;
      float value = coefficients.x + terms.x + terms.y;
      float derivative = terms.x * (.6931471805599453f * slopes.x) + terms.y * (.6931471805599453f * slopes.y);
      float half_width = high - center;
      float lower_value = coefficients.x + coefficients.y * lower_powers.x + coefficients.z * lower_powers.y;
      float linear_coefficient = derivative * half_width;
      float quadratic = .5f * (upper_value + lower_value) - value;
      float cubic = .5f * (upper_value - lower_value) - linear_coefficient;
      float discriminant = linear_coefficient * linear_coefficient - 4.f * value * quadratic;
      float signed_root = (linear_coefficient >= 0.f ? 1.f : -1.f) * sqrt(max(discriminant, 0.f));
      float delta = -2.f * value / (linear_coefficient + signed_root);
      delta -= (((cubic * delta + quadratic) * delta + linear_coefficient) * delta + value)
           / ((3.f * cubic * delta + 2.f * quadratic) * delta + linear_coefficient);
      boundary = min(boundary, clamp(center + delta * half_width, low, high));
      found = true;
    }
  }
  low = found ? boundary : low;
  float2 ordinary_powers = exp2(slopes * low);
  float minimum = 1e30f;
  int selected = 0;
  [unroll]
  for (int residual_face = 0; residual_face < 6; ++residual_face) {
    float3 coefficients = equation[residual_face];
    float residual = coefficients.x + coefficients.y * ordinary_powers.x + coefficients.z * ordinary_powers.y;
    if (residual < minimum) { minimum = residual; selected = residual_face; }
  }
  float2 first_power = Exp2(slopes.x, low);
  float2 second_power = Exp2(slopes.y, low);
  float3 coefficients = equation[selected];
  float2 residual = Add(Add(float2(coefficients.x, 0.f), Multiply(float2(coefficients.y, 0.f), first_power)),
                        Multiply(float2(coefficients.z, 0.f), second_power));
  float derivative = .6931471805599453f * (slopes.x * coefficients.y * first_power.x + slopes.y * coefficients.z * second_power.x);
  // This projects a numerical root update, never RGB or the mapping radius.
  return clamp(low - (residual.x + residual.y) / derivative, 0.f, high);
}

}  // namespace radial37
}  // namespace psychov
}  // namespace tonemap
}  // namespace renodx

#endif  // RENODX_SHADERS_TONEMAP_PSYCHOV_RADIAL37_HLSL_