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

// How long a drop covers a point of its streak, as a share of a 60th of a second: one of 2 mm,
// about the median in heavy rain, falls at 6.5 m/s (Gunn and Kinzer, 1949).
static const float DROP_COVER = 0.002 / 6.5 * 60.0;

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
    // sky and all three lamps so lamps 0-1 are not counted twice and night rain
    // drops the vanilla diffuse = 1.0 floor.
    particle.rgb = particle.rgb * min(spark_specular, 1.0) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
    // A drop bends light from the half of the world behind it to the eye.
    float3 drop_light = ReadSky(eye_direction, renodx::math::PI);
    [unroll]
    for (int lamp = 0; lamp < 3; ++lamp) {
      const float3 to_lamp = normalize(g_psLight.m_lightParams[2 + 2 * lamp].xyz - world_position);
      drop_light += GetPointLight(lamp, world_position, 0.01) * GetDropScatter(dot(eye_direction, to_lamp));
    }
    particle.rgb += drop_light * (DROP_COVER * particle.a);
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

  return DrawParticle(particle, input.position.xy - 0.5, input.view_position.z, false, false, false, true, LINEAR_LIGHT_NONE);
}
