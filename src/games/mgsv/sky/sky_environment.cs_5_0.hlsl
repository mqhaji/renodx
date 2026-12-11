// SPDX-License-Identifier: MIT

// The sky environment map: the sky (atmosphere.hlsli) and the generative
// clouds (cloud_march.hlsli) over the whole sphere, without the sun and moon
// discs, under the game's far fog, in the scene's exposed linear light. It is
// filled in the cloud draw's command list (sky/runtime.hpp), from that draw's
// constants and the sky draw's material. Octahedral, y up
// (SkyEnvironmentDirection).
//
// The far fog comes from the fog volume's far slice, which covers the view
// only: a direction off the screen reads the nearest place on its edge. The
// game's painted cloud layers are not in the map.
//
// The first group also writes the level texel: per channel, the game's sky
// light over the map's, both as irradiance over pi on an upward surface, so
// the reflections can compare the game's environment light with the map
// (lighting/reflections/sssr_trace.cs_6_8.hlsl). Alpha is 1 once the game's
// sky light is known.

#include "../atmosphere/clouds/cloud_march.hlsli"
#include "../atmosphere/fog/fog_read.hlsli"
#include "./atmosphere.hlsli"

// From the cloud draw. The start of cPSScene, down to its fog parameters.
cbuffer CloudDrawScene : register(b0) {
  float4x4 m_projectionView;
  float4x4 scene_matrices[4];
  float4 m_eyepos;
  float4 m_projectionParam;
  float4 m_viewportSize;
  float4 m_exposure;
  float4 m_fogParam[2];
}

// cPSMaterial.
cbuffer CloudDrawMaterial : register(b1) {
  float4 cloud_materials[8];
}

// The start of cPSObject by rows. [4] to [6]: the dome's size on each axis
// (x, y, z of the three rows in turn). [10]: localParam[1], the light.
cbuffer CloudDrawObject : register(b2) {
  float4 object_rows[11];
}

// The sky draw's cPSMaterial.
cbuffer SkyDrawMaterial : register(b3) {
  float4 sky_materials[8];
}

// The game's sky light (lighting/indirect/ambient_diffuse.hpp); zero until
// one is captured. One 4x4 matrix per channel, red, green, blue: irradiance
// over pi for world normal w is v^T M v, with v = (-w.x, -w.z, w.y, 1).
cbuffer GameSkyLight : register(b4) {
  float4 game_sky_light[12];
}

// The cloud draw's inLowEnergyTexture, inPotentialTexture and g_tex_fog.
Texture2D<float4> low_energy_noise : register(t0);
Texture2D<float4> potential_noise : register(t1);
Texture2D<float4> fog_volume : register(t2);
// The sky's sky view, Mie view and values tables.
Texture2D<float4> sky_view : register(t3);
Texture2D<float4> sky_mie_view : register(t4);
Texture2D<float4> sky_values : register(t5);
SamplerState linear_wrap : register(s0);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> environment : register(u0);
RWTexture2D<float4> environment_level : register(u1);

// ENVIRONMENT_TEXELS in sky/runtime.hpp.
static const float ENVIRONMENT_TEXELS = 256.0;

groupshared float3 level_samples[64];

float3 EnvironmentRadiance(float3 direction) {
  float3 color = min(SkyRadiance(sky_view, sky_mie_view, linear_clamp, sky_values.Load(int3(0, 0, 0)), sky_materials[7].x, direction) * m_exposure.z, 65504.0);
  // The far fog where the direction is on the screen, else on its nearest edge.
  const float4 projected = mul(float4(direction, 0.0), m_projectionView);
  const float2 clip = clamp(projected.xy / max(abs(projected.w), 1e-6), -1.0, 1.0);
  const float4 fog = FogVolumeSample(fog_volume, linear_clamp, clip * float2(0.0146484375, 0.123046875) + float2(0.984375, 0.875));
  color = SkyFarFog(color, fog, m_fogParam[1].y, sky_materials, m_eyepos.y, direction);

  [branch]
  if (direction.y > 0.0 && cloud_materials[1].w > 0.0) {
    // From the camera to the dome around it.
    const float3 dome = float3(object_rows[4].x, object_rows[5].y, object_rows[6].z);
    const float3 to_dome = direction / length(direction / dome);
    // The dome's vertex alpha rises by a quarter from ring to ring of the
    // mesh, at 11.25 degree steps from 11.25 degrees (1 at 56.25).
    const float dome_alpha = saturate((asin(saturate(to_dome.y / dome.y)) - 0.19634954) / 0.78539816);
    const float2 marched = CloudMarch(low_energy_noise, potential_noise, linear_wrap, cloud_materials, m_eyepos.xyz + to_dome, direction, dome_alpha);
    const float3 clouds = CloudColor(cloud_materials, object_rows[10].xyz, m_exposure.z, direction, marched.x, float4(fog.rgb * m_fogParam[1].y, fog.a));
    color = lerp(color, clouds, dome_alpha * (1.0 - marched.y));
  }
  return color;
}

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID, uint3 group: SV_GroupID, uint index: SV_GroupIndex) {
  environment[id.xy] = float4(EnvironmentRadiance(SkyEnvironmentDirection((float2(id.xy) + 0.5) / ENVIRONMENT_TEXELS)), 1.0);

  // The map's irradiance over pi on an upward surface: 64 cosine-distributed
  // directions with golden-angle azimuths.
  const bool level_group = all(group.xy == 0u);
  level_samples[index] = 0.0;
  if (level_group) {
    const float up = sqrt((float(index) + 0.5) / 64.0);
    const float azimuth = float(index) * 2.39996323;
    level_samples[index] = EnvironmentRadiance(float3(sqrt(1.0 - up * up) * float2(cos(azimuth), sin(azimuth)), up).xzy);
  }
  GroupMemoryBarrierWithGroupSync();
  if (level_group && index == 0u) {
    float3 map_level = 0.0;
    for (uint sample_index = 0u; sample_index < 64u; ++sample_index) {
      map_level += level_samples[sample_index];
    }
    map_level /= 64.0;
    // v = (0, 0, 1, 1): rows 2 and 3, columns 2 and 3. Exposed like the map.
    const float3 game_level = float3(dot(game_sky_light[2].zw + game_sky_light[3].zw, 1.0),
                                     dot(game_sky_light[6].zw + game_sky_light[7].zw, 1.0),
                                     dot(game_sky_light[10].zw + game_sky_light[11].zw, 1.0))
                              * m_exposure.z;
    environment_level[uint2(0, 0)] = float4(game_level / max(map_level, 1e-20), any(game_level > 0.0) ? 1.0 : 0.0);
  }
}
