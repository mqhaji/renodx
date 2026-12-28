// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_RENDERING_GAME_SHADER_COMMON_HLSLI_
#define SRC_GAMES_MGSV_RENDERING_GAME_SHADER_COMMON_HLSLI_

// What the game's pixel shaders have in common: constants, samplers and library
// functions, by the names in the source embedded in the shaders' debug data.
// Constants carry a note where their meaning is known. m_lightParams, m_materials
// and m_localParam hold something else in each shader.

struct PSSystem {
  float4 m_param;
  float4 m_renderInfo;    // xy: the view's size in pixels.
  float4 m_renderBuffer;  // zw: one over the render targets' size in pixels.
  float4 m_dominantLightDir;
};

struct PSScene {
  float4x4 m_projectionView;
  float4x4 m_projection;
  float4x4 m_view;  // View space to world space, with the vector on the left. The other way in some passes: see local_reflection.hlsli and material_steps.hlsli.
  float4x4 m_shadowProjection;
  float4x4 m_shadowProjection2;
  float4 m_eyepos;           // The camera's position in the world.
  float4 m_projectionParam;  // From clip space and depth to view space (ReconstructViewPos2).
  float4 m_viewportSize;
  float4 m_exposure;            // z: the exposure that lights are multiplied by.
  float4 m_fogParam[3];         // [0]: fog by distance, its scale, offset, least and most. [1].xy: the fog volume (ReadVolumetricFog).
  float4 m_fogColor;            // Of the fog by distance.
  float4 m_cameraCenterOffset;  // xy: the projection's center in clip space.
  float4 m_shadowMapResolutions;
};

struct PSLight {
  float4 m_lightParams[11];
};

struct PSMaterial {
  float4 m_materials[8];
};

struct PSObject {
  float4x4 m_viewWorld;
  float4x4 m_world;
  float4 m_useWeightCount;
  float4 m_localParam[4];
};

cbuffer cPSSystem : register(b0) {
  PSSystem g_psSystem;
}

cbuffer cPSScene : register(b2) {
  PSScene g_psScene;
}

cbuffer cPSLight : register(b3) {
  PSLight g_psLight;
}

cbuffer cPSMaterial : register(b4) {
  PSMaterial g_psMaterial;
}

cbuffer cPSObject : register(b5) {
  PSObject g_psObject;
}

// With DLSS or FSR, the samplers that a game shader reads at automatic levels
// carry a mip bias (reconstruction/mip_bias.hpp), which Direct3D adds to
// SampleLevel's level too. Read a level the mod chooses, other than 0, through
// one that the game's shader leaves alone.
SamplerState g_samplerPoint_Wrap : register(s8);
SamplerState g_samplerPoint_Clamp : register(s9);
SamplerState g_samplerLinear_Wrap : register(s10);
SamplerState g_samplerLinear_Clamp : register(s11);
SamplerState g_samplerAnisotropic_Wrap : register(s12);
SamplerState g_samplerAnisotropic_Clamp : register(s13);
SamplerComparisonState g_samplerComparisonLess_Linear_Clmap : register(s15);  // The game's spelling.

// The G-buffer keeps z as a square root, and of xy only the direction: their
// length follows from z.
float3 DecodeViewSpaceNormal(float4 encodeNormal) {
  float3 viewSpaceNormal;
  viewSpaceNormal.xy = encodeNormal.xy * 2.0 - 1.0;
  viewSpaceNormal.z = (encodeNormal.z * encodeNormal.z) * 2.0 - 1.0;
  float oneMinusZz = 1.0 - viewSpaceNormal.z * viewSpaceNormal.z;
  viewSpaceNormal.xy = (viewSpaceNormal.xy * oneMinusZz) * rsqrt(oneMinusZz * dot(viewSpaceNormal.xy, viewSpaceNormal.xy) + 1.0e-007);
  return viewSpaceNormal;
}

// Normal maps hold x in alpha and y in green.
float3 DecodeNormalTexture(float4 color) {
  float3 normal;
  normal.xy = color.ag * 2.0 - 1.0;
  const float z_squared = saturate(1.0 - normal.x * normal.x - normal.y * normal.y) + 0.0001;
  normal.z = z_squared * rsqrt(z_squared);
  return normal;
}

// A pixel's coordinate in a render target, just short of the pixel's center. pixel:
// SV_Position less 0.5.
float2 ScreenToTextureCoordinate(float2 pixel) {
  return (pixel + (0.5 - 1.0 / 256.0)) * g_psSystem.m_renderBuffer.zw;
}

// A pixel's place in clip space. The game's shaders pass SV_Position less 0.5.
float2 ScreenToClipCoordinate(float2 pixel) {
  return pixel / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
}

// From clip space to 0 to 1 across the view, y down.
float2 ClipToTextureCoordinate(float2 clip) {
  return 0.5 * float2(clip.x, -clip.y) + 0.5;
}

// From 0 to 1 across the view to a render target's coordinate: the target can be
// larger than the view.
float2 ViewToTextureCoordinate(float2 texcoord) {
  return texcoord * g_psSystem.m_renderInfo.xy * g_psSystem.m_renderBuffer.zw;
}

// The view-space depth of a depth buffer value. inProjectionParam: m_projectionParam.
float ReconstructViewZ(float inDepth, float4 inProjectionParam) {
  return inProjectionParam.z / (inDepth - inProjectionParam.w);
}

// The view-space position of a depth buffer value. inScreenSpacePos: in clip
// space, less m_cameraCenterOffset. inProjectionParam: m_projectionParam.
float3 ReconstructViewPos2(float2 inScreenSpacePos, float inDepth, float4 inProjectionParam) {
  float3 viewPos;
  viewPos.xy = inScreenSpacePos * inProjectionParam.xy;
  viewPos.z = inProjectionParam.z / (inDepth - inProjectionParam.w);
  viewPos.xy = viewPos.xy * viewPos.z;
  return viewPos;
}

// CalculateWorldDirection. For the passes where m_view goes from the world to the view.
float3 RotateToWorld(float3 v) {
  return float3(dot(g_psScene.m_view[0].xyz, v), dot(g_psScene.m_view[1].xyz, v), dot(g_psScene.m_view[2].xyz, v));
}

// The game's sRGB decode. Enhanced paths use renodx::color::srgb::Decode.
float3 GammaDecode(float3 sRGB) {
  const float3 mask = step(sRGB, 0.03928);
  return mask * (sRGB / 12.92) + (1 - mask) * pow(max((sRGB + 0.055) / 1.055, 0.00001), 2.4);
}

// The game's sRGB encode. Enhanced paths use renodx::color::srgb::Encode.
float3 GammaCorrection(float3 linearRGB) {
  const float3 mask = step(linearRGB, 0.0031308);
  return mask * (linearRGB * 12.92) + (1 - mask) * (1.055 * pow(max(linearRGB, 0.00001), 1.0 / 2.4) - 0.055);
}

#endif  // SRC_GAMES_MGSV_RENDERING_GAME_SHADER_COMMON_HLSLI_
