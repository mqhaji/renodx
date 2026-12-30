// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_SHADOWS_PCSS_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_SHADOWS_PCSS_HLSLI_

// PCSS (percentage-closer soft shadows) for the game's sun/moon, spot, and
// point-light shadow maps, used by the native light shader replacements. Each
// filter searches the map for blockers, sizes the soft edge from their distance
// to the receiver, then filters with hardware depth comparisons. A search that
// finds only blockers is in the umbra and skips the filter. When it cannot
// filter (no blocker found, a radius under one texel, a receiver plane that
// reaches a blocker, local-light softness off, or no usable sample), it returns
// filtered = false and the caller runs the native four-tap filter; with no
// usable projection the result is also invalid. Shadow-map depth is reversed
// in all three: larger values are nearer the light.
// How a valid result was reached, for the Native Fallback debug view.
static const uint PCSS_OUTCOME_NATIVE = 0u;  // Softness off or no usable sample.
static const uint PCSS_OUTCOME_FILTERED = 1u;
static const uint PCSS_OUTCOME_NO_BLOCKER = 2u;
static const uint PCSS_OUTCOME_UMBRA = 3u;
static const uint PCSS_OUTCOME_SUBTEXEL = 4u;
static const uint PCSS_OUTCOME_PLANE = 5u;
struct PcssResult {
  // The native light shaders square the map visibility they are given, a
  // shaping of their four-tap result. A filtered result is the square root of
  // the share of the source the pixel sees, so that share is what lights it.
  float visibility;
  float blocker_gap;  // Receiver-to-blocker distance in game units.
  float radius;       // Soft edge radius in game units, before projection to texture UV.
  uint region;        // Sun cascade or point-light hemisphere, for diagnostics.
  uint outcome;       // PCSS_OUTCOME_*, when valid.
  bool valid;
  bool filtered;  // False asks the caller to evaluate the native four-tap filter.
};

// The native four taps sit about 0.73 texel from the pixel (root mean square),
// and a disk of radius r spreads its taps r / sqrt(2). Under one texel the
// native filter is the softer of the two, so a soft edge never gets sharper as
// its radius grows past the switch.
static const float PCSS_MINIMUM_TEXELS = 1.0;
// Fixed sample counts keep the shadow path small and predictable. Each blocker
// sample gathers four texels, and one more gather covers the pixel's own texels.
static const uint PCSS_SUN_BLOCKER_SAMPLES = 8u;
static const uint PCSS_LOCAL_BLOCKER_SAMPLES = 4u;
static const uint PCSS_FILTER_SAMPLES = 4u;
static const float PCSS_MAX_RADIUS = 0.25;
// Byte offset of the cached PcssProjection in each light's contact-shadow record.
static const uint PCSS_PROJECTION_OFFSET = 348u;
// PCSS and the contact-shadow trace use the same light sizes, both scaled by
// Shadow Softness: an angular radius of 0.27 degrees for the sun or moon, and a
// radius of 0.05 game units for local lights.
static const float SHADOW_DIRECTIONAL_ANGULAR_RADIUS = 0.27 * 0.01745329252;
static const float SHADOW_LOCAL_SOURCE_RADIUS = 0.05;
// Contact shadows supply fine detail; bound their small spatial filter in
// render pixels rather than widening a sparsely sampled kernel indefinitely.
static const float SHADOW_CONTACT_FILTER_RADIUS = 2.0;
// A contact shadow far from its caster has a wider soft edge than that small
// filter can make. Up to this radius, in render pixels, the light shader
// spreads taps over a disk instead.
static const float SHADOW_CONTACT_WIDE_RADIUS = 12.0;

// How much of its soft filter and contact shadow the sun or moon keeps, from
// its light after exposure. Under a closed sky that light is too dim for
// either to show (below 0.001, a fraction of a display step on any surface),
// and the shadow map's hard taps still keep its highlights out of the shade.
// Both come back by 0.004.
float SunShadowDetail(float3 light) {
  return saturate((max(light.r, max(light.g, light.b)) * CUSTOM_POST_SCENE_EXPOSURE_SCALE - 0.001) / 0.003);
}

struct PcssProjection {
  float2 uv_scale;
  float depth_scale;
  float depth_a;
  float depth_b;
};

// These values depend on the light matrix, not the shaded pixel. The contact
// setup dispatch calculates them once per light; the pixel shader calls this
// directly when that cached copy is unavailable.
PcssProjection CalculatePcssProjection(float4x4 projection, float4x4 cascades, bool directional) {
  PcssProjection result = (PcssProjection)0;
  if (directional) {
    result.uv_scale = 0.25 * float2(length(projection._m00_m10_m20), length(projection._m01_m11_m21));
    result.depth_scale = length(projection._m02_m12_m22) * abs(cascades._m30);
  } else {
    float3 w_axis = projection._m03_m13_m23;
    float w_scale_squared = dot(w_axis, w_axis);
    if (w_scale_squared <= 0.0) return result;
    result.depth_scale = sqrt(w_scale_squared);
    // Native perspective depth is a + b / w. Use the W axis so camera
    // rotation and translation do not contaminate the depth conversion.
    result.depth_a = dot(projection._m02_m12_m22, w_axis) / w_scale_squared;
    result.depth_b = projection._m32 - result.depth_a * projection._m33;
    float3 u_axis = projection._m00_m10_m20;
    float3 v_axis = projection._m01_m11_m21;
    result.uv_scale = float2(length(u_axis - w_axis * (dot(u_axis, w_axis) / w_scale_squared)),
                             length(v_axis - w_axis * (dot(v_axis, w_axis) / w_scale_squared)))
                      / result.depth_scale;
  }
  return result;
}

// Golden-angle directions form a disk when combined with the radial spacing below.
// Precomputing them avoids trigonometry for every sample.
static const float2 PCSS_DIRECTIONS[12] = {
  float2(1.00000000, 0.00000000),
  float2(-0.73736888, 0.67549029),
  float2(0.08742572, -0.99617104),
  float2(0.60843886, 0.79360075),
  float2(-0.98471349, -0.17418195),
  float2(0.84375529, -0.53672805),
  float2(-0.25960430, 0.96571507),
  float2(-0.46090702, -0.88744843),
  float2(0.93932130, 0.34303863),
  float2(-0.92434556, 0.38155641),
  float2(0.42384600, -0.90573427),
  float2(0.29928386, 0.95416412)
};

Texture2DArray<float2> shadow_noise : register(t20);

float2 PcssDisk(uint index, uint count, float2 rotation, float radial_jitter) {
  float2 direction = PCSS_DIRECTIONS[index];
  // Each sample gets a radial band. Square-root spacing spreads them over disk area.
  return float2(direction.x * rotation.x - direction.y * rotation.y,
                direction.x * rotation.y + direction.y * rotation.x)
         * sqrt((float(index) + radial_jitter) / float(count));
}

float2 PcssNoise(float2 pixel) {
  // RG chooses disk rotation and radial offset. The 32-layer sequence repeats;
  // this sample jitter is independent of camera-projection jitter.
  return shadow_noise.Load(int4(uint2(pixel) & 127u, uint(CUSTOM_SHADOW_NOISE_FRAME) & 31u, 0));
}

// The game's four-tap filter, used whenever PCSS does not filter. All light
// types share this pattern. Scale the offsets by projected W before dividing,
// matching the spotlight's native order of operations.
float NativeShadowVisibility(Texture2D<float4> shadow_map, SamplerComparisonState comparison,
                             float4 projected, float2 map_size, float2 pixel) {
  float4 pattern = frac((pixel.xyxy - 0.5) * 0.5) >= 0.300000012
                       ? float4(0.625, 0.625, -0.375, -0.375)
                       : float4(0.375, 0.375, -0.625, -0.625);
  float4 offset = (projected.wwww / map_size.xyxy) * pattern;
  float reference = projected.z / projected.w;
  float occlusion = shadow_map.SampleCmpLevelZero(comparison, (projected.xy + offset.xy) / projected.w, reference).x;
  occlusion += shadow_map.SampleCmpLevelZero(comparison, (projected.xy + offset.zy) / projected.w, reference).x;
  occlusion += shadow_map.SampleCmpLevelZero(comparison, (projected.xy + offset.xw) / projected.w, reference).x;
  occlusion += shadow_map.SampleCmpLevelZero(comparison, (projected.xy + offset.zw) / projected.w, reference).x;
  return 1.0 - occlusion * 0.25;
}

// Receiver-plane slope: shadow depth change per unit of shadow-map UV, solved
// from the screen-space derivatives of UV and depth.
float2 PcssDepthGradient(float2 uv_dx, float2 uv_dy, float depth_dx, float depth_dy) {
  float determinant = uv_dx.x * uv_dy.y - uv_dx.y * uv_dy.x;
  if (abs(determinant) <= 1e-20) return 0.0;
  return float2(depth_dx * uv_dy.y - depth_dy * uv_dx.y,
                depth_dy * uv_dx.x - depth_dx * uv_dy.x)
         / determinant;
}

float PcssReceiverBias(float2 depth_gradient, float2 texel) {
  // Two D24 depth steps plus the half-texel slope footprint keep the receiver
  // from shadowing itself. Positive bias moves reverse depth toward the light.
  return 2.0 / 16777215.0 + 0.5 * dot(abs(depth_gradient), texel);
}

// Gather returns the four texels around the queried point in the order
// (-u, +v), (+u, +v), (+u, -v), (-u, -v), each half a texel away (gather4
// reference). Querying a texel corner makes those centers exact.
static const float4 PCSS_GATHER_U = float4(-0.5, 0.5, 0.5, -0.5);
static const float4 PCSS_GATHER_V = float4(0.5, 0.5, -0.5, -0.5);

float2 PcssGatherCorner(float2 uv, float2 size) {
  return (floor(uv * size - 0.5) + 1.0) / size;
}

// Shadow-map debug views: 1 blocker distance, 2 filter radius, 3 visibility,
// 4 cascade or hemisphere, 5 native fallback. Magenta means no PCSS result.
// value.visibility is the map visibility the caller used, filtered or native.
float3 PcssDebug(PcssResult value, uint view, float max_radius) {
  if (!value.valid) return float3(1.0, 0.0, 1.0);
  switch (view) {
    case 5u: {
      // Green filtered; dark green umbra; black no blocker and lit; orange no
      // blocker but the native taps found shadow (a missed caster); blue under
      // one texel; red the receiver plane reached a blocker; yellow other native.
      switch (value.outcome) {
        case PCSS_OUTCOME_FILTERED:   return float3(0.0, 1.0, 0.0);
        case PCSS_OUTCOME_UMBRA:      return float3(0.0, 0.35, 0.0);
        case PCSS_OUTCOME_NO_BLOCKER: return value.visibility < 0.999 ? float3(1.0, 0.5, 0.0) : 0.0;
        case PCSS_OUTCOME_SUBTEXEL:   return float3(0.0, 0.0, 1.0);
        case PCSS_OUTCOME_PLANE:      return float3(1.0, 0.0, 0.0);
      }
      return float3(1.0, 1.0, 0.0);
    }
    case 1u: return value.blocker_gap / (1.0 + value.blocker_gap);
    case 2u: return value.radius / max(max_radius, 1e-6);
    case 3u: return value.visibility;
    case 4u: {
      const float3 colors[4] = { float3(1.0, 0.2, 0.2), float3(0.2, 1.0, 0.2),
                                 float3(0.2, 0.4, 1.0), float3(1.0, 0.8, 0.2) };
      return colors[value.region];
    }
  }
  return 0.0;
}

// Sun or moon: four cascades share one atlas, one quadrant each. native_uv
// picks the starting cascade.
PcssResult FilterSunShadow(Texture2D<float4> shadow_map, SamplerComparisonState comparison,
                           SamplerState gather_sampler, float3 projected, float3 projected_dx, float3 projected_dy,
                           float2 native_uv,
                           PcssProjection projection, float4x4 cascades, float2 noise) {
  PcssResult result = (PcssResult)0;
  result.region = min(uint(native_uv.x * 2.0), 1u) + 2u * min(uint(native_uv.y * 2.0), 1u);

  uint width, height;
  shadow_map.GetDimensions(width, height);
  float2 size = float2(width, height);
  float2 texel = rcp(size);
  float2 base_scale = projection.uv_scale;
  float depth_scale = projection.depth_scale;
  float max_radius = PCSS_MAX_RADIUS;
  if (width < 4u || height < 4u || min(base_scale.x, base_scale.y) <= 0.0 || depth_scale <= 0.0 || CUSTOM_SHADOW_SOFTNESS <= 0.0) return result;

  float4 cascade_transform = float4(0.0, 0.0, 0.0, 1.0);
  float3 clip = projected;
  float2 uv_scale = base_scale;
  float2 slack = 0.0;
  // Use the next cascade only when the bounded search would leave this tile.
  [loop]
  for (uint cascade = result.region; cascade < 4u; ++cascade) {
    cascade_transform = cascade == 0u ? float4(0.0, 0.0, 0.0, 1.0) : cascades[cascade - 1u];
    clip = projected * cascade_transform.w + cascade_transform.xyz;
    uv_scale = base_scale * abs(cascade_transform.w);
    slack = 0.25 - abs(clip.xy) * 0.25 - texel;
    result.region = cascade;
    if (all(slack >= max_radius * uv_scale)) break;
  }

  float receiver_depth = (1.0 + clip.z) * cascades._m30;
  float depth_per_unit = depth_scale * abs(cascade_transform.w);
  if (any(slack < 0.0) || receiver_depth < 0.0 || receiver_depth > 1.0 || depth_per_unit <= 0.0) return result;
  max_radius = min(max_radius, min(slack.x / uv_scale.x, slack.y / uv_scale.y));
  float2 tile = float2(result.region & 1u, result.region >> 1u) * 0.5;
  float2 uv = tile + 0.25 + clip.xy * float2(0.25, -0.25) + 0.5 * texel;
  float2 tile_min = tile + 0.5 * texel;
  float2 tile_max = tile + 0.5 - 0.5 * texel;

  // Project screen derivatives through this one cascade. Differentiating the
  // selected atlas UV would mistake cascade jumps for a steep receiver.
  float3 dx = projected_dx * cascade_transform.w;
  float3 dy = projected_dy * cascade_transform.w;
  float2 uv_dx = dx.xy * float2(0.25, -0.25);
  float2 uv_dy = dy.xy * float2(0.25, -0.25);
  float2 depth_gradient = PcssDepthGradient(uv_dx, uv_dy, dx.z * cascades._m30, dy.z * cascades._m30);
  float bias = PcssReceiverBias(depth_gradient, texel);
  float2 rotation;
  sincos(noise.x * 6.28318530718, rotation.y, rotation.x);
  float radial_jitter = clamp(noise.y, 0.001, 0.999);
  const uint blocker_samples = PCSS_SUN_BLOCKER_SAMPLES;
  const uint filter_samples = PCSS_FILTER_SAMPLES;
  float gap_sum = 0.0;
  float closest_blocker_gap = 1.0;
  uint blockers = 0u;
  result.valid = true;
  // The last gather covers the pixel's own texels, the rest the disk (min keeps
  // the unused disk lookup in bounds; fxc evaluates both sides). Reverse depth
  // grows toward the light. Only texels closer than the biased receiver plane
  // at their centers count as blockers; measure their gap from the receiver.
  [loop]
  for (uint sample_index = 0u; sample_index <= blocker_samples; ++sample_index) {
    float2 offset = sample_index < blocker_samples
                        ? PcssDisk(min(sample_index, blocker_samples - 1u), blocker_samples, rotation, radial_jitter) * max_radius * uv_scale
                        : 0.0;
    float2 corner = PcssGatherCorner(clamp(uv + offset, tile_min + 0.5 * texel, tile_max - 0.5 * texel), size);
    float4 reference = receiver_depth + bias
                       + depth_gradient.x * (corner.x - uv.x + PCSS_GATHER_U * texel.x)
                       + depth_gradient.y * (corner.y - uv.y + PCSS_GATHER_V * texel.y);
    float4 depth = shadow_map.GatherRed(gather_sampler, corner);
    // Slope correction identifies self-shadowing; it must not move the actual
    // receiver when measuring how far away a blocker is.
    float4 depth_gap = depth - receiver_depth;
    float4 blocker = float4(depth > reference) * float4(depth_gap > 0.0);
    gap_sum += dot(blocker, depth_gap);
    float4 gaps = blocker * depth_gap + (1.0 - blocker);
    closest_blocker_gap = min(closest_blocker_gap, min(min(gaps.x, gaps.y), min(gaps.z, gaps.w)));
    blockers += uint(dot(blocker, 1.0));
  }
  // The native taps read a wider footprint than the pixel's own gather, and a
  // finer cascade when the search moved, so keep them on a miss.
  result.outcome = PCSS_OUTCOME_NO_BLOCKER;
  if (blockers == 0u) return result;
  result.blocker_gap = gap_sum / (float(blockers) * depth_per_unit);
  result.radius = min(max_radius, result.blocker_gap * tan(CUSTOM_SHADOW_SOFTNESS * SHADOW_DIRECTIONAL_ANGULAR_RADIUS));
  float2 uv_radius = result.radius * uv_scale;
  result.outcome = PCSS_OUTCOME_SUBTEXEL;
  if (max(uv_radius.x / texel.x, uv_radius.y / texel.y) <= PCSS_MINIMUM_TEXELS) return result;
  // A local plane is unreliable if extending it across the filter reaches a
  // blocker. Retain native filtering instead of erasing that shadow with bias.
  result.outcome = PCSS_OUTCOME_PLANE;
  if (dot(abs(depth_gradient), uv_radius) + bias >= closest_blocker_gap) return result;
  // Every searched texel blocks, and the filter disk lies inside the search.
  result.filtered = true;
  result.outcome = PCSS_OUTCOME_UMBRA;
  if (blockers == 4u * (blocker_samples + 1u)) return result;

  result.outcome = PCSS_OUTCOME_FILTERED;
  float occlusion = 0.0;
  // Sample the estimated source footprint with hardware depth comparisons.
  // Convert native occlusion to visibility; the caller keeps native masks/fades.
  [loop]
  for (uint filter_index = 0u; filter_index < filter_samples; ++filter_index) {
    float2 offset = PcssDisk(filter_index, filter_samples, rotation, radial_jitter) * uv_radius;
    float2 sample_uv = clamp(uv + offset, tile_min, tile_max);
    float reference = receiver_depth + dot(depth_gradient, sample_uv - uv) + bias;
    occlusion += shadow_map.SampleCmpLevelZero(comparison, sample_uv, reference).x;
  }
  result.visibility = sqrt(saturate(1.0 - occlusion / float(filter_samples)));
  return result;
}

PcssResult FilterSpotShadow(Texture2D<float4> shadow_map, SamplerComparisonState comparison,
                            SamplerState gather_sampler, float4 projected, float4 projected_dx, float4 projected_dy,
                            PcssProjection projection, float2 noise) {
  PcssResult result = (PcssResult)0;
  uint width, height;
  shadow_map.GetDimensions(width, height);
  float w_scale = projection.depth_scale;
  float a = projection.depth_a;
  float b = projection.depth_b;
  if (width < 2u || height < 2u || projected.w <= 0.0 || w_scale <= 0.0 || b <= 0.0) return result;
  float3 coordinate = projected.xyz / projected.w;
  if (any(coordinate.xy < 0.0) || any(coordinate.xy > 1.0) || coordinate.z < 0.0 || coordinate.z > 1.0) return result;
  float receiver_distance = projected.w / w_scale;
  float2 focal = projection.uv_scale;
  float2 size = float2(width, height);
  float2 texel = rcp(size);
  float3 dx = (projected_dx.xyz - coordinate * projected_dx.w) / projected.w;
  float3 dy = (projected_dy.xyz - coordinate * projected_dy.w) / projected.w;
  float2 gradient = PcssDepthGradient(dx.xy, dy.xy, dx.z, dy.z);
  float bias = PcssReceiverBias(gradient, texel);
  float2 rotation;
  sincos(noise.x * 6.28318530718, rotation.y, rotation.x);
  float radial_jitter = clamp(noise.y, 0.001, 0.999);
  const float max_radius = PCSS_MAX_RADIUS;
  float light_radius = SHADOW_LOCAL_SOURCE_RADIUS * max(CUSTOM_SHADOW_SOFTNESS, 0.0);
  const uint blocker_samples = PCSS_LOCAL_BLOCKER_SAMPLES;
  const uint filter_samples = PCSS_FILTER_SAMPLES;
  float2 uv_per_unit = focal / receiver_distance;
  float blocker_sum = 0.0;
  float closest_blocker_gap = 1.0;
  uint blockers = 0u;
  result.valid = true;
  if (light_radius == 0.0) return result;
  // As in the sun search, the last gather covers the pixel's own texels.
  // Convert each blocking depth through z = a + b/w before averaging distance;
  // averaging nonlinear depth first would produce a different penumbra size.
  [loop]
  for (uint blocker_index = 0u; blocker_index <= blocker_samples; ++blocker_index) {
    float2 offset = blocker_index < blocker_samples
                        ? PcssDisk(min(blocker_index, blocker_samples - 1u), blocker_samples, rotation, radial_jitter) * max_radius * uv_per_unit
                        : 0.0;
    float2 corner = PcssGatherCorner(clamp(coordinate.xy + offset, texel, 1.0 - texel), size);
    float4 reference = coordinate.z + bias
                       + gradient.x * (corner.x - coordinate.x + PCSS_GATHER_U * texel.x)
                       + gradient.y * (corner.y - coordinate.y + PCSS_GATHER_V * texel.y);
    float4 depth = shadow_map.GatherRed(gather_sampler, corner);
    float4 depth_gap = depth - coordinate.z;
    float4 blocker = float4(depth > reference) * float4(depth > a) * float4(depth_gap > 0.0);
    blocker_sum += dot(blocker, b / (max(depth - a, 1e-7) * w_scale));
    float4 gaps = blocker * depth_gap + (1.0 - blocker);
    closest_blocker_gap = min(closest_blocker_gap, min(min(gaps.x, gaps.y), min(gaps.z, gaps.w)));
    blockers += uint(dot(blocker, 1.0));
  }
  result.outcome = PCSS_OUTCOME_NO_BLOCKER;
  if (blockers == 0u) return result;
  float blocker_distance = blocker_sum / float(blockers);
  result.blocker_gap = max(receiver_distance - blocker_distance, 0.0);
  // A finite source projects a wider edge as the receiver moves away from its
  // blocker. Keep the search bound separate from the calculated filter radius.
  result.radius = min(max_radius, light_radius * result.blocker_gap / max(blocker_distance, 1e-6));
  float2 uv_radius = result.radius * uv_per_unit;
  result.outcome = PCSS_OUTCOME_SUBTEXEL;
  if (max(uv_radius.x / texel.x, uv_radius.y / texel.y) <= PCSS_MINIMUM_TEXELS) return result;
  result.outcome = PCSS_OUTCOME_PLANE;
  if (dot(abs(gradient), uv_radius) + bias >= closest_blocker_gap) return result;
  result.filtered = true;
  result.outcome = PCSS_OUTCOME_UMBRA;
  if (blockers == 4u * (blocker_samples + 1u)) return result;

  result.outcome = PCSS_OUTCOME_FILTERED;
  float occlusion = 0.0;
  [loop]
  for (uint filter_index = 0u; filter_index < filter_samples; ++filter_index) {
    float2 uv = clamp(coordinate.xy + PcssDisk(filter_index, filter_samples, rotation, radial_jitter) * uv_radius,
                      0.5 * texel, 1.0 - 0.5 * texel);
    float reference = coordinate.z + dot(gradient, uv - coordinate.xy) + bias;
    occlusion += shadow_map.SampleCmpLevelZero(comparison, uv, reference).x;
  }
  result.visibility = sqrt(saturate(1.0 - occlusion / float(filter_samples)));
  return result;
}

// Match the native hemisphere shrink and half-texel offset. Projecting each
// light-space sample selects the correct half even when it crosses the equator.
float2 ProjectPointShadow(float3 ray, float2 size) {
  float hemisphere = ray.z > 0.0 ? 1.0 : -1.0;
  float2 disk = ray.xy / (length(ray) + abs(ray.z));
  float2 shrink = 1.0 - float2(4.0, 2.0) / size;
  return float2(0.5 + 0.25 * (disk.x * shrink.x + hemisphere),
                0.5 - 0.5 * disk.y * shrink.y)
         - 0.5 / size;
}

float3 UnprojectPointShadow(float2 uv, float2 size) {
  float hemisphere = uv.x + 0.5 / size.x < 0.5 ? -1.0 : 1.0;
  float2 disk = (uv + 0.5 / size - float2(0.5 + 0.25 * hemisphere, 0.5))
                / (float2(0.25, -0.5) * (1.0 - float2(4.0, 2.0) / size));
  float radius_squared = dot(disk, disk);
  return float3(2.0 * disk, hemisphere * (1.0 - radius_squared)) / (1.0 + radius_squared);
}

PcssResult FilterPointShadow(Texture2D<float4> shadow_map, SamplerComparisonState comparison,
                             SamplerState gather_sampler, float3 position, float3 position_dx, float3 position_dy,
                             float inverse_range, float2 noise) {
  PcssResult result = (PcssResult)0;
  result.region = position.z > 0.0 ? 1u : 0u;
  uint width, height;
  shadow_map.GetDimensions(width, height);
  float receiver_distance = length(position);
  if (width < 8u || height < 4u || inverse_range <= 0.0 || receiver_distance <= 1e-6) return result;
  float2 size = float2(width, height);
  float2 texel = rcp(size);
  float3 direction = position / receiver_distance;
  float3 tangent = normalize(abs(direction.z) < 0.99 ? cross(direction, float3(0.0, 0.0, 1.0))
                                                     : cross(direction, float3(0.0, 1.0, 0.0)));
  float3 bitangent = cross(direction, tangent);
  // The receiver's local plane supplies the expected radial distance along
  // each sampled direction, including directions crossing the hemisphere seam.
  float3 plane_normal = cross(position_dx, position_dy);
  float plane_distance = dot(plane_normal, position);
  if (abs(plane_distance) <= 1e-20) return result;
  float denominator = receiver_distance + abs(position.z);
  float2 disk = position.xy / denominator;
  float hemisphere = position.z > 0.0 ? 1.0 : -1.0;
  float radius_dx = dot(direction, position_dx);
  float radius_dy = dot(direction, position_dy);
  float2 uv_scale = float2(0.25, -0.5) * (1.0 - float2(4.0, 2.0) / size);
  float2 uv_dx = uv_scale * (position_dx.xy - disk * (radius_dx + hemisphere * position_dx.z)) / denominator;
  float2 uv_dy = uv_scale * (position_dy.xy - disk * (radius_dy + hemisphere * position_dy.z)) / denominator;
  float2 gradient = PcssDepthGradient(uv_dx, uv_dy, -radius_dx * inverse_range, -radius_dy * inverse_range);
  float bias = PcssReceiverBias(gradient, texel);
  float2 rotation;
  sincos(noise.x * 6.28318530718, rotation.y, rotation.x);
  float radial_jitter = clamp(noise.y, 0.001, 0.999);
  const float max_radius = PCSS_MAX_RADIUS;
  float light_radius = SHADOW_LOCAL_SOURCE_RADIUS * max(CUSTOM_SHADOW_SOFTNESS, 0.0);
  const uint blocker_samples = PCSS_LOCAL_BLOCKER_SAMPLES;
  const uint filter_samples = PCSS_FILTER_SAMPLES;
  const float receiver_depth = 1.0 - receiver_distance * inverse_range;
  float blocker_sum = 0.0;
  float closest_blocker_gap = 1.0;
  uint blockers = 0u;
  result.valid = true;
  if (light_radius == 0.0) return result;
  // Rotate the tangent frame once rather than each disk point in both loops.
  float3 rotated_tangent = tangent * rotation.x + bitangent * rotation.y;
  bitangent = bitangent * rotation.x - tangent * rotation.y;
  tangent = rotated_tangent;
  // Bound the angular footprint before projecting it. This also avoids a
  // search spanning most of the sphere when a receiver is inside the light.
  float search_spread = min(max_radius / receiver_distance, 0.5);
  // As in the sun search, the last gather covers the pixel's own texels. Each
  // texel is tested along its own direction. Each hemisphere's last column and
  // the last row lie outside its disk; the native taps never read them.
  float half_corner_limit = 0.5 - 2.0 * texel.x;
  [loop]
  for (uint blocker_index = 0u; blocker_index <= blocker_samples; ++blocker_index) {
    float2 offset = blocker_index < blocker_samples
                        ? PcssDisk(min(blocker_index, blocker_samples - 1u), blocker_samples, float2(1.0, 0.0), radial_jitter) * search_spread
                        : 0.0;
    float3 ray = direction + tangent * offset.x + bitangent * offset.y;
    float2 projected_uv = ProjectPointShadow(ray, size);
    float half_start = projected_uv.x < 0.5 ? 0.0 : 0.5;
    float2 corner = clamp(PcssGatherCorner(projected_uv, size), float2(half_start + texel.x, texel.y),
                          float2(half_start + half_corner_limit, 1.0 - 2.0 * texel.y));
    float4 depth = shadow_map.GatherRed(gather_sampler, corner);
    [unroll]
    for (uint texel_index = 0u; texel_index < 4u; ++texel_index) {
      float3 sample_direction = UnprojectPointShadow(
          corner + float2(PCSS_GATHER_U[texel_index], PCSS_GATHER_V[texel_index]) * texel, size);
      float plane_dot = dot(plane_normal, sample_direction);
      if (abs(plane_dot) <= 1e-20) continue;
      float sample_distance = plane_distance / plane_dot;
      if (sample_distance <= 0.0) continue;
      const float depth_gap = depth[texel_index] - receiver_depth;
      if (depth[texel_index] > 1.0 - sample_distance * inverse_range + bias && depth_gap > 0.0) {
        blocker_sum += (1.0 - depth[texel_index]) / inverse_range;
        closest_blocker_gap = min(closest_blocker_gap, depth_gap);
        ++blockers;
      }
    }
  }
  result.outcome = PCSS_OUTCOME_NO_BLOCKER;
  if (blockers == 0u) return result;
  float blocker_distance = blocker_sum / float(blockers);
  result.blocker_gap = max(receiver_distance - blocker_distance, 0.0);
  result.radius = min(max_radius, light_radius * result.blocker_gap / max(blocker_distance, 1e-6));
  float filter_spread = min(result.radius / receiver_distance, search_spread);
  // The native four taps cover smaller footprints more reliably.
  result.outcome = PCSS_OUTCOME_SUBTEXEL;
  if (filter_spread * min(float(width) * 0.25, float(height) * 0.5) <= PCSS_MINIMUM_TEXELS) return result;
  result.outcome = PCSS_OUTCOME_PLANE;
  if (dot(abs(gradient), filter_spread * float2(0.25, 0.5)) + bias >= closest_blocker_gap) return result;
  // Only a search whose every texel faced the receiver plane can be an umbra.
  result.outcome = PCSS_OUTCOME_UMBRA;
  if (blockers == 4u * (blocker_samples + 1u)) {
    result.filtered = true;
    return result;
  }
  float occlusion = 0.0;
  uint samples = 0u;
  // Ignore rays that cannot intersect the receiver plane. Average only valid
  // comparisons; if none remain, the caller retains native filtering.
  [loop]
  for (uint filter_index = 0u; filter_index < filter_samples; ++filter_index) {
    float2 offset = PcssDisk(filter_index, filter_samples, float2(1.0, 0.0), radial_jitter) * filter_spread;
    float3 ray = direction + tangent * offset.x + bitangent * offset.y;
    float plane_dot = dot(plane_normal, ray);
    if (abs(plane_dot) <= 1e-20) continue;
    float sample_distance = plane_distance * length(ray) / plane_dot;
    if (sample_distance <= 0.0) continue;
    float2 uv = clamp(ProjectPointShadow(ray, size), 0.5 * texel, 1.0 - 0.5 * texel);
    occlusion += shadow_map.SampleCmpLevelZero(comparison, uv, 1.0 - sample_distance * inverse_range + bias).x;
    ++samples;
  }
  result.outcome = PCSS_OUTCOME_NATIVE;
  if (samples > 0u) {
    result.visibility = sqrt(saturate(1.0 - occlusion / float(samples)));
    result.filtered = true;
    result.outcome = PCSS_OUTCOME_FILTERED;
  }
  return result;
}

#endif  // SRC_GAMES_MGSV_LIGHTING_SHADOWS_PCSS_HLSLI_
