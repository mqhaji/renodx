// Port of the game's light probe volume: one box per probe, blended front to
// back into the probe sum that the sky ambient draw reads. SH_VOLUME_SHAPE
// selects the Type1 to Type3 shapes, which cut the box.
// The mod adds a second output, blended the same way: how the probe's luminance
// changes with direction, which shapes AO on the probes' share of the ambient
// (../indirect/compose/gtvbgi_add.cs_5_0.hlsl).
#include "../../shared.h"

#ifndef SH_VOLUME_SHAPE
#define SH_VOLUME_SHAPE 0
#endif

// The game's cPSScene, cPSMaterial, cPSObject and PsWork, by the rows used.
cbuffer cPSScene : register(b2) {
  float4 scene_unused[21];
  float4 projection_param;
}
cbuffer cPSMaterial : register(b4) {
  float4 materials[8];
}
cbuffer cPSObject : register(b5) {
  float4 object_unused[9];
  float4 local_params[4];
}
cbuffer PsWork : register(b7) {
  float4 projection_planes[3];
}

SamplerState g_samplerPoint_Wrap : register(s8);
SamplerState g_samplerLinear_Wrap : register(s10);
Texture2D<float4> g_NormalTexture : register(t0);
Texture2D<float4> g_DepthTexture : register(t2);
Texture2D<float4> g_sphericalMaps : register(t3);

// The probe's light on a view-space normal, from its tile of the sphere maps.
float3 ProbeLight(float3 normal) {
  const float radius = sqrt(normal.z * 0.5 + 0.5);
  const float length_xy = length(normal.xy);
  const float2 direction = (length_xy == 0.0 ? float2(1.0, 0.0) : normal.xy / length_xy);
  const float2 uv = ((-direction * radius) * 0.40625 + 0.5) * local_params[0].zw + local_params[0].xy;
  return g_sphericalMaps.Sample(g_samplerLinear_Wrap, uv).xyz;
}

void main(
    float4 clip_position: TEXCOORD0,
    float4 sample_position: TEXCOORD1,
    out float4 o0: SV_Target0,
    out float4 o1: SV_Target1) {
  const float2 uv = sample_position.xy / sample_position.w + local_params[1].xy;
  const float3 encoded = g_NormalTexture.Sample(g_samplerPoint_Wrap, uv).xyz;
  const float depth = g_DepthTexture.Sample(g_samplerPoint_Wrap, uv).x;
  // The game's decode as it is, so the first output matches the game's.
  const float2 xy = encoded.xy * 2.0 - 1.0;
  const float z = encoded.z * encoded.z * 2.0 - 1.0;
  const float one_minus_zz = 1.0 - z * z;
  const float3 normal = float3((one_minus_zz * xy) * rsqrt(dot(xy, xy) * one_minus_zz + 1.0e-7), z);

  // The pixel's position in the probe's box, -1 to 1 on each axis; the weight
  // fades toward each face.
  const float4 position = float4(clip_position.xy / clip_position.w, depth, 1.0);
  const float3 local = float3(dot(position, projection_planes[0]), dot(position, projection_planes[1]), dot(position, projection_planes[2]))
                       * (projection_param.z / (depth - projection_param.w));
  float3 faded = min(saturate((1.0 - local) * materials[2].xyz), saturate((local + 1.0) * materials[3].xyz));
#if SH_VOLUME_SHAPE == 1
  faded *= step(0.0, dot(float3(0.707, -0.707, 0.0), local)) * step(0.0, dot(float3(-0.707, -0.707, 0.0), local));
#elif SH_VOLUME_SHAPE == 2
  faded *= 1.0 - step(0.981, length(local.xy + float2(0.0, 1.0)));
#elif SH_VOLUME_SHAPE == 3
  faded *= step(0.0, local.y);
#endif
  const float weight = faded.x * faded.y * faded.z * materials[2].w;
  o0 = max(float4(ProbeLight(normal) * weight, 1.0 - weight), 0.0);

  // Half the luminance difference between opposite normals on each view axis is
  // the linear part of the probe's light where that is quadratic in the normal,
  // as the probes' is, up to the tile's filtering. It can be negative.
  float3 direction;
  direction.x = renodx::color::y::from::BT709(ProbeLight(float3(1.0, 0.0, 0.0)) - ProbeLight(float3(-1.0, 0.0, 0.0)));
  direction.y = renodx::color::y::from::BT709(ProbeLight(float3(0.0, 1.0, 0.0)) - ProbeLight(float3(0.0, -1.0, 0.0)));
  direction.z = renodx::color::y::from::BT709(ProbeLight(float3(0.0, 0.0, 1.0)) - ProbeLight(float3(0.0, 0.0, -1.0)));
  o1 = float4(0.5 * direction * weight, o0.a);
}
