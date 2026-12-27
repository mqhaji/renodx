// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_WATER_RIVER_MIRROR_HLSLI_
#define SRC_GAMES_MGSV_WATER_RIVER_MIRROR_HLSLI_

// What a river's mirror ray meets: the scene on screen, traced through water's
// depth pyramid, then the panorama, which holds what the screen showed earlier.

#include "../shared.h"
#include "./panorama.hlsli"
#include "./water_common.hlsli"

// Water's depth pyramid (state.hpp): each cell's nearest raw depth in red and
// farthest in green, its first mip one level above the scene depth. Without
// it the trace steps from pixel to pixel.
Texture2D<float2> depth_pyramid : register(t16);
Texture2D<float4> panorama : register(t24);

float2 DepthTraceCell(int2 cell, int level) {
  if (level == 0) return depth_texture.Load(int3(cell, 0)).xx;
  return depth_pyramid.Load(int3(cell, level - 1));
}

#include "../rendering/depth_trace.hlsli"

// The step budget and surface slab of the mod's other reflections
// (lighting/reflections).
static const uint WATER_TRACE_STEPS = 96u;
static const float WATER_SURFACE_THICKNESS = 0.05;
// How far, in screen heights, the scene beside a cover stands in for a ray's
// covered far end, and the steps of a ray that looks for what it met out of
// sight.
static const float WATER_STRETCH_REACH = 0.5;
static const uint WATER_STRETCH_STEPS = 16u;
// The screen's part of a reflection fades out toward the screen's edge over this
// share of its height. Nothing is guessed past the edge: a guess would change
// with every turn of the camera.
static const float WATER_EDGE_FADE = 0.1;
// The steps a ray takes through the panorama (panorama.hlsli), from this far
// off the surface.
static const uint PANORAMA_STEPS = 24u;
static const float PANORAMA_FIRST = 0.25;
// Four taps across a footprint of radius 1 on a rotated grid.
static const float2 FOOTPRINT_TAPS[4] = { float2(0.25, 0.75), float2(-0.75, 0.25), float2(-0.25, -0.75), float2(0.75, -0.25) };
// The radius at which those taps vary by 1 along each axis.
static const float FOOTPRINT_UNIT = 1.79;

// The pixel nearest to one whose surface covers a ray's far end that shows
// the scene behind that cover: a surface at least a tenth and half a meter
// farther, or the sky. Up the pyramid until a cell holds one, then down to
// the nearest such pixel in it. inverse_cover: the cover's reciprocal depth.
bool SceneBehindCover(int2 pixel, float inverse_cover, DepthTraceRay ray, out int2 found) {
  found = pixel;
  const float limit = ray.depth_offset + ray.depth_scale * inverse_cover / (1.1 + 0.5 * inverse_cover);
  int level = 0;
  int2 cell = pixel;
  bool open = false;
  [loop]
  while (!open && level < ray.maximum_level) {
    ++level;
    cell = min(pixel >> level, max(ray.grid >> level, 1) - 1);
    open = DepthTraceCell(cell, level).y < limit;
  }
  if (!open) return false;
  [loop]
  while (level > 0) {
    --level;
    // A cell's children, with the trailing one of an odd size.
    const int2 size = max(ray.grid >> level, 1);
    const int2 parent_size = max(ray.grid >> (level + 1), 1);
    int2 best = cell << 1;
    float best_distance = 1e30;
    [unroll]
    for (int index = 0; index < 9; ++index) {
      const int2 child = (cell << 1) + int2(index % 3, index / 3);
      const float2 offset = (float2(child) + 0.5) * float(1 << level) - (float2(pixel) + 0.5);
      if (all(child < size) && all(min(child >> 1, parent_size - 1) == cell) && DepthTraceCell(child, level).y < limit && dot(offset, offset) < best_distance) {
        best = child;
        best_distance = dot(offset, offset);
      }
    }
    cell = best;
  }
  found = cell;
  return true;
}

// At a fraction of a ray's segment, over the screen's nearest pixel: how far
// the ray is in front of that pixel's surface, in reciprocal depth, and
// whether it has entered the surface. A ray behind a surface entered it if
// the surface is no nearer than the ray was when last in front of one (seen);
// a nearer one only hides the ray. The sky is no surface.
bool EntersSurface(DepthTraceRay ray, float fraction, float seen, out float gap) {
  const float2 pixel = clamp(lerp(ray.start, ray.end, fraction), 0.5, ray.size - 0.5);
  const float raw_depth = depth_texture.Load(int3(int2(pixel), 0)).x;
  const float surface_inverse_z = (raw_depth - ray.depth_offset) / ray.depth_scale;
  gap = lerp(ray.inverse_start, ray.inverse_end, fraction) - surface_inverse_z;
  return !(gap > 0.0) && raw_depth > 0.0 && surface_inverse_z <= seen;
}

// Marches a ray in equal steps from its start to a fraction of its segment
// and returns whether it enters a surface, and at which fraction. A step that
// finds the ray out of sight is halved back to where it went out of sight:
// against its depth a step earlier, what hides it would pass for a surface it
// entered. A surface entered out of sight is halved back to where it first
// shows. in_sight: whether the ray ends in sight.
bool MarchToSurface(DepthTraceRay ray, float to, uint steps, out bool in_sight, out float entry) {
  entry = 0.0;
  in_sight = false;
  float seen = ray.inverse_start;
  const float step_length = to / float(steps);
  [loop]
  for (uint step = 0u; step <= steps; ++step) {
    entry = float(step) * step_length;
    float gap;
    bool entered = EntersSurface(ray, entry, seen, gap);
    const bool in_sight_here = gap > 0.0;
    if (!in_sight_here && step > 0u) {
      float low = entry - step_length;
      float high = entry;
      if (in_sight) {
        [unroll]
        for (uint halving = 0u; halving < 4u; ++halving) {
          const float middle = 0.5 * (low + high);
          EntersSurface(ray, middle, seen, gap);
          if (gap > 0.0) {
            low = middle;
          } else {
            high = middle;
          }
        }
        seen = lerp(ray.inverse_start, ray.inverse_end, low);
        if (EntersSurface(ray, high, seen, gap)) {
          entry = high;
          return true;
        }
        low = high;
        high = entry;
        entered = EntersSurface(ray, entry, seen, gap);
      }
      if (entered) {
        [unroll]
        for (uint halving = 0u; halving < 4u; ++halving) {
          const float middle = 0.5 * (low + high);
          if (EntersSurface(ray, middle, seen, gap)) {
            high = middle;
          } else {
            low = middle;
          }
        }
        entry = high;
        return true;
      }
    } else if (entered) {
      return true;
    }
    if (in_sight_here) seen = lerp(ray.inverse_start, ray.inverse_end, entry);
    in_sight = in_sight_here;
  }
  return false;
}

// Where a mirror ray from the surface, in view space, meets the scene on
// screen, from this frame's depth, and the share of the reflection the screen
// supplies there. blocked: the ray ends behind a surface it did not meet.
// stretched: hit is a stand-in, for a surface the ray entered out of sight or
// for the scene behind what covers the ray's far end.
float TraceMirror(float3 origin, float3 direction, int2 receiver, out float2 hit, out bool blocked, out bool stretched) {
  hit = 0.0;
  blocked = false;
  stretched = false;
  const float4 start_clip = mul(float4(origin, 1.0), g_psScene.m_projection);
  const float4 direction_clip = mul(float4(direction, 0.0), g_psScene.m_projection);
  // A ray toward the camera stops short of the near plane.
  const float near_depth = g_psScene.m_projectionParam.z / (1.0 - g_psScene.m_projectionParam.w);
  float ray_length = 1e5;
  if (direction_clip.w < 0.0) ray_length = min(ray_length, (start_clip.w - near_depth * 1.01) / -direction_clip.w);
  if (!(ray_length > 0.0)) return 0.0;
  const float4 end_clip = start_clip + direction_clip * ray_length;
  uint2 grid;
  depth_texture.GetDimensions(grid.x, grid.y);
  uint2 pyramid_size;
  uint pyramid_levels;
  depth_pyramid.GetDimensions(0u, pyramid_size.x, pyramid_size.y, pyramid_levels);
  DepthTraceRay ray;
  ray.size = g_psSystem.m_renderInfo.xy;
  ray.start = (start_clip.xy / start_clip.w * float2(0.5, -0.5) + 0.5) * ray.size;
  ray.end = (end_clip.xy / end_clip.w * float2(0.5, -0.5) + 0.5) * ray.size;
  ray.inverse_start = 1.0 / start_clip.w;
  ray.inverse_end = 1.0 / end_clip.w;
  ray.grid = int2(grid);
  ray.maximum_level = all(pyramid_size == max(grid >> 1u, 1u)) ? int(pyramid_levels) : 0;
  ray.maximum_steps = WATER_TRACE_STEPS;
  ray.depth_scale = g_psScene.m_projectionParam.z;
  ray.depth_offset = g_psScene.m_projectionParam.w;
  ray.thickness = WATER_SURFACE_THICKNESS;
  ray.footprint = 1.0 + 2.0 / (ray.size.y * abs(g_psScene.m_projection[1][1]));
  ray.receiver = receiver;
  DepthTraceResult result;
  if (TraceDepth(ray, result)) {
    hit = result.position;
    return 1.0;
  }
  blocked = result.behind;
  // A ray that comes toward the camera cannot enter a surface from in front.
  if (!(result.last > 0.0) || ray.inverse_end >= ray.inverse_start) return 0.0;
  // A ray that ended behind a surface, or ran out of steps along the outline of
  // something it runs behind, meets what the screen does not show. It marches
  // again in coarse steps, and a surface it got behind while out of sight
  // stands in where it first shows.
  if (blocked || (result.last - result.current) * length(ray.end - ray.start) >= 1.0) {
    bool in_sight;
    float entry;
    if (MarchToSurface(ray, result.last, WATER_STRETCH_STEPS, in_sight, entry)) {
      hit = clamp(lerp(ray.start, ray.end, entry), 0.5, ray.size - 0.5);
      blocked = false;
      stretched = true;
      return 1.0;
    }
    blocked = !in_sight;
  }
  if (result.last >= 1.0) {
    // A ray that stays on screen to its end, far past the scene, sees the
    // drawn sky.
    const int2 end_pixel = min(int2(ray.end), int2(ray.size) - 1);
    const float end_depth = depth_texture.Load(int3(end_pixel, 0)).x;
    if (!(end_depth > 0.0)) {
      hit = ray.end;
      blocked = false;
      return 1.0;
    }
    // Something nearer covers the far end. The scene around the cover is taken to
    // go on behind it, trusted less the farther away its nearest pixel is.
    int2 behind_cover;
    if (!SceneBehindCover(end_pixel, (end_depth - ray.depth_offset) / ray.depth_scale, ray, behind_cover)) return 0.0;
    hit = float2(behind_cover) + 0.5;
    blocked = false;
    stretched = true;
    return 1.0 - smoothstep(0.0, WATER_STRETCH_REACH * ray.size.y, length(hit - ray.end));
  }
  // A ray that leaves the screen: the screen holds nothing past its edges.
  return 0.0;
}

// What a pixel's mirror ray meets.
struct MirrorMeeting {
  // On screen: TraceMirror's results, and the share of the reflection left to the
  // screen by its edge and the panorama.
  float2 hit;
  float hit_weight;
  bool blocked;
  bool stretched;
  float screen_weight;
  // In the panorama: a surface, whose light this is, or the open sky.
  bool remembered;
  float3 remembered_light;
  bool open;
};

// Follows a mirror ray from the surface, on screen and then through the panorama.
// from_eye: the surface point from the camera. lobe: the reflection's width in
// radians. view_rise: the cosine between the view and the surface's normal.
// cube_shows_sky: whether the sky environment map can stand for the open sky.
MirrorMeeting FollowMirror(float3 view_position, float3 from_eye, float3 mirror, float3 surface_normal, float lobe, float view_rise, int2 pixel, bool cube_shows_sky) {
  MirrorMeeting meeting = (MirrorMeeting)0;
  meeting.hit_weight = TraceMirror(view_position, mul(float4(mirror, 0.0), g_psScene.m_view).xyz, pixel, meeting.hit, meeting.blocked, meeting.stretched);
  const float2 from_edge = min(meeting.hit, g_psSystem.m_renderInfo.xy - meeting.hit);
  meeting.screen_weight = meeting.hit_weight * smoothstep(0.0, WATER_EDGE_FADE * g_psSystem.m_renderInfo.y, min(from_edge.x, from_edge.y));
  // Where the screen has no answer, or only a part of one or a stand-in, the
  // panorama may hold what the ray meets, from when the screen showed it.
  if (!meeting.stretched && meeting.screen_weight >= 1.0 && CUSTOM_MGSV_WATER_DEBUG_VIEW < 1.5) return meeting;
  int2 met;
  float travel;
  const int found = MarchPanorama(panorama, from_eye, mirror, PANORAMA_FIRST, PANORAMA_STEPS, met, travel);
  meeting.remembered = found == PANORAMA_SURFACE;
  meeting.open = found == PANORAMA_OPEN && cube_shows_sky;
  if (meeting.remembered || meeting.open) {
    // A stand-in gives way to it.
    if (meeting.stretched) meeting.screen_weight = 0.0;
    meeting.blocked = false;
    meeting.stretched = false;
  }
  if (meeting.remembered) {
    uint size, height;
    panorama.GetDimensions(size, height);
    const float3 place_met = from_eye + travel * mirror;
    const float met_distance = panorama.Load(int3(met, 0)).a;
    // The lobe where the ray meets it, narrower to the side the lower the view,
    // up to 8 texels wide as the camera sees it. The taps lie at least most of a
    // texel apart, to smooth the texels' steps, and those on another surface do
    // not count.
    const float spread = min(FOOTPRINT_UNIT * lobe * travel, 8.0 / PANORAMA_TEXELS_PER_RADIAN * length(place_met));
    const float3 across = normalize(cross(mirror, surface_normal) + float3(1e-5, 0.0, 0.0));
    const float3 along = cross(across, mirror);
    float4 sum = 0.0;
    [unroll]
    for (int tap = 0; tap < 4; ++tap) {
      const float2 offset = FOOTPRINT_TAPS[tap];
      const float2 texel = SkyEnvironmentUv(place_met + spread * (offset.x * view_rise * across + offset.y * along)) * float(size) + 0.75 * offset;
      const float4 held = panorama.Load(int3(clamp(int2(texel), 0, int(size) - 1), 0));
      if (abs(held.a - met_distance) <= 0.2 * met_distance + 0.5) sum += float4(held.rgb, 1.0);
    }
    meeting.remembered_light = (sum.a > 0.0 ? sum.rgb / sum.a : panorama.Load(int3(met, 0)).rgb) * PanoramaLight();
  }
  return meeting;
}

#endif  // SRC_GAMES_MGSV_WATER_RIVER_MIRROR_HLSLI_
