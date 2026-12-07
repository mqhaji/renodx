// SPDX-License-Identifier: MIT

// Fills the fog volume: for each screen column, the light scattered toward the
// camera (RGB, divided by the scene's fog scale) and the transmittance (alpha)
// from the camera to each of the 128 slices.
//
// The fog is the game's (VolFog_TppVolFog, VS 0x13EEB68B and PS 0x99BEE81F):
// daylight scattering along the view ray, with that draw's constants. The
// game's shader gives every cell the light of an unshadowed path. This pass
// adds the light slab by slab from the camera outward and scales the sun's
// share of each slab by how much of the cell the sun reaches, so fog in
// shadow stays dark and shafts form. With every cell lit, and the corrections
// described below switched off or out of reach, the two agree to half-float
// rounding, except that the game clamps the stored light to 1 and this pass
// does not: at a low sun the far haze toward it goes past 1 and the game's
// clamp flattened it. Every reader multiplies the stored light by the scale
// it was divided by, or reads only the transmittance.
//
// How much of each cell the sun reaches, and the local lights' light in it,
// are the history pass's blends over time (fog_history.cs_5_0.hlsl). Only
// these two are carried over time; the sun's color and direction are applied
// fresh, so they never trail. Each slab's optical thickness, with the
// corrections for height and unevenness, comes from the visibility pass.
//
// Local lights (spots and point lights) add their light to the same slabs
// (fog_local_lights.cs_5_0.hlsl). The game's fog has no such term.

#include "./fog_volume.hlsli"

Texture2D<float> visibility : register(t2);
Texture2D<float2> estimate : register(t3);
Texture2D<float4> rain_occlusion : register(t4);
Texture2D<float4> cell_local_light : register(t6);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> volume : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  volume.GetDimensions(width, height);
  const uint2 cells = uint2(width, height) / uint2(FOG_TILES);
  if (id.x >= cells.x || id.y >= cells.y) return;

  // 1. The column's ray.
  const float2 clip = FogClip((float2(id.xy) + 0.5) / float2(cells));
  const float3 ray = FogViewPosition(clip, 1.0);
  const float cosine = dot(fog_object.m_localParam[1].xyz, normalize(mul(float4(ray, 0.0), fog_scene.m_view).xyz));

  // 2. The light a unit of optical distance scatters toward the camera: the
  // sun's by the forward and blue terms, the sky's by the third.
  const float sharpness = FogLobeSharpness(rain_occlusion, linear_clamp);
  const float forward_lobe = 0.0795774683 * (1.0 - sharpness * sharpness) / ((1.0 - sharpness * cosine) * (1.0 - sharpness * cosine));
  const float3 sunlit = (fog_materials[2].xyz * (fog_materials[0].y + (1.0 - fog_materials[0].y) * forward_lobe)
                         + fog_materials[3].xyz * (0.0596831031 * (1.0 + cosine * cosine)))
                        * fog_materials[0].w;
  const float3 skylit = fog_materials[3].w * fog_materials[1].xyz;
  const float3 scattering = fog_materials[3].xyz + fog_materials[2].xyz + fog_materials[3].w;

  // 3. Front to back. With the source constant over a slab, the light it adds
  // is the source over the scattering coefficient times the drop in
  // transmittance across it.
  const bool local_lights = (fog_flags & FOG_FLAG_LOCAL_LIGHTS) != 0u;
  float3 light = 0.0;
  float3 local_light = 0.0;
  float3 reached = 1.0;
  float optical_distance = 0.0;
  // Four slices at a time, so their reads are issued together.
  [loop] for (uint first = 0u; first < uint(FOG_SLICES); first += 4u) {
    [unroll] for (uint slice = first; slice < first + 4u; ++slice) {
      const uint2 texel = uint2(slice % uint(FOG_TILES.x), slice / uint(FOG_TILES.x)) * cells + id.xy;
      const float lit = visibility[texel];
      float3 local_source = 0.0;
      if (local_lights) {
        local_source = cell_local_light[texel].rgb;
      }
      optical_distance += estimate[texel].y;
      const float3 passed = exp(-scattering * optical_distance);
      light += (sunlit * lit + skylit) / max(scattering, 1.0e-6) * (reached - passed);
      local_light += local_source * fog_local_lights / max(scattering, 1.0e-6) * (reached - passed);
      reached = passed;
      const float transmittance = exp(-optical_distance * fog_materials[0].x);
      float4 result = float4(max(light + local_light + fog_materials[7].xyz * (1.0 - transmittance), 0.0) / fog_scene.m_fogParam[1].y, saturate(transmittance));
      // The debug views, over a dimmed scene: each cell's visibility in place
      // of its light, or the local lights' share of the light alone.
      if (fog_debug_view == 1u) {
        result = float4(saturate(lit * 0.3 / fog_scene.m_fogParam[1].y) * float3(1.0, 1.0, 1.0), 0.25);
      } else if (fog_debug_view == 2u) {
        result = float4(local_light / fog_scene.m_fogParam[1].y, 0.25);
      }
      volume[texel] = result;
    }
  }
}
