// SPDX-License-Identifier: MIT
// Builds one level of the ocean's confidence-weighted prefiltered HDR
// reflection pyramid (ocean.hpp, ocean.hlsli) from the pre-reflection scene
// copy and reverse-Z depth:
// - Level 0 (input_mip unbound): decodes extended sRGB to linear HDR, rejects
//   sky and near-camera railing pixels so they never contaminate platform
//   reflections, and unfogs valid geometry using the volumetric fog texture.
// - Levels 1..5 (input_mip bound): confidence-weighted 2x2 downsample (with
//   odd-size trailing texel) preserving edge alpha without sky bleeding.
#include "../atmosphere/fog/fog_read.hlsli"
#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"

Texture2D<float4> scene_copy : register(t0);
Texture2D<float> scene_depth : register(t1);
Texture2D<float4> fog_volume : register(t2);
Texture2D<float4> input_mip : register(t3);
RWTexture2D<float4> output_mip : register(u0);

static const float MAX_REFLECTION_RADIANCE = 65000.0;
static const float MIN_FOG_TRANSMITTANCE = 0.05;
static const float NEAR_RAILING_FADE_START_Z = 8.0;
static const float NEAR_RAILING_FADE_END_Z = 15.0;
static const float NEAR_RAILING_HEIGHT_START = 2.0;
static const float NEAR_RAILING_HEIGHT_END = 4.5;

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint out_width, out_height;
  output_mip.GetDimensions(out_width, out_height);
  if (any(id.xy >= uint2(out_width, out_height))) return;

  uint in_mip_width, in_mip_height;
  input_mip.GetDimensions(in_mip_width, in_mip_height);
  const bool from_scene = (in_mip_width == 0u);

  if (from_scene) {
    uint2 source_size;
    scene_depth.GetDimensions(source_size.x, source_size.y);
    uint2 copy_size;
    scene_copy.GetDimensions(copy_size.x, copy_size.y);
    uint fog_width, fog_height;
    fog_volume.GetDimensions(fog_width, fog_height);
    const uint2 limit = min(source_size, copy_size);
    const uint2 first = id.xy * 2u;
    const uint2 last = min(first + 2u + uint2(id.x + 1u == out_width, id.y + 1u == out_height), limit);
    const float sea_y = g_psMaterial.m_materials[0].z;

    float3 weighted_rgb = 0.0;
    float weight_sum = 0.0;
    float sample_count = 0.0;
    for (uint y = first.y; y < last.y; ++y) {
      for (uint x = first.x; x < last.x; ++x) {
        sample_count += 1.0;
        const float raw_depth = scene_depth.Load(int3(x, y, 0));
        if (!(raw_depth > 0.0)) continue;
        const float view_z = ReconstructViewZ(raw_depth, g_psScene.m_projectionParam);
        if (!(view_z > 0.0) || !isfinite(view_z)) continue;
        const float2 clip = ScreenToClipCoordinate(float2(x, y)) - g_psScene.m_cameraCenterOffset.xy;
        const float3 view_pos = ReconstructViewPos2(clip, raw_depth, g_psScene.m_projectionParam);
        const float world_y = g_psScene.m_eyepos.y + dot(g_psScene.m_view[1].xyz, view_pos);
        // Smoothly feather out near-camera railings and deck edges above the
        // sea so they neither pop in/out nor cast dark bars across reflections.
        const float near_railing_mask = smoothstep(NEAR_RAILING_FADE_START_Z, NEAR_RAILING_FADE_END_Z, view_z);
        const float low_waterline_mask = 1.0 - smoothstep(NEAR_RAILING_HEIGHT_START, NEAR_RAILING_HEIGHT_END, world_y - sea_y);
        const float sample_weight = max(near_railing_mask, low_waterline_mask);
        if (sample_weight <= 1e-4) continue;

        const float3 encoded = max(scene_copy.Load(int3(x, y, 0)).rgb, 0.0);
        float3 radiance = renodx::color::srgb::Decode(encoded);
        if (fog_width > 0u) {
          const float4 hit_fog = ReadVolumetricFog(fog_volume, g_samplerLinear_Clamp, ScreenToClipCoordinate(float2(x, y)), view_z, g_psScene.m_fogParam[1].xy, true);
          radiance = max(radiance - hit_fog.rgb, 0.0) / max(hit_fog.a, MIN_FOG_TRANSMITTANCE);
        }
        if (all(isfinite(radiance))) {
          weighted_rgb += min(radiance, MAX_REFLECTION_RADIANCE) * sample_weight;
          weight_sum += sample_weight;
        }
      }
    }
    const float alpha = (sample_count > 0.0) ? (weight_sum / sample_count) : 0.0;
    output_mip[id.xy] = (weight_sum > 0.0) ? float4(weighted_rgb / weight_sum, alpha) : 0.0;
    return;
  }

  const uint2 first = id.xy * 2u;
  const uint2 last = min(first + 2u + uint2(id.x + 1u == out_width, id.y + 1u == out_height), uint2(in_mip_width, in_mip_height));
  float3 weighted_rgb = 0.0;
  float weight_sum = 0.0;
  float sample_count = 0.0;
  for (uint y = first.y; y < last.y; ++y) {
    for (uint x = first.x; x < last.x; ++x) {
      const float4 tap = input_mip.Load(int3(x, y, 0));
      sample_count += 1.0;
      if (tap.a > 0.0 && all(isfinite(tap))) {
        weighted_rgb += tap.rgb * tap.a;
        weight_sum += tap.a;
      }
    }
  }
  const float alpha = (sample_count > 0.0) ? (weight_sum / sample_count) : 0.0;
  output_mip[id.xy] = (weight_sum > 1e-5) ? float4(min(weighted_rgb / weight_sum, MAX_REFLECTION_RADIANCE), alpha) : 0.0;
}
