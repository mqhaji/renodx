// SPDX-License-Identifier: MIT

// The streaks of raindrops near the camera (Primitive_TppFxRain.shdr, ENABLE_FXRAIN_BOOST).
// They add to the scene. The game lights them with a gray cube map, the same in every place and
// weather, and doubles that near a lamp. Mod edit: with Global Illumination and Sky on
// Enhanced, they show the sky environment map and the lamps' light instead.

#include "../../atmosphere/rain_cover.hlsli"
#include "../../atmosphere/sky/sky_light.hlsli"
#include "./particle.hlsli"

Texture2D<float4> inNormalTexture : register(t1);
SamplerState inNormalTextureSampler : register(s1);
TextureCube<float4> inReflectionTexture : register(t3);
Texture2D<float4> inInterruptTexture : register(t4);  // The rain cover map.
// Gathered local spotlights and point lights in view space (lighting/shadows/batch.hpp).
Buffer<float4> rain_local_lights : register(t20);
// Non-empty 1x1 marker bound when outputting exposed sRGB-encoded additive rain into rain_layer, matching DrawParticle.
Texture2D<float> rain_linear_marker : register(t21);
// Fog volume's binned local lights and copied spot-shadow atlas/records (atmosphere/fog/volume.hpp).
Texture2D<uint2> rain_light_bins : register(t22);
Buffer<float4> rain_spot_shadow_records : register(t23);
Texture2D<float> rain_spot_shadows : register(t24);

// How long a drop covers a point of its streak, as a share of a 60th of a second: one of 2 mm,
// about the median in heavy rain, falls at 6.5 m/s (Gunn and Kinzer, 1949).
static const float DROP_COVER = 0.002 / 6.5 * 60.0;
static const uint RAIN_LIGHT_VECTORS = 21u;
static const uint RAIN_BIN_LIGHTS = 12u;
static const uint RAIN_BIN_END = 0xFFFFFFFFu;
static const uint RAIN_SPOT_SHADOW_VECTORS = 5u;

float3 EvalRainLocalLight(uint light_index, uint shadow_tile, float3 view_pos, float3 view_dir) {
  const uint base = 1u + light_index * RAIN_LIGHT_VECTORS;
  const float3 lpos = rain_local_lights.Load(base + 3u).xyz;
  const float3 to_light = lpos - view_pos;
  const float dist2 = dot(to_light, to_light);
  if (dist2 > 1600.0) return 0.0;
  const uint kind = asuint(rain_local_lights.Load(base + 11u).x);
  const bool spot = (kind & 1u) != 0u;
  const float4 limits = rain_local_lights.Load(base + 16u);
  const float4 falloff = rain_local_lights.Load(base + 6u);
  const float raw_dist = sqrt(max(dist2, 1.0e-6));
  const float3 ldir = to_light / raw_dist;
  float dist = max(raw_dist, max(limits.x, 0.05));
  if (!spot) {
    dist = max(dist + falloff.x, 0.05);
  }
  const float d2 = dist * dist;
  float att = 0.0;
  if (kind >= 3u) {
    float p = d2 * d2;
    p *= p;
    p = min(p * p, 3.402823466e+38);
    att = max(0.0, (1.0 / d2) * (1.0 - falloff.z * p));
  } else {
    att = max(0.0, 1.0 / d2 - falloff.w * d2);
  }
  if (spot && limits.w > 0.0) {
    att = min(att, limits.w);
  }
  if (att <= 0.0) return 0.0;
  const float4 box_center = rain_local_lights.Load(base + 20u);
  if (box_center.w > 0.0) {
    const float3 offset = view_pos - box_center.xyz;
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis) {
      const float4 axis_half = rain_local_lights.Load(base + 17u + axis);
      if (abs(dot(axis_half.xyz, offset)) > axis_half.w) return 0.0;
    }
  }
  if (spot) {
    const float3 spot_dir = rain_local_lights.Load(base + 5u).xyz;
    const float3 cone = rain_local_lights.Load(base + 7u).xyz;
    att *= pow(saturate((dot(spot_dir, -ldir) - cone.x) * cone.y), cone.z);
    if (att <= 0.0) return 0.0;
    if (shadow_tile != 0u) {
      const uint record = (shadow_tile - 1u) * RAIN_SPOT_SHADOW_VECTORS;
      const float4 point_position = float4(view_pos, 1.0);
      const float4 projected = float4(
          dot(point_position, rain_spot_shadow_records.Load(record + 1u)),
          dot(point_position, rain_spot_shadow_records.Load(record + 2u)),
          dot(point_position, rain_spot_shadow_records.Load(record + 3u)),
          dot(point_position, rain_spot_shadow_records.Load(record + 4u)));
      const float2 map_fraction = projected.xy / projected.w;
      if (projected.w > 0.0 && all(map_fraction > 0.0) && all(map_fraction < 1.0)) {
        const float reference = projected.z / projected.w;
        const float2 tile_origin = float2((shadow_tile - 1u) & 3u, (shadow_tile - 1u) >> 2u);
        att *= dot(step(rain_spot_shadows.GatherRed(g_samplerLinear_Clamp, (tile_origin + map_fraction) * 0.25),
                        reference + max(reference * 0.002, 2.0e-6)),
                   0.25);
        if (att <= 0.0) return 0.0;
      }
    }
  }
  const float3 lcolor = rain_local_lights.Load(base + 4u).xyz * (rain_local_lights.Load(base + 8u).y * g_psScene.m_exposure.z);
  return lcolor * (att * GetDropScatter(dot(view_dir, ldir)));
}

struct RaindropInput {
  float4 position : SV_Position;
  float2 base_uv : TEXCOORD0;
  float4 view_position : TEXCOORD1;
  float4 world_position : TEXCOORD2;
  float4 color : TEXCOORD3;
  float3 tangent_to_world[3] : TEXCOORD4;
};

// NReverseNormal, NLightCalculateTppLiquid: a light's diffuse (x) and specular (y) factors on
// whichever side of the drop faces it.
float2 GetRaindropLightFactors(float3 normal, float3 light_direction, float3 eye_direction, float specular_power) {
  const float3 facing_normal = normal * clamp(dot(normal, light_direction) * 100000.0, -1.0, 1.0);
  const float LN = saturate(dot(light_direction, facing_normal));
  const float HN = saturate(dot(normalize(light_direction - eye_direction), facing_normal));
  const float4 factors = lit(LN, HN, specular_power);
  return float2(factors.y, factors.y * factors.z);
}

ParticleOutput main(RaindropInput input) {
  const float2 pixel = input.position.xy - 0.5;
  const float3 world_position = input.world_position.xyz;
  const float3 eye_direction = normalize(world_position - g_psScene.m_eyepos.xyz);

  // NCalcPrimitiveAlbedo3
  const float3 local_normal = DecodeNormalTexture(inNormalTexture.Sample(inNormalTextureSampler, input.base_uv));
  const float3 normal = normalize(input.tangent_to_world[0] * local_normal.x + input.tangent_to_world[1] * local_normal.y + input.tangent_to_world[2] * local_normal.z);
  float4 particle = inTexture.Sample(inTextureSampler, input.base_uv);
  particle.rgb = GammaDecode(particle.rgb);
  particle *= input.color;

  // Mod edit.
  const bool shows_sky = CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING && sky_level.Load(int3(0, 0, 0)).a > 0.5;
  // The lamps, and an electric spark at the camera (NGetSparkLightParam).
  const float4 params = g_psMaterial.m_materials[0];  // x: diffuse scale. y: specular power. z: specular scale.
  const float4 spark = g_psMaterial.m_materials[5];   // xyz: position. w: range.
  const float3 to_spark = spark.xyz - world_position;
  const float3 spark_light = g_psMaterial.m_materials[6].xyz * g_psMaterial.m_materials[6].w * saturate(1.0 - dot(to_spark, to_spark) / (spark.w * spark.w));
  const float3 spark_specular = spark_light * GetRaindropLightFactors(normal, normalize(world_position + eye_direction), eye_direction, params.y).y * params.z;
  if (shows_sky) {
    // Keep only the camera spark on the base sprite; drop_light supplies the
    // sky and local lights so lamps are not counted twice and night rain drops
    // the vanilla diffuse = 1.0 floor.
    particle.rgb = particle.rgb * min(spark_specular, 1.0) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    // A drop bends light from the half of the world behind it and overhead
    // skylight (wide-angle refraction, Garg & Nayar 2006) to the eye.
    float3 drop_light = 0.5 * ReadSky(eye_direction, renodx::math::PI) + 0.5 * ReadSky(float3(0.0, 1.0, 0.0), renodx::math::PI);
    uint light_buf_len = 0u;
    rain_local_lights.GetDimensions(light_buf_len);
    if (light_buf_len > 1u) {
      const float2 clip_pos = ScreenToClipCoordinate(pixel);
      const float2 unjittered_clip = clip_pos - g_psScene.m_cameraCenterOffset.xy;
      const float3 view_pos = float3(unjittered_clip * g_psScene.m_projectionParam.xy * input.view_position.z, input.view_position.z);
      const float3 view_dir = normalize(view_pos);
      uint bins_w = 0u, bins_h = 0u;
      rain_light_bins.GetDimensions(bins_w, bins_h);
      if (bins_w >= RAIN_BIN_LIGHTS && (bins_h == 16320u || bins_h == 512u)) {
        const uint2 cells = (bins_h == 16320u) ? uint2(240u, 135u) : uint2(16u, 64u);
        const uint2 bin_count = (cells + 7u) >> 3u;
        const float2 fog_tile_uv = saturate(unjittered_clip / (2.0 * float2(16.0 / 15.0, 64.0 / 63.0)) + 0.5);
        const uint2 cell = min(uint2(fog_tile_uv * float2(cells)), cells - 1u);
        const uint slice = (view_pos.z <= 1.0) ? 0u : min(uint(ceil(g_psScene.m_fogParam[1].x * log2(view_pos.z) * 128.0)), 127u);
        const uint row = ((slice >> 2u) * bin_count.y + (cell.y >> 3u)) * bin_count.x + (cell.x >> 3u);
        [loop]
        for (uint slot = 0u; slot < RAIN_BIN_LIGHTS; ++slot) {
          const uint2 binned = rain_light_bins.Load(int3(slot, row, 0));
          if (binned.x == RAIN_BIN_END) break;
          const uint index = binned.x & 0x3FFu;
          const uint shadow_tile = (binned.x >> 10u) & 0x1Fu;
          drop_light += EvalRainLocalLight(index, shadow_tile, view_pos, view_dir) * asfloat(binned.y);
        }
      } else {
        const uint light_count = min(asuint(rain_local_lights.Load(0u).x), 128u);
        [loop]
        for (uint i = 0u; i < light_count; ++i) {
          drop_light += EvalRainLocalLight(i, 0u, view_pos, view_dir);
        }
      }
    } else {
      [unroll]
      for (int lamp = 0; lamp < 3; ++lamp) {
        const float3 to_lamp = normalize(g_psLight.m_lightParams[2 + 2 * lamp].xyz - world_position);
        drop_light += GetPointLight(lamp, world_position, 0.01) * GetDropScatter(dot(eye_direction, to_lamp));
      }
    }
    particle.rgb += drop_light * DROP_COVER;
  } else {
    float3 diffuse = 1.0;
    float3 specular = spark_specular;
    float3 near_lamps = GetPointLight(2, world_position, 0.01) * CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    [unroll]
    for (int i = 0; i < 2; ++i) {
      const float3 lamp_light = GetPointLight(i, world_position, 0.01) * CUSTOM_POST_SCENE_EXPOSURE_SCALE;
      const float2 factors = GetRaindropLightFactors(normal, normalize(g_psLight.m_lightParams[2 + 2 * i].xyz - world_position), eye_direction, params.y);
      diffuse += lamp_light * factors.x;
      specular += lamp_light * factors.y * params.z;
      near_lamps += lamp_light;
    }
    // NAddThreeLights, NCalcOutputColorTppLiquid
    particle.rgb *= min(diffuse * params.x, 0.5) + min(specular, 1.0);
    near_lamps /= max(max(near_lamps.x, near_lamps.y), max(near_lamps.z, 0.001));
    particle.rgb /= CUSTOM_POST_SCENE_EXPOSURE_SCALE;

    // NCalcCubemapColor
    const float3 fresnel_shape = g_psMaterial.m_materials[1].zyx;  // x: bias. y: power. z: scale.
    const float cosine = max(dot(-eye_direction, normal), 0.0);
    const float fresnel = max(fresnel_shape.x + (1.0 - fresnel_shape.x) * pow(abs(1.0 - cosine), fresnel_shape.y), 0.0);
    const float3 mirror = reflect(eye_direction, normal);
    const float3 cube = inReflectionTexture.Sample(g_samplerLinear_Wrap, mirror).rgb;
    particle.rgb = (particle.rgb + cube * cube / CUSTOM_POST_SCENE_EXPOSURE_SCALE * fresnel * fresnel_shape.z * particle.a) * (1.0 + near_lamps);
  }

  // NCalcInterrupt
  const float open = ReadRainOpenness(inInterruptTexture, g_samplerLinear_Clamp, world_position - float3(0.0, 0.25, 0.0), g_psMaterial.m_materials[3], 0.01, -0.5 * g_psSystem.m_renderBuffer.zw);
  particle.a *= saturate(open * 10.0 - 9.0);

  uint marker_w = 0u, marker_h = 0u;
  rain_linear_marker.GetDimensions(marker_w, marker_h);
  if (marker_w > 0u && marker_h > 0u) {
    const float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psObject.m_localParam[2].zw;
    const float scene_depth = inDepthTexture.Sample(g_samplerPoint_Clamp, uv).x;
    const float scene_view_z = g_psScene.m_projectionParam.z / (scene_depth - g_psScene.m_projectionParam.w);
    const float fade = saturate((scene_view_z - input.view_position.z) * g_psObject.m_localParam[2].x);
    const float3 rain_encoded = GammaCorrection(max(particle.rgb, 0.0) * CUSTOM_POST_SCENE_EXPOSURE_SCALE);
    ParticleOutput output;
    output.color = float4(min(rain_encoded * (particle.a * fade), 65504.0), 0.0);
    output.color_sub = 0.0;
    return output;
  }

  return DrawParticle(particle, pixel, input.view_position.z, false, false, false, true, LINEAR_LIGHT_NONE);
}
