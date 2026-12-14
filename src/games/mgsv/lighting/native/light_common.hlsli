#ifndef SRC_GAMES_MGSV_LIGHTING_NATIVE_LIGHT_COMMON_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_NATIVE_LIGHT_COMMON_HLSLI_

// Shared by the game's deferred light shaders. Function names follow the source
// embedded in the shaders' debug data.

struct PSScene {
  float4x4 m_projectionView;
  float4x4 m_projection;
  float4x4 m_view;
  float4x4 m_shadowProjection;
  float4x4 m_shadowProjection2;
  float4 m_eyepos;
  float4 m_projectionParam;
  float4 m_viewportSize;
  float4 m_exposure;
  float4 m_fogParam[3];
  float4 m_fogColor;
  float4 m_cameraCenterOffset;
  float4 m_shadowMapResolutions;
};

struct PSLight {
  float4 m_lightParams[11];
};

struct PSMaterial {
  float4 m_materials[8];
};

cbuffer cPSScene : register(b2) {
  PSScene g_psScene;
}

cbuffer cPSLight : register(b3) {
  PSLight g_psLight;
}

cbuffer cPSMaterial : register(b4) {
  PSMaterial g_psMaterial;
}

SamplerState g_samplerPoint_Wrap : register(s8);
SamplerState g_samplerPoint_Clamp : register(s9);
SamplerState g_samplerLinear_Wrap : register(s10);
SamplerState g_samplerLinear_Clamp : register(s11);
SamplerComparisonState g_samplerComparisonLess_Linear_Clmap : register(s15);

Texture2D g_NormalTexture : register(t0);
Texture2D g_SpecularTexture : register(t1);
Texture2D g_DepthTexture : register(t2);
Texture2D g_ShadowTexture : register(t3);
Texture3D g_lut2 : register(t8);
Texture2D g_lut1 : register(t9);
Texture2D g_MaterialTexture : register(t10);

float3 DecodeViewSpaceNormal(float4 encodeNormal) {
  float3 viewSpaceNormal;
  viewSpaceNormal.xy = encodeNormal.xy * 2.0 - 1.0;
  viewSpaceNormal.z = (encodeNormal.z * encodeNormal.z) * 2.0 - 1.0;
  float oneMinusZz = 1.0 - viewSpaceNormal.z * viewSpaceNormal.z;
  viewSpaceNormal.xy = (viewSpaceNormal.xy * oneMinusZz) * rsqrt(oneMinusZz * dot(viewSpaceNormal.xy, viewSpaceNormal.xy) + 1.0e-007);
  return viewSpaceNormal;
}

float3 ReconstructViewPos2(float2 inScreenSpacePos, float inDepth, float4 inProjectionParam) {
  float3 viewPos;
  viewPos.xy = inScreenSpacePos * inProjectionParam.xy;
  viewPos.z = inProjectionParam.z / (inDepth - inProjectionParam.w);
  viewPos.xy = viewPos.xy * viewPos.z;
  return viewPos;
}

void NGetGeometryParam(float2 inTexcoord, out float3 outViewSpaceNormal, out float outMaterialIndex, out float outSpecularMap,
                       out float outRoughness, out float outTranslucent, out float outDepth) {
  float4 encodeViewNormal = g_NormalTexture.Sample(g_samplerPoint_Wrap, inTexcoord);
  float4 specular = g_SpecularTexture.Sample(g_samplerPoint_Wrap, inTexcoord);
  outDepth = g_DepthTexture.Sample(g_samplerPoint_Wrap, inTexcoord).x;
  outViewSpaceNormal = DecodeViewSpaceNormal(encodeViewNormal);
  outRoughness = specular.x;
  outSpecularMap = specular.y;
  outMaterialIndex = specular.z;
  outTranslucent = specular.w;
}

void NGetViewPos(float inDepth, float4 inClipSpaceXY, out float3 outViewPosition, out float3 outEyeDir) {
  outViewPosition = ReconstructViewPos2((inClipSpaceXY.xy / inClipSpaceXY.w) - g_psScene.m_cameraCenterOffset.xy, inDepth, g_psScene.m_projectionParam);
  outEyeDir = normalize(outViewPosition);
}

// Mip 0 is the only mip, so these lookups can follow an early exit.
float lookupFresnel(float EH, float F0) {
  return g_lut1.SampleLevel(g_samplerLinear_Clamp, float2(EH, F0), 0.0).x;
}

#ifdef LIGHT_SKY_REFLECTION
Texture2D g_SkyReflectTexture : register(t15);

// The sky reflection map holds two half-spheres side by side.
float2 GetRefSphereMapUV(float2 clipCoord, float2 InvUnitPerSide) {
  const float areaCorrectScale = 1.0f - (4.0f / 128.0f);
  clipCoord.xy = clipCoord.xy * areaCorrectScale * 0.5f + 0.5f;
  return clipCoord * InvUnitPerSide;
}
#endif

float lookupSpecularPower(float HN, float roughness, float anisoRoughness) {
  float3 uv = float3(saturate(HN), roughness, anisoRoughness);
  uv = uv * uv;
  float4 correctParam = float4(63.0 / 64.0, 15.0 / 16.0, 0.5 / 64.0, 0.5 / 16.0);
  uv = uv * correctParam.xyy + correctParam.zww;
  float2 value = g_lut2.SampleLevel(g_samplerLinear_Clamp, uv, 0.0).xy;
  value = value * value;
  return value.x / value.y;
}

// One light's diffuse and specular; inLightColor.w is the light's size. With
// LIGHT_SKY_REFLECTION it also returns the sky reflection's specular.
void NLightCalculate(float3 inNormal, float3 inLightDir, float4 inLightColor, float3 inEyeDir, float inSpecularIntensity, float inMaterialIndex,
                     float inRoughness, float inTranslucent, out float3 outDiffuse, out float3 outSpecular, out float3 outEnvSpecular) {
  float LN = dot(inLightDir, inNormal);
  float3 vec = -reflect(-inEyeDir, inNormal);
  float rate = saturate(inLightColor.w / length(vec - inLightDir));
  float3 Ln2 = normalize(lerp(inLightDir, vec, rate));
  float3 H = normalize(Ln2 - inEyeDir);
  float HN = saturate(dot(H, inNormal));
  float LH = dot(H, inLightDir);

  float4 material1 = g_MaterialTexture.SampleLevel(g_samplerPoint_Clamp, float2(inMaterialIndex, 0.25), 0.0);
  float4 material0 = g_MaterialTexture.SampleLevel(g_samplerPoint_Clamp, float2(inMaterialIndex, 0.75), 0.0);
  const float3 SPECULER_COLOR = material1.xyz;
  const float TANSLUCENT = material1.w;
  const float F0 = material0.x;
  const float ANISO_ROUGHNESS = material0.w;

  float F_s = lookupFresnel(LH, F0);
  float LN_trans = saturate(max(LN + (1.0 - LN * LN) * inTranslucent, inTranslucent * TANSLUCENT));
  float3 K_s = SPECULER_COLOR * inSpecularIntensity;
  float specularPower = F_s * lookupSpecularPower(HN, inRoughness, ANISO_ROUGHNESS) * saturate(4.0 * LN);
  outSpecular = K_s * inLightColor.xyz * specularPower;
  outDiffuse = LN_trans * inLightColor.xyz;
#ifdef LIGHT_SKY_REFLECTION
  float3 Reflect = reflect(inEyeDir, inNormal);
  float fresnel = lookupFresnel(saturate(dot(-inEyeDir, inNormal)), max(F0, g_psLight.m_lightParams[2].z));
  float2 skyRefUv = GetRefSphereMapUV(-Reflect.xy, float2(1.0 / 4.0, 1.0 / 8.0));
  skyRefUv += Reflect.z > 0 ? float2(1.0 / 4.0, 0) : float2(0, 0);
  float2 skyRefRate = g_SkyReflectTexture.Sample(g_samplerLinear_Clamp, skyRefUv).xy * 4.0;
  float roughness = saturate(inRoughness * 1.428 - 0.3);
  float3 skyRefColor = lerp(skyRefRate.x, skyRefRate.y, roughness) * g_psLight.m_lightParams[3].xyz;
  float spcRate = ((1.0 - inRoughness) * 0.5) * fresnel * inSpecularIntensity;
  outEnvSpecular = skyRefColor * spcRate * SPECULER_COLOR;
#else
  outEnvSpecular = 0.0;
#endif
}

#endif  // SRC_GAMES_MGSV_LIGHTING_NATIVE_LIGHT_COMMON_HLSLI_
