// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_LOCAL_REFLECTION_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_LOCAL_REFLECTION_HLSLI_

// The game's screen-space reflection trace: one mirror ray per pixel through the
// depth buffer, into the lit scene of this frame. One source for its two ported
// shaders, after the source embedded in them. A shader's file defines its variant:
//   REFLECT_FLOOR_PLANE   LocalReflectionTPP: only the sortie room's floor
//                         reflects, as a level plane, in place of the surfaces
//
// Views without enhanced reflections run it; for the others the host skips the
// draw (native_chain.hpp). Mod edits are marked below.

#include "../../atmosphere/fog/fog_read.hlsli"
#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"

Texture2D<float4> inDepthImage : register(t0);
Texture2D<float4> inColorImage : register(t1);
Texture2D<float4> inNormalImage : register(t2);
Texture2D<float4> inRoughnessImage : register(t3);
Texture2D<float4> g_tex_fog : register(t12);

float ReadDepth(float2 uv) {
  return inDepthImage.SampleLevel(g_samplerPoint_Clamp, uv, 0.0).x;
}

// The depth read at a step of the ray, or 0, the farthest, where that is off the
// images.
float DropDepthOffScreen(float2 uv, float depth) {
  return any(abs(uv * 2 - 1) > 1.0) ? 0 : depth;
}

// NCreateRefMap: the reflected light, weighted by Fresnel and the ray's length,
// and in alpha the share the composite blends it by. What this pass's constants
// hold:
//   m_shadowProjection    view space to clip space, with depth from -1 to 1
//   m_shadowProjection2   view space to world space
//   m_view                world space to view space
//   m_localParam[0].w     the view depth past which nothing reflects
//   m_localParam[2].xy    scales a place on the screen to the images
//   m_localParam[3].zw    the ray's length, in half screens, and its steps
float4 TraceReflection(float2 clip_position, float2 uv, float fog_transmittance) {
  const float3 view_position = ReconstructViewPos2(clip_position, ReadDepth(uv), g_psScene.m_projectionParam);
  const float smooth_reflectance = pow(1.0 - inRoughnessImage.Sample(g_samplerLinear_Wrap, uv).x, 4);
  const float distance_fade = 1.0 - saturate(view_position.z / 100.0);
  if (view_position.z > g_psObject.m_localParam[0].w) return 0.0;
  if (distance_fade == 0) return 0.0;

  const float4 clip_start = mul(float4(view_position, 1.0), g_psScene.m_shadowProjection);
  float3 start = clip_start.xyz / clip_start.w;
#ifdef REFLECT_FLOOR_PLANE
  // Nothing at or above this height in the world is the floor.
  const float4 world_position = mul(float4(view_position, 1.0), g_psScene.m_shadowProjection2);
  if (dot(float4(0, -1, 0, 844.55), float4(world_position.xyz, 1.0)) <= 0) return 0.0;
  const float3 normal = mul(float4(0, 1, 0, 0), g_psScene.m_view).xyz;
#else
  const float3 normal = DecodeViewSpaceNormal(inNormalImage.Sample(g_samplerPoint_Clamp, uv));
#endif

  float3 mirror = reflect(normalize(view_position), normal);
  // Rays back toward the camera find nothing on the screen.
  if (mirror.z < -0.5) return 0.0;
  mirror += normal * 0.05;

  // On the screen the ray is a straight line, in depth as well.
  const float4 clip_end = mul(float4(view_position + mirror * view_position.z, 1.0), g_psScene.m_shadowProjection);
  float3 end = clip_end.xyz / clip_end.w;
  start = start * float3(0.5, -0.5, 0.5) + 0.5;
  end = end * float3(0.5, -0.5, 0.5) + 0.5;
  const float screen_length = length(end.xy - start.xy);
  float3 ray = (end - start) / screen_length;
  ray *= 0.5 * g_psObject.m_localParam[3].z;

  // Four steps at a time. A step hits where it is behind the surface on the
  // screen by less than twice the tolerance; depth falls with distance.
  const int step_count = (int)g_psObject.m_localParam[3].w;
  float4 times = float4(1, 2, 3, 4) / (step_count + 1);
  const float tolerance = max(abs(ray.z) * (1.0 / (step_count + 1)), 1.6 / 10000.0);
  float hit_time = 1;
  float last_difference = 0.005;
  [loop]
  for (int i = 0; i < step_count; i += 4) {
    float4 screen_01 = start.xyxy + ray.xyxy * times.xxyy;
    float4 screen_23 = start.xyxy + ray.xyxy * times.zzww;
    float4 ray_depth = start.zzzz + ray.zzzz * times;
    ray_depth = ray_depth < 0 ? 1.0 : ray_depth;
    screen_01 *= g_psObject.m_localParam[2].xyxy;
    screen_23 *= g_psObject.m_localParam[2].xyxy;
    float4 depth = float4(ReadDepth(screen_01.xy), ReadDepth(screen_01.zw), ReadDepth(screen_23.xy), ReadDepth(screen_23.zw));
    depth.x = DropDepthOffScreen(screen_01.xy, depth.x);
    depth.y = DropDepthOffScreen(screen_01.zw, depth.y);
    depth.z = DropDepthOffScreen(screen_23.xy, depth.z);
    depth.w = DropDepthOffScreen(screen_23.zw, depth.w);
    const float4 difference = ray_depth - depth;
    const bool4 hit = abs(difference + tolerance) < tolerance;
    if (any(hit)) {
      // The hit lies between two steps, where the line between their differences
      // crosses zero.
      const float4 before = float4(last_difference, difference.xyz);
      const float4 between = saturate(before / (before - difference));
      const float4 hit_times = hit ? times + (between - 1) / (step_count + 1) : 1;
      const float2 nearer = min(hit_times.xy, hit_times.zw);
      hit_time = min(hit_time, min(nearer.x, nearer.y));
      break;
    }
    last_difference = difference.w;
    times += 4.0 / (step_count + 1);
  }

  float4 color = 0.0;
  const float2 hit_screen = start.xy + ray.xy * hit_time;
  if (hit_time < 1) {
    const float facing_fade = 1.0 - saturate(min(mirror.z, 0) / -0.5);
    const float fresnel = (1.0 - saturate(dot(normal, normalize(-view_position)))) * (1.0 - smooth_reflectance) + smooth_reflectance;
    const float edge = saturate(distance(hit_screen, 0.5) * 2.0);
    const float edge_fade = 1.0 - edge * edge * edge * edge;
    color.rgb = inColorImage.SampleLevel(g_samplerLinear_Clamp, hit_screen * g_psObject.m_localParam[2].xy, 0.0).rgb;
#if FIX_UNORM_SRGB
    // Mod edit: the FP16 scene target holds extended sRGB and has no sRGB view, so
    // decode here as the game's view did. The native sRGB target encodes the result.
    color.rgb = renodx::color::srgb::Decode(max(color.rgb, 0.0));
#endif
    color.rgb *= fresnel * (1 - hit_time);
    color.a = (1 - hit_time) * (min(distance_fade, edge_fade) * facing_fade);
  }
  return color * pow(fog_transmittance, 8);
}

void main(float4 position : SV_Position0, float2 clip_position : TEXCOORD0, out float4 color : SV_Target0) {
  const float2 pixel = position.xy - 0.5;
  // The game reads just short of the pixel's center.
  const float2 uv = (pixel + (0.5 - 1.0 / 256.0)) * g_psSystem.m_renderBuffer.zw;
  const float2 pixel_clip = pixel / g_psSystem.m_renderInfo.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
  const float view_z = g_psScene.m_projectionParam.z / (ReadDepth(uv) - g_psScene.m_projectionParam.w);
  // Mod edit: a cubic read, where the mod has enlarged the volume (fog_read.hlsli).
  const float fog_transmittance = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, pixel_clip, view_z, g_psScene.m_fogParam[1].xy, true).w;
  color = TraceReflection(clip_position, uv, fog_transmittance);
}

#endif  // SRC_GAMES_MGSV_LIGHTING_REFLECTIONS_LOCAL_REFLECTION_HLSLI_
