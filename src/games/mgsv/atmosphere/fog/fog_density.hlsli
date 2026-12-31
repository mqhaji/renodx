// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_FOG_DENSITY_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_FOG_DENSITY_HLSLI_

// Shared volumetric density, boundary-layer valley/sea/canopy mist, 3D noise
// advection, and sun-direction optical self-shadowing used by both the Tier A
// froxel volume (fog_visibility.cs_5_0.hlsl) and the Tier B near-field raymarch
// (fog_near_march.cs_5_0.hlsl).

#include "./fog_volume.hlsli"

// World repeat periods for banks (R) and wisps (G) inside the 128^3 RG8 volume.
static const float FOG_BANK_PERIOD = 40.0;
static const float FOG_WISP_PERIOD = 11.0;
static const float3 FOG_WIND_DIR = float3(0.94, 0.04, 0.34);
static const float2 FOG_WIND_SPEED = float2(1.4, 2.3);

// Samples ground height and valley concavity around world_pos using a 4-tap ring
// on the 256x256 terrain heightmap (on maps without terrain, ground is sea y=0).
float2 SampleTerrainGroundAndConcavity(
    Texture2D<float> terrain_heights,
    SamplerState linear_clamp,
    float3 world_pos) {
  if ((fog_flags & FOG_FLAG_TERRAIN_MAP) == 0u) {
    return float2(0.0, 0.0);
  }
  uint tw = 0u, th = 0u;
  terrain_heights.GetDimensions(tw, th);
  if (tw == 0u || th == 0u) {
    return float2(0.0, 0.0);
  }
  const float2 inv_size = 1.0 / max(terrain_object.m_localParam[1].xz, 1.0);
  const float2 half_texel = 0.5 / float2(tw, th);
  const float h_scale = terrain_object.m_localParam[1].y;
  const float h_base = terrain_object.m_localParam[2].y;
  const float2 origin = terrain_object.m_localParam[2].xz;
  const float2 uv0 = saturate((world_pos.xz - origin) * inv_size) + half_texel;
  const float g0 = terrain_heights.SampleLevel(linear_clamp, uv0, 0.0) * h_scale + h_base;
  const float ring = 160.0;
  float surround = 0.0;
  surround += terrain_heights.SampleLevel(linear_clamp, saturate((world_pos.xz + float2(ring, 0.0) - origin) * inv_size) + half_texel, 0.0);
  surround += terrain_heights.SampleLevel(linear_clamp, saturate((world_pos.xz - float2(ring, 0.0) - origin) * inv_size) + half_texel, 0.0);
  surround += terrain_heights.SampleLevel(linear_clamp, saturate((world_pos.xz + float2(0.0, ring) - origin) * inv_size) + half_texel, 0.0);
  surround += terrain_heights.SampleLevel(linear_clamp, saturate((world_pos.xz - float2(0.0, ring) - origin) * inv_size) + half_texel, 0.0);
  const float mean_surround = (surround * 0.25) * h_scale + h_base;
  const float concavity = saturate((mean_surround - g0) / 30.0);
  return float2(g0, concavity);
}

// Samples the 128^3 tileable RG8 Perlin-Worley volume with gentle vertical curl.
float2 SampleFogNoise3D(Texture3D<float2> noise_3d, SamplerState linear_wrap, float3 world_pos, float slab_len) {
  const float3 drift = FOG_WIND_DIR * fog_time;
  const float mip_b = log2(max(slab_len / (FOG_BANK_PERIOD / 32.0), 1.0));
  const float mip_w = log2(max(slab_len / (FOG_WISP_PERIOD / 32.0), 1.0));
  const float banks = noise_3d.SampleLevel(linear_wrap, (world_pos - drift * FOG_WIND_SPEED.x) / FOG_BANK_PERIOD, mip_b).x;
  const float3 curl = float3(0.0, (banks - 0.5) * 2.2, 0.0);
  const float wisps = noise_3d.SampleLevel(linear_wrap, (world_pos + curl - drift * FOG_WIND_SPEED.y) / FOG_WISP_PERIOD, mip_w).y;
  return float2(banks, wisps);
}

float MistDiurnalWeight(float3 toward_sun) {
  const float sun_elev = toward_sun.y;
  // Bell curve peaking around pre-dawn / sunrise / sunset, burning off at hot clear midday.
  const float golden = 1.0 - smoothstep(0.18, 0.52, sun_elev);
  const float night_floor = (sun_elev < -0.10) ? 0.55 : 0.0;
  const float humid_africa = (fog_location == 20u) ? 0.35 : 0.0;
  const float weather_boost = 0.65 * saturate(fog_cloudiness);
  return max(max(golden, night_floor), max(humid_africa, weather_boost));
}

// Computes the low-lying boundary-layer mist extinction (m^-1) at world_pos.
// Pools in terrain valleys/riverbeds, hugs the sea at Mother Base, and persists
// in humid Africa jungle canopy around dawn, dusk, and night.
float EvaluateMistExtinction(
    float3 world_pos,
    float2 ground_concavity,
    float2 noise_bw,
    float3 toward_sun) {
  if (fog_mist_strength <= 0.001) return 0.0;
  const float diurnal = MistDiurnalWeight(toward_sun);
  if (diurnal <= 0.0) return 0.0;

  const bool has_terrain = (fog_flags & FOG_FLAG_TERRAIN_MAP) != 0u;
  const float mist_scale_h = has_terrain ? 18.0 : 12.0;
  const float height_above = max(world_pos.y - ground_concavity.x, 0.0);
  const float height_env = exp(-height_above / mist_scale_h);
  const float basin = has_terrain ? lerp(0.45, 1.95, ground_concavity.y) : 1.0;
  const float base_sigma = has_terrain ? 0.0022 : 0.0018;
  const float mod = max(1.0 + fog_unevenness * (1.15 * (noise_bw.x - 0.5) + 0.75 * (noise_bw.y - 0.5)), 0.08);
  return fog_mist_strength * diurnal * basin * base_sigma * height_env * mod;
}

// Evaluates total unevenness weight for the global fog layer (always active on
// dense fog/sandstorms and lightly active in rain/cloudy weather).
float GlobalFogUnevenWeight() {
  const float far_range = exp2(1.0 / max(fog_scene.m_fogParam[1].x, 1.0e-4));
  const float dense_ramp = saturate(log2(6500.0 / max(far_range, 1.0)) / log2(6500.0 / 1000.0));
  return fog_unevenness * max(dense_ramp, 0.35 * saturate(fog_cloudiness));
}

// 3-tap sun-direction optical self-shadowing transmittance through dense fog,
// mist banks, and sandstorms (early-outs to 1.0 in thin clear air).
float EvaluateSelfShadow(
    Texture2D<float> terrain_heights,
    Texture3D<float2> noise_3d,
    SamplerState linear_clamp,
    SamplerState linear_wrap,
    float3 world_pos,
    float3 toward_sun,
    float sigma_here,
    float2 ground_concavity) {
  if (sigma_here < 0.0025) return 1.0;
  static const float TAP_DIST[3] = {8.0, 24.0, 56.0};
  static const float TAP_LEN[3] = {12.0, 20.0, 36.0};
  const float terrain_base = ((fog_flags & FOG_FLAG_TERRAIN_MAP) != 0u) ? terrain_object.m_localParam[2].y : 0.0;
  const float uneven = GlobalFogUnevenWeight();
  const bool mist_active = (fog_mist_strength > 0.001) && (MistDiurnalWeight(toward_sun) > 0.0);
  const bool need_noise = (uneven > 0.0) || (mist_active && fog_unevenness > 0.0);
  float tau = 0.0;
  [unroll]
  for (uint i = 0u; i < 3u; ++i) {
    const float3 sp = world_pos + toward_sun * TAP_DIST[i];
    const float2 nb = need_noise ? SampleFogNoise3D(noise_3d, linear_wrap, sp, TAP_LEN[i]) : float2(0.5, 0.5);
    const float height_haze = exp(-fog_height_falloff * max(sp.y - terrain_base, 0.0));
    const float mod = uneven > 0.0 ? max(1.0 + uneven * (1.25 * (nb.x - 0.5) + 0.70 * (nb.y - 0.5)), 0.08) : 1.0;
    const float s_haze = fog_materials[0].x * height_haze * mod;
    const float s_mist = mist_active ? EvaluateMistExtinction(sp, ground_concavity, nb, toward_sun) : 0.0;
    tau += (s_haze + s_mist) * TAP_LEN[i];
  }
  return exp(-tau * 0.65);
}

// Screen-space march toward the sun against the native reverse-Z depth buffer
// so distant ridges beyond the shadow cascades occlude volumetric shafts.
float ScreenSpaceSunVisibility(
    Texture2D<float> depth_tex,
    float3 view_pos,
    float3 toward_sun_view,
    float jitter,
    uint depth_w,
    uint depth_h) {
  if (depth_w == 0u || depth_h == 0u || toward_sun_view.z <= 0.05 || view_pos.z <= 0.5) return 1.0;

  static const uint SS_STEPS = 14u;
  const float z0 = view_pos.z;
  const float t_min = max(0.02 * z0, 4.0);
  const float t_max = max(2.0 * z0, 1600.0);
  const float step_ratio = pow(t_max / t_min, 1.0 / float(SS_STEPS));
  const float surface_tol = max(0.02 * z0, 2.0);
  const float2 inv_proj = 1.0 / fog_scene.m_projectionParam.xy;
  const float2 depth_size = float2(depth_w, depth_h);
  const int2 max_px = int2(depth_w, depth_h) - 1;

  float t = t_min * pow(step_ratio, jitter);
  float vis = 1.0;
  for (uint i = 0u; i < SS_STEPS; ++i) {
    const float3 q = view_pos + toward_sun_view * t;
    if (q.z <= 0.25) break;
    const float2 clip = q.xy * inv_proj / q.z + fog_scene.m_cameraCenterOffset.xy;
    const float2 uv = float2(clip.x * 0.5 + 0.5, 0.5 - clip.y * 0.5);
    const float off_x = max(-uv.x, uv.x - 1.0);
    if (uv.y < 0.0 || uv.y > 1.0 || off_x > 0.50) break;
    const float2 sample_uv = float2(saturate(uv.x), uv.y);
    const int2 px = clamp(int2(sample_uv * depth_size), int2(0, 0), max_px);
    const float raw_z = depth_tex.Load(int3(px, 0));
    if (raw_z > 0.0) {
      const float z_scene = fog_scene.m_projectionParam.z / max(raw_z - fog_scene.m_projectionParam.w, 1.0e-7);
      const float step_dt = t * (step_ratio - 1.0);
      const float thickness = clamp(max(0.35 * z_scene, 0.6 * step_dt), 2.0, 450.0);
      if (z_scene >= z0 - surface_tol && q.z > z_scene && q.z < z_scene + thickness) {
        const float edge_weight = (off_x > 0.0)
                                      ? (smoothstep(100.0, 220.0, z_scene) * (1.0 - smoothstep(0.28, 0.50, off_x)))
                                      : 1.0;
        const float depth_in = saturate((q.z - z_scene) / max(0.015 * z_scene, 1.5));
        vis = min(vis, 1.0 - depth_in * edge_weight);
        if (vis <= 0.01) return 0.0;
      }
    }
    t *= step_ratio;
  }
  return vis;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_FOG_DENSITY_HLSLI_
