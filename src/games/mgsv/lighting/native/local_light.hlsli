// The game's spot and point lights. Each variant defines what it has:
//   LIGHT_POINT            a point light (a spot light without it)
//   LIGHT_NEW_ATTENUATION  the game's newer distance falloff
//   LIGHT_SHADOW_MAP       a shadow map
//   LIGHT_MASK             a projected mask texture
//   LIGHT_SPECULAR         specular light (diffuse only without it)
// Enhanced shadows filter the map with PCSS and add the contact shadow.

#include "../shadows/screen_space_shadows.hlsli"
#include "./light_common.hlsli"

#ifdef LIGHT_MASK
Texture2D g_MaskTexture : register(t4);
#endif

// Light type for the shadow settings.
#ifdef LIGHT_POINT
static const uint LIGHT_TYPE = 2u;
#else
static const uint LIGHT_TYPE = 1u;

float CalcSpotConeCutoff(float3 penumbraParameter, float3 spotDir, float3 targetToLightDir) {
  float umbra = penumbraParameter.x;
  float inv_penumbra_range = penumbraParameter.y;
  float cosa = dot(spotDir, -targetToLightDir);
  return pow(saturate((cosa - umbra) * inv_penumbra_range), penumbraParameter.z);
}

float CalcSpotConeCutoffForShadow(float3 penumbraParameter, float3 spotDir, float3 targetToLightDir) {
  float cut = saturate((dot(spotDir, -targetToLightDir) - penumbraParameter.x) * penumbraParameter.y);
  return cut * cut;
}
#endif

float AdjustLightSizeFromDistance(float size, float dist) {
  return saturate(size * 1.0 / dist * 0.9);
}

// outLightColor.w is the light's size over its distance.
void NGetLightParam(float3 inViewPosition, out float3 outLightDir, out float4 outLightColor) {
  float3 lightDir = g_psLight.m_lightParams[3].xyz - inViewPosition;
  float innerRange = g_psMaterial.m_materials[7].x;
#ifdef LIGHT_POINT
  float lightDirLength = length(lightDir);
  float dist = max(lightDirLength, innerRange);
  lightDir = lightDir / lightDirLength;
  dist += g_psLight.m_lightParams[6].x;
  float d = dist * dist;
#ifdef LIGHT_NEW_ATTENUATION
  float p = d * d;
  p = p * p;
  p = p * p;
  p = min(p, 3.402823466e+38F);
  float att = max(0, (1.0f / d) * (1.0f - (g_psLight.m_lightParams[6].z * p)));
#else
  float att = max(0, 1.0f / d - (g_psLight.m_lightParams[6].w * d));
#endif
  outLightColor.xyz = g_psLight.m_lightParams[4].xyz * att * g_psScene.m_exposure.z;
#else
  float lightLength2 = dot(lightDir, lightDir);
  float rLightLength = rsqrt(lightLength2);
  float dist = max(lightLength2 * rLightLength, innerRange);
  lightDir *= rLightLength;
  float maxAttenuate = g_psMaterial.m_materials[7].w;
#ifdef LIGHT_NEW_ATTENUATION
  float p = lightLength2 * lightLength2;
  p = p * p;
  p = p * p;
  p = min(p, 3.402823466e+38F);
  float att = (rLightLength * rLightLength) * (1.0f - (g_psLight.m_lightParams[6].z * p));
#else
  float att = rLightLength * rLightLength - g_psLight.m_lightParams[6].w * lightLength2;
#endif
  att = max(0, min(maxAttenuate, att));
  float cut = CalcSpotConeCutoff(g_psLight.m_lightParams[7].xyz, g_psLight.m_lightParams[5].xyz, lightDir);
  outLightColor.xyz = g_psLight.m_lightParams[4].xyz * att * cut * g_psScene.m_exposure.z;
#endif
  outLightDir = lightDir;
  outLightColor.w = AdjustLightSizeFromDistance(g_psLight.m_lightParams[4].w, dist);
}

#ifdef LIGHT_SHADOW_MAP
#ifdef LIGHT_POINT
// UV in the two-paraboloid shadow map; w is the side.
float4 CalcParaboloidShadowUV(float4 lightParams, float4 view_pos) {
  float range_inv = lightParams.z;
  float4 position = view_pos;
  position = position / position.w;
  float isBack = (position.z <= 0.0) ? -1.0 : 1.0;
  position.z *= isBack;
  float len = length(position.xyz);
  position.xyz = position.xyz / len;
  position.z = position.z + 1;
  position.xy = position.xy / position.z;
  float w = g_psScene.m_shadowMapResolutions.z / 2.0;
  float h = g_psScene.m_shadowMapResolutions.w;
  position.xy *= float2((w - 2.0) / w, (h - 2.0) / h);
  position.z = len * range_inv;
  position.z = 1 - position.z;
  position.w = isBack;
  return position;
}
#endif

// Enhanced shadows filter with PCSS; otherwise, or where PCSS does not filter,
// the game's four taps. The caller takes the derivatives before any pixel leaves.
float NGetShadow(float3 inViewPosition, float3 inViewPositionDx, float3 inViewPositionDy, float2 inVPos, float3 inLightDir, out PcssResult outPcss) {
  outPcss = (PcssResult)0;
#ifdef LIGHT_POINT
  inViewPosition.z += g_psLight.m_lightParams[3].w * g_psLight.m_lightParams[7].w;
  float4 worldPos = mul(float4(inViewPosition, 1.0), g_psScene.m_view);
  float4 worldLightPos = mul(float4(g_psLight.m_lightParams[3].xyz, 1.0f), g_psScene.m_view);
  // The map is drawn mirrored in X.
  static const float3 MIRROR = float3(-1.0, 1.0, 1.0);
  float4 shadow_pos = float4(MIRROR * (worldPos.xyz - worldLightPos.xyz), worldPos.w);
  float fadeDistance = length(shadow_pos.xyz);
  float cut = 1.0;
  float2 textureSize = g_psScene.m_shadowMapResolutions.zw;
  float4 shadow_uv = CalcParaboloidShadowUV(g_psLight.m_lightParams[7], shadow_pos);
  shadow_uv.x = 0.5 * (shadow_uv.x + shadow_uv.w);
  shadow_uv.xy = shadow_uv.xy * 0.5 + 0.5;
  shadow_uv.y = 1.0 - shadow_uv.y;
  shadow_uv.w = 1.0;
  shadow_uv.xy += -0.5 / textureSize;
  [branch]
  if (CUSTOM_MGSV_ENHANCED_SHADOWS) {
    outPcss = FilterPointShadow(g_ShadowTexture, g_samplerComparisonLess_Linear_Clmap, g_samplerPoint_Clamp, shadow_pos.xyz / shadow_pos.w,
                                MIRROR * mul(float4(inViewPositionDx, 0.0), g_psScene.m_view).xyz,
                                MIRROR * mul(float4(inViewPositionDy, 0.0), g_psScene.m_view).xyz, g_psLight.m_lightParams[7].z, PcssNoise(inVPos));
  }
#else
  float4 shadow_uv = mul(float4(inViewPosition, 1.0), g_psScene.m_shadowProjection);
  float fadeDistance = shadow_uv.w;
  float cut = CalcSpotConeCutoffForShadow(g_psMaterial.m_materials[6].xyz, g_psLight.m_lightParams[5].xyz, inLightDir);
  float2 textureSize = g_psScene.m_shadowMapResolutions.yy;
  [branch]
  if (CUSTOM_MGSV_ENHANCED_SHADOWS) {
    outPcss = FilterSpotShadow(g_ShadowTexture, g_samplerComparisonLess_Linear_Clmap, g_samplerPoint_Clamp, shadow_uv,
                               mul(float4(inViewPositionDx, 0.0), g_psScene.m_shadowProjection),
                               mul(float4(inViewPositionDy, 0.0), g_psScene.m_shadowProjection),
                               ReadPcssProjection(g_psScene.m_shadowProjection, (float4x4)0, false), PcssNoise(inVPos));
  }
#endif
  [branch]
  if (!outPcss.filtered) {
    outPcss.visibility = NativeShadowVisibility(g_ShadowTexture, g_samplerComparisonLess_Linear_Clmap, shadow_uv, textureSize, inVPos);
  }
  float shadow = 1.0 - (1.0 - outPcss.visibility) * cut;
  shadow *= shadow;
  const float startFadeRange = g_psMaterial.m_materials[7].y;
  const float endFadeRange = g_psMaterial.m_materials[7].z;
  return lerp(shadow, 1.0f, saturate((fadeDistance - startFadeRange) * endFadeRange));
}
#endif

#ifdef LIGHT_MASK
void NGetMask(float3 inViewPosition, out float3 outMask) {
  float4 shadow_pos = mul(float4(inViewPosition, 1.0), g_psScene.m_shadowProjection2);
  float2 shadow_uv = (shadow_pos.xy / shadow_pos.w) * 0.5 + 0.5;
  shadow_uv.y = 1.0 - shadow_uv.y;
  outMask = g_MaskTexture.SampleLevel(g_samplerLinear_Wrap, shadow_uv, 0).xyz;
}
#endif

void main(
    float4 inVPos : SV_Position,
    float4 inClipSpacePosition : TEXCOORD0,
    float4 inBackBufferSamplingPosition : TEXCOORD1,
    out float4 outDiffuse : SV_Target0,
    out float4 outSpecular : SV_Target1) {
  outDiffuse = float4(0.0, 0.0, 0.0, 1.0);
  outSpecular = float4(0.0, 0.0, 0.0, 1.0);

  float3 viewSpaceNormal;
  float materialIndex, specularMap, roughness, translucent, depth;
  NGetGeometryParam(inBackBufferSamplingPosition.xy / inBackBufferSamplingPosition.w, viewSpaceNormal, materialIndex, specularMap, roughness,
                    translucent, depth);

  float3 viewPosition, eyeDir;
  NGetViewPos(depth, inClipSpacePosition, viewPosition, eyeDir);

  float3 lightDir;
  float4 lightColor;
  NGetLightParam(viewPosition, lightDir, lightColor);

#ifdef LIGHT_SHADOW_MAP
  // Before any pixel of the quad leaves.
  const float3 viewPositionDx = ddx(viewPosition);
  const float3 viewPositionDy = ddy(viewPosition);
#endif

  // Skip quads this light adds nothing to.
  [branch]
  if (LocalLightSkipsQuad(dot(lightDir, viewSpaceNormal), translucent, LIGHT_TYPE)) return;

  float shadow = 1.0;
#ifdef LIGHT_SHADOW_MAP
  const BendShadow contact_shadow = ReadBendShadow(inVPos.xy, LIGHT_TYPE, g_DepthTexture);
  const bool map_debug = CUSTOM_MGSV_ENHANCED_SHADOWS && CUSTOM_SHADOW_MAP_DEBUG_VIEW >= 0.5 && uint(CUSTOM_SHADOW_DEBUG_LIGHT) == LIGHT_TYPE;
  // The debug views draw every pixel.
  const bool keep_pixel = contact_shadow.diagnostic || map_debug;
  // Skip the shadow map where the contact shadow already hides the light.
  [branch]
  if (contact_shadow.visibility == 0.0 && !keep_pixel) return;

  PcssResult pcss;
  shadow = NGetShadow(viewPosition, viewPositionDx, viewPositionDy, inVPos.xy, lightDir, pcss);
  // Shadow strength, then the darker of the map and contact shadows.
  shadow = min(lerp(1.0, shadow, g_psLight.m_lightParams[8].z), contact_shadow.visibility);
  [branch]
  if (shadow == 0.0 && !keep_pixel) return;
#endif

  float3 diffuse, specular, envSpecular;
  NLightCalculate(viewSpaceNormal, lightDir, lightColor, eyeDir, specularMap, materialIndex, roughness, translucent, diffuse, specular, envSpecular);

  float3 mask = 1.0;
#ifdef LIGHT_MASK
  NGetMask(viewPosition, mask);
#endif

  outDiffuse.rgb = diffuse * shadow * g_psLight.m_lightParams[8].y * mask;
#ifdef LIGHT_SPECULAR
  outSpecular.rgb = specular * shadow * g_psLight.m_lightParams[8].x * mask;
#endif

#ifdef LIGHT_SHADOW_MAP
  ApplyBendDebug(contact_shadow, outDiffuse.rgb, outSpecular.rgb);
  if (map_debug) {
    outDiffuse.rgb = PcssDebug(pcss, uint(CUSTOM_SHADOW_MAP_DEBUG_VIEW), PCSS_MAX_RADIUS);
    outSpecular.rgb = 0.0;
  }
#else
  ApplyBendShadow(inVPos.xy, LIGHT_TYPE, g_DepthTexture, outDiffuse.rgb, outSpecular.rgb);
#endif
}
