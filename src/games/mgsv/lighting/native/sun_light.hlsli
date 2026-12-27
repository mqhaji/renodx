// The game's sun and moon light. Each variant defines what it has:
//   SUN_CASCADES            the cascade shadow maps and the game's cloud shadow
//   SUN_DISTANCE_FADE       the light fades out with distance
//   SUN_WORLD_SHADOW_MASK   past the cascades the shadow comes from a world mask
//   LIGHT_SKY_REFLECTION    the sky reflection map adds to specular light
//   SUN_NO_DIRECT           no direct light, only the sky reflection
//   SUN_CAPTURE_OUTPUTS     the sky reflection alone and the readiness reset
// Enhanced shadows filter the cascades with PCSS, add contact and terrain
// shadows, and drop the game's shadow floors.

#include "../../atmosphere/clouds/cloud_shadow.hlsli"
#include "../shadows/screen_space_shadows.hlsli"
#include "../shadows/terrain_shadows.hlsli"
#include "./light_common.hlsli"

struct PSObject {
  float4x4 m_viewWorld;
  float4x4 m_world;
  float4 m_useWeightCount;
  float4 m_localParam[4];
};

cbuffer cPSObject : register(b5) {
  PSObject g_psObject;
}

Texture2D<float> cloud_shadow_map : register(t24);

#ifdef SUN_CASCADES
Texture2D g_CloudTexture : register(t4);
Texture2D g_RandomTexture : register(t12);
#ifdef SUN_WORLD_SHADOW_MASK
Texture2D g_WorldShadowMask : register(t13);
#endif

// The smallest cascade that holds the position, index in w. Cascade blending
// dithers the borders per pixel. The game's pattern never changes, so its
// speckles would survive reconstruction; Enhanced takes noise that changes each
// frame, half a tile away from the noise PCSS reads for the same pixel.
float4 CalcCascadeShadowUVWithCascadeBlend(float4x4 shadowParams, float4 projection_pos, float2 screenTexCoord) {
  const float SHADOW_TEXTURE_UV_AREA = 1.0f - ((1.0 / g_psScene.m_shadowMapResolutions.x) * 8);
  const float SHADOW_TEXTURE_UV_AREA_RANDOM_LV0 = SHADOW_TEXTURE_UV_AREA * SHADOW_TEXTURE_UV_AREA;
  float useCascadeBlend = shadowParams[3][3];
  float SHADOW_TEXTURE_UV_AREA_RANDOM_OTH = SHADOW_TEXTURE_UV_AREA_RANDOM_LV0;
  float randomValue = 0;
  if (useCascadeBlend) {
    const float2 texCoordCenterOffset = CUSTOM_MGSV_ENHANCED_SHADOWS
                                            ? PcssNoise(screenTexCoord + 64.0)
                                            : g_RandomTexture.Sample(g_samplerLinear_Wrap, screenTexCoord * (1.0 / 32.0)).xy;
    const float INV_SHADOW_SUN_SIZE = (1.0 / g_psScene.m_shadowMapResolutions.x);
    randomValue = max(texCoordCenterOffset.x, texCoordCenterOffset.y) * 0.0025f;
    SHADOW_TEXTURE_UV_AREA_RANDOM_OTH = pow((SHADOW_TEXTURE_UV_AREA - ((max(texCoordCenterOffset.x, texCoordCenterOffset.y) * g_psScene.m_shadowMapResolutions.x / 4.0) * INV_SHADOW_SUN_SIZE)), 2);
  }
  float shadowDepth = shadowParams[3][0];
  float4 selected_uv[4];
  selected_uv[0] = float4(projection_pos.xyz, 0);
  const float4 lv1Param = shadowParams[0];
  const float4 lv2Param = shadowParams[1];
  const float4 lv3Param = shadowParams[2];
  selected_uv[1] = float4(((projection_pos.xyz * lv1Param.w) + lv1Param.xyz), 1);
  selected_uv[2] = float4(((projection_pos.xyz * lv2Param.w) + lv2Param.xyz), 2);
  selected_uv[3] = float4(((projection_pos.xyz * lv3Param.w) + lv3Param.xyz), 3);
  selected_uv[0].z = (selected_uv[0].z + 1.0f) * shadowDepth;
  selected_uv[1].z = (selected_uv[1].z + 1.0f) * shadowDepth;
  selected_uv[2].z = (selected_uv[2].z + 1.0f) * shadowDepth;
  selected_uv[3].z = (selected_uv[3].z + 1.0f) * shadowDepth;
  float2 calcAreaUV[4];
  calcAreaUV[0] = (float2)selected_uv[0] * (float2)selected_uv[0];
  calcAreaUV[1] = (float2)selected_uv[1] * (float2)selected_uv[1];
  calcAreaUV[2] = (float2)selected_uv[2] * (float2)selected_uv[2];
  float3 areaJudg1 = float3(step(calcAreaUV[0], SHADOW_TEXTURE_UV_AREA_RANDOM_LV0), step(randomValue, selected_uv[0].z));
  float3 areaJudg2 = float3(step(calcAreaUV[1], SHADOW_TEXTURE_UV_AREA_RANDOM_OTH), step(randomValue, selected_uv[1].z));
  float3 areaJudg3 = float3(step(calcAreaUV[2], SHADOW_TEXTURE_UV_AREA_RANDOM_OTH), step(randomValue, selected_uv[2].z));
  float4 mask = float4(areaJudg1.x * areaJudg1.y * areaJudg1.z, areaJudg2.x * areaJudg2.y * areaJudg2.z, areaJudg3.x * areaJudg3.y * areaJudg3.z, 1);
  float hit = 1.0 - mask.x;
  mask.y = mask.y * hit;
  hit = hit * (1.0 - mask.y);
  mask.z = mask.z * hit;
  hit = hit * (1.0 - mask.z);
  mask.w = mask.w * hit;
  float4 result = (selected_uv[0] * mask.x) + (selected_uv[1] * mask.y) + (selected_uv[2] * mask.z) + (selected_uv[3] * mask.w);
  result.z = max(0.000001, result.z);
  return result;
}

// Cascade, terrain and contact shadow, giving way to the far shadow past the
// cascades, times the game's cloud shadow. The map is skipped where the contact shadow
// hides the light, unless a debug view draws. inDetail is SunShadowDetail.
float NGetShadow(float3 inViewPosition, float2 inVPos, BendShadow inContactShadow, bool inMapDebug, float inDetail, out PcssResult outPcss,
                 out float outTerrainVisibility) {
  const float2 halfPixelSize = float2(0.5 / g_psScene.m_shadowMapResolutions.x, 0.5 / g_psScene.m_shadowMapResolutions.x);
  float4 shadow_pos = mul(float4(inViewPosition, 1.0), g_psScene.m_shadowProjection);
  shadow_pos.w = 1;
  float4 shadow_uv = CalcCascadeShadowUVWithCascadeBlend(g_psScene.m_shadowProjection2, shadow_pos, inVPos - 0.5);
  float cascade_level = shadow_uv.w;
  shadow_uv.xy = shadow_uv.xy * 0.5 + 0.5;
  shadow_uv.y = 1.0 - shadow_uv.y;
  shadow_uv.w = 1.0;
  // The four cascades are the quarters of one map.
  shadow_uv.xy = shadow_uv.xy * 0.5;
  shadow_uv.xy = min(shadow_uv.xy, 1.0 - 2.0 * halfPixelSize);
  float2 uv_offset;
  uv_offset.y = saturate(cascade_level - 1);
  uv_offset.x = cascade_level / 2.0 - uv_offset.y;
  uv_offset.y = uv_offset.y * 0.5;
  shadow_uv.xy += uv_offset.xy;
  shadow_uv.xy += halfPixelSize;

  // Outside the branches below.
  const float3 viewPositionDx = ddx(inViewPosition);
  const float3 viewPositionDy = ddy(inViewPosition);
  outPcss = (PcssResult)0;
  outPcss.visibility = 1.0;
  [branch]
  if (inContactShadow.visibility > 0.0 || inContactShadow.diagnostic || inMapDebug) {
    [branch]
    if (CUSTOM_MGSV_ENHANCED_SHADOWS && inDetail > 0.0) {
      outPcss = FilterSunShadow(g_ShadowTexture, g_samplerComparisonLess_Linear_Clmap, g_samplerPoint_Clamp, shadow_pos.xyz,
                                mul(float4(viewPositionDx, 0.0), g_psScene.m_shadowProjection).xyz,
                                mul(float4(viewPositionDy, 0.0), g_psScene.m_shadowProjection).xyz, shadow_uv.xy,
                                ReadPcssProjection(g_psScene.m_shadowProjection, g_psScene.m_shadowProjection2, true),
                                g_psScene.m_shadowProjection2, PcssNoise(inVPos));
    }
    [branch]
    if (!outPcss.filtered || inDetail < 1.0) {
      const float native = NativeShadowVisibility(g_ShadowTexture, g_samplerComparisonLess_Linear_Clmap, shadow_uv, g_psScene.m_shadowMapResolutions.xx, inVPos);
      outPcss.visibility = outPcss.filtered ? lerp(native, outPcss.visibility, inDetail) : native;
    }
  }
  float shadow = outPcss.visibility * outPcss.visibility;

  float3 maxLevelBase = inViewPosition - float3(0, 0, g_psLight.m_lightParams[8].x);
  float lengthForShadowStart = max(0, length(maxLevelBase) - g_psLight.m_lightParams[8].y);
  float inViewRange2 = saturate(lengthForShadowStart * g_psLight.m_lightParams[6].x) * step(0, maxLevelBase.z);
  inViewRange2 = inViewRange2 * inViewRange2;
  outTerrainVisibility = 1.0;
#ifdef SUN_WORLD_SHADOW_MASK
  float2 world_uv = mul(float4(inViewPosition, 1.0), g_psScene.m_view).xz * g_psLight.m_lightParams[3].zw + float2(0.5, 0.5);
  float farShadow = g_WorldShadowMask.Sample(g_samplerLinear_Wrap, world_uv).x;
#else
  const float terrain_share = TerrainShadowShare(inViewPosition);
  [branch]
  if (inViewRange2 > 0.0 || terrain_share > 0.0 || CUSTOM_TERRAIN_SHADOW_DEBUG) {
    outTerrainVisibility = TerrainSunVisibility(mul(float4(inViewPosition, 1.0), g_psScene.m_view).xyz, g_samplerLinear_Clamp);
  }
  float farShadow = outTerrainVisibility;
  shadow = min(shadow, lerp(1.0, outTerrainVisibility, terrain_share));
#endif
  // The darkest of the map, terrain and contact shadows; past the cascades the
  // contact shadow darkens the far shadow.
  shadow = lerp(min(shadow, inContactShadow.visibility), farShadow * inContactShadow.visibility, inViewRange2);
  shadow = saturate(shadow - g_psLight.m_lightParams[6].w);

  float2 cloudShadowPos;
  cloudShadowPos.x = dot(g_psObject.m_localParam[0], float4(inViewPosition, 1.0));
  cloudShadowPos.y = dot(g_psObject.m_localParam[1], float4(inViewPosition, 1.0));
  const float cloudDencityScale = g_psObject.m_localParam[3].w;
  const float cloudAmountThresold = g_psObject.m_localParam[3].z;
  return shadow * saturate(smoothstep(0.0f, cloudAmountThresold, g_CloudTexture.Sample(g_samplerLinear_Wrap, cloudShadowPos).x) * cloudDencityScale);
}
#endif

void main(
    float4 inVPos : SV_Position,
    float4 inClipSpacePosition : TEXCOORD0,
    float4 inBackBufferSamplingPosition : TEXCOORD1,
    out float4 outDiffuse : SV_Target0,
    out float4 outSpecular : SV_Target1
#ifdef SUN_CAPTURE_OUTPUTS
    ,
    out float4 outEnvironmentSpecular : SV_Target2,
    out float4 outSpecularReset : SV_Target3
#endif
) {
  float3 viewSpaceNormal;
  float materialIndex, specularMap, roughness, translucent, depth;
  NGetGeometryParam(inBackBufferSamplingPosition.xy / inBackBufferSamplingPosition.w, viewSpaceNormal, materialIndex, specularMap, roughness,
                    translucent, depth);

  float3 viewPosition, eyeDir;
  NGetViewPos(depth, inClipSpacePosition, viewPosition, eyeDir);

  float3 lightDir = g_psLight.m_lightParams[0].xyz;
  float4 lightColor = float4(g_psLight.m_lightParams[1].xyz * g_psScene.m_exposure.z, g_psLight.m_lightParams[1].w);

  float3 diffuse, specular, envSpecular;
  NLightCalculate(viewSpaceNormal, lightDir, lightColor, eyeDir, specularMap, materialIndex, roughness, translucent, diffuse, specular, envSpecular);

#ifdef SUN_NO_DIRECT
  // No shadow reaches this variant: the sky reflection takes the game's floor.
  envSpecular *= max(0.0, g_psLight.m_lightParams[2].x) * g_psLight.m_lightParams[2].y;
  outDiffuse = float4(0.0, 0.0, 0.0, 1.0);
  outSpecular = float4(envSpecular, 1.0);
#else
  const float shadow_detail = SunShadowDetail(lightColor.rgb);
  BendShadow contact_shadow = ReadBendShadow(inVPos.xy, 0u, g_DepthTexture);
  contact_shadow.visibility = lerp(1.0, contact_shadow.visibility, shadow_detail);
#ifdef SUN_CASCADES
  const bool map_debug = CUSTOM_MGSV_ENHANCED_SHADOWS && CUSTOM_SHADOW_MAP_DEBUG_VIEW >= 0.5 && uint(CUSTOM_SHADOW_DEBUG_LIGHT) == 0u;
  PcssResult pcss;
  float terrain_visibility;
  float shadow = NGetShadow(viewPosition, inVPos.xy, contact_shadow, map_debug, shadow_detail, pcss, terrain_visibility);
#else
  // Without cascades the terrain shades the light everywhere.
  const float terrain_visibility = TerrainSunVisibility(mul(float4(viewPosition, 1.0), g_psScene.m_view).xyz, g_samplerLinear_Clamp);
  float shadow = terrain_visibility * contact_shadow.visibility;
#endif
  shadow *= CloudShadow(cloud_shadow_map, g_samplerLinear_Wrap, viewPosition, g_psScene.m_view, lightDir);
#ifdef SUN_DISTANCE_FADE
  float fadePower = 1.0 - saturate((viewPosition.z - g_psObject.m_localParam[2].x) * g_psObject.m_localParam[2].y);
  shadow *= fadePower * fadePower;
#endif

  // The game keeps a floor of specular and sky reflection in shadow. Enhanced
  // drops it: casters block the highlight, and the sun's shadow says nothing
  // about the sky.
  diffuse *= shadow;
  specular *= CUSTOM_MGSV_ENHANCED_SHADOWS ? shadow : max(g_psLight.m_lightParams[7].x, shadow);
  envSpecular *= (CUSTOM_MGSV_ENHANCED_SHADOWS ? 1.0 : max(g_psLight.m_lightParams[2].x, shadow)) * g_psLight.m_lightParams[2].y;
  ApplyBendDebug(contact_shadow, diffuse, specular);
  outDiffuse = float4(diffuse, 1.0);
  outSpecular = float4(specular + envSpecular, 1.0);

  // The debug views replace the direct light and keep the sky reflection.
#ifdef SUN_CASCADES
  if (map_debug) {
    outDiffuse.rgb = PcssDebug(pcss, uint(CUSTOM_SHADOW_MAP_DEBUG_VIEW), PCSS_MAX_RADIUS);
    outSpecular.rgb = envSpecular;
  }
#endif
#ifndef SUN_WORLD_SHADOW_MASK
  if (CUSTOM_TERRAIN_SHADOW_DEBUG) {
    outDiffuse.rgb = TerrainShadowDebug(terrain_visibility);
    outSpecular.rgb = envSpecular;
  }
#endif
#endif

#ifdef SUN_CAPTURE_OUTPUTS
  outEnvironmentSpecular = float4(envSpecular, 1.0);
  outSpecularReset = 0.0;
#endif
}
