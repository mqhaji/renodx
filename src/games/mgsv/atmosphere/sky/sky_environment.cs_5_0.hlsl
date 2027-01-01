// SPDX-License-Identifier: MIT

// The sky environment map: the sky (atmosphere.hlsli) and the generative
// clouds (cloud_march.hlsli, their light under the sky's change like the drawn
// ones') over the whole sphere, without the sun and moon discs, under the
// game's far fog, in the scene's exposed linear light. It is filled in the
// cloud draw's command list (atmosphere/sky/environment.hpp), from that draw's
// constants and the sky draw's material; in fog and sandstorm weather, which
// draw no clouds, in the fog-only sky draw's list, from that draw's scene and
// material. Octahedral, y up (SkyEnvironmentDirection).
//
// The far fog is the fog's medium along each direction under the clouds'
// shadow (FarFog), so the map does not change as the camera turns; the fog
// volume's far slice covers the view only. The game's painted cloud layers are
// not in the map. Under the horizon the map holds the ground of the level
// texels.
//
// The engine exposes the fog apart from the scene: an authored offset holds
// the fog's exposure near one level per time of day while the view adapts
// (by day at 2^-14 for any scene exposure from 2^-14 to 2^-2). The map draws
// the fog that way, as the sky draw does. The light in texels 1 to 13 takes
// the fog's light before that offset, at the fog's exposure, so the ambient
// light does not change with the view's exposure, and that light is what
// lights the ground under the map's horizon. The fog's direct share is
// taken at the fog's exposure in both, as the fog volume takes it.
//
// Before that offset the files' fog can be far brighter than anything that
// lights it, most of all at night. Fog has no light but what it takes from the
// sky behind it and from the sun or moon, so that is the most it gives the
// ground (fog_share).
//
// The first group also writes the level texels. Texel 0: per channel, the
// game's sky light over the map's, both as irradiance over pi on an upward
// surface, so the reflections can compare the game's environment light with
// the map (lighting/reflections/sssr_trace.cs_6_8.hlsl); alpha is 1 once the
// game's sky light is known. Texels 1 to 12: the map's light in the game's sky
// light form, which the ambient light follows
// (lighting/indirect/compose/gtvbgi_add.cs_5_0.hlsl): the sky above the
// horizon, and below it level ground of the scene's color lit by the sky and
// by the game's sun or moon light under the clouds' shadow at the camera, the
// light its surfaces get. Texel 13: that ground's unexposed light, which the
// next fill draws under the horizon. Texel 14: the unexposed light of the sea
// under Mother Base's platforms, which takes the ground's place there; alpha is
// the world height below which it does. Texels 15 and 16: per channel, the map's
// light over the game's sky light on a surface that faces up and on one that
// faces down, which the engine's ambient light for what it draws forward takes
// (UpdateForwardAmbientLight in environment.hpp); 1 until the game's is known.

#include "../clouds/cloud_march.hlsli"
#include "../clouds/cloud_shadow.hlsli"
#include "../medium.hlsli"
#include "./atmosphere.hlsli"

// From the cloud draw, or the fog-only sky draw. The start of cPSScene, down
// to its fog parameters.
cbuffer CloudDrawScene : register(b0) {
  float4x4 m_projectionView;
  float4x4 scene_matrices[4];
  float4 m_eyepos;
  float4 m_projectionParam;
  float4 m_viewportSize;
  float4 m_exposure;
  float4 m_fogParam[2];
}

// cPSMaterial; unbound, so zero and without clouds, in the fog-only sky
// draw's fill, like the object constants.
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
// one is captured. One 4x4 matrix per channel, red, green, blue: unexposed
// irradiance over pi for world normal w is v^T M v, with
// v = (-w.x, -w.z, w.y, 1).
cbuffer GameSkyLight : register(b4) {
  float4 game_sky_light[12];
}

// From the sun draw: the start of cPSScene, whose m_view takes view space to
// the world, and its light: the direction toward it in view space and its
// unexposed color.
cbuffer SunDrawScene : register(b5) {
  float4x4 sun_projection_view;
  float4x4 sun_projection;
  float4x4 sun_view;
}

cbuffer SunDrawLight : register(b6) {
  float4 sun_toward_light;
  float4 sun_light_color;
}

// From the fog while Fog is Enhanced, else unbound and zero
// (atmosphere/fog/fog_volume.hlsli): the fog draw's material; the start of
// its object constants by rows, [10] the direction toward its light; a
// terrain draw's object constants by rows, [11].y the map's lowest ground
// (unbound on a map without terrain); and the fog passes' constants (FogPass
// in fog_medium.hlsli).
cbuffer FogDrawMaterial : register(b7) {
  float4 fog_materials[8];
}

cbuffer FogDrawObject : register(b8) {
  float4 fog_object_rows[11];
}

cbuffer TerrainDrawObject : register(b9) {
  float4 terrain_object_rows[12];
}

cbuffer FogPass : register(b10) {
  uint fog_frame;
  uint fog_flags;
  float fog_shadow_strength;
  uint fog_debug_view;
  float fog_local_lights;
  uint fog_cells_x;
  uint fog_cells_y;
  float fog_height_falloff;
  float fog_time;
  float fog_unevenness;
  float fog_exposure;
  float fog_post_exposure_scale;
  float fog_mist_strength;
  float fog_cloudiness;
  float fog_beam_share;
  uint fog_location;
  float4 fog_toward_sun;
}

cbuffer EnvironmentPass : register(b11) {
  // Texel 14's alpha (SEA_LIGHT_HEIGHT in environment.hpp), or below
  // every surface on maps without platforms over the sea.
  float environment_sea_light_height;
  // The share of the sun's or moon's light in the cloud draw's object constants.
  float cloud_sun_share;
  // 1.0: reduce environment_level texels only; 0.0: fill octahedral map only.
  float environment_level_only;
  float environment_padding;
}

// The cloud draw's inLowEnergyTexture, inPotentialTexture and g_tex_fog.
Texture2D<float4> low_energy_noise : register(t0);
Texture2D<float4> potential_noise : register(t1);
Texture2D<float4> fog_volume : register(t2);
// The sky's sky view, Mie view and values tables.
Texture2D<float4> sky_view : register(t3);
Texture2D<float4> sky_mie_view : register(t4);
Texture2D<float4> sky_values : register(t5);
// The mean color of the scene's ground
// (lighting/indirect/compose/gtvbgi_add.cs_5_0.hlsl); alpha is 0 until it is
// measured.
Texture2D<float4> ground_color : register(t6);
// The clouds' shadow map (atmosphere/clouds/cloud_shadow.cs_5_0.hlsl).
Texture2D<float> cloud_shadow_map : register(t7);
// The sky change map (sky_change.cs_5_0.hlsl), or null.
Texture2D<float4> sky_change : register(t8);
SamplerState linear_wrap : register(s0);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> environment : register(u0);
RWTexture2D<float4> environment_level : register(u1);

// ENVIRONMENT_TEXELS in environment.hpp.
static const float ENVIRONMENT_TEXELS = 256.0;

// Directions over the upper hemisphere for the level texels, evenly by solid
// angle, two per thread of the first group.
static const uint LEVEL_DIRECTIONS = 128u;

// The share of the light on the sea that its water, bubbles and foam give back
// (water/ocean.hlsli), and that its surface mirrors of the sky's.
static const float3 SEA_ALBEDO = float3(0.009, 0.014, 0.022);
static const float SEA_SKY_REFLECTANCE = 0.06;

// One direction of the map, exposed: the sky and clouds without the far fog,
// what of them passes it, and the fog's light as the frame draws it.
struct SkyLight {
  float3 clear;
  float3 passed;
  float3 fog;
};

groupshared SkyLight level_samples[LEVEL_DIRECTIONS];

float3 LevelDirection(uint index) {
  const float up = (float(index) + 0.5) / float(LEVEL_DIRECTIONS);
  const float azimuth = float(index) * 2.39996323;
  return float3(sqrt(1.0 - up * up) * cos(azimuth), up, sqrt(1.0 - up * up) * sin(azimuth));
}

// The real L2 spherical harmonics, in the game's sky light frame (z up).
void ShBasis(float3 d, out float basis[9]) {
  basis[0] = 0.282095;
  basis[1] = 0.488603 * d.y;
  basis[2] = 0.488603 * d.z;
  basis[3] = 0.488603 * d.x;
  basis[4] = 1.092548 * d.x * d.y;
  basis[5] = 1.092548 * d.y * d.z;
  basis[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
  basis[7] = 1.092548 * d.x * d.z;
  basis[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}

// One channel of a light in the game's sky light form, from the last two rows of
// its matrix, on a surface that faces up (x) and on one that faces down (y).
float2 GetLevelLight(float4 row_up, float4 row_constant) {
  return row_up.z + row_constant.w + float2(1.0, -1.0) * (row_up.w + row_constant.z);
}

// The fog's light (rgb, in the scene's exposed linear light) and transmittance
// (a) along a direction as far as the fog volume reaches at the view's center,
// from the unified physical medium (AtmospherePhysicalFogSource): under the
// clouds' shadow on the sun's direct share, without the shadow maps' and the
// terrain's shadows, local lights, unevenness or a rain shelter over the
// camera.
float4 FarFog(float3 direction) {
  const bool fog_pass_bound = fog_cells_x != 0u;
  const bool has_sun = ((fog_flags & 1u) != 0u) || (!fog_pass_bound && length(sun_toward_light.xyz) > 1e-4);
  const float3 toward_sun = has_sun ? normalize(mul(float4(sun_toward_light.xyz, 0.0), sun_view).xyz) : fog_object_rows[10].xyz;
  const float cloud_mean = CloudShadowMean(cloud_shadow_map);
  bool use_raw_cloud_gaps = false;
  const float3 beam_irradiance = has_sun
                                     ? (fog_pass_bound
                                            ? AtmosphereVolumetricBeam(sun_light_color.xyz, fog_beam_share, fog_cloudiness, cloud_mean, toward_sun, fog_materials, m_exposure.z, use_raw_cloud_gaps)
                                            : (3.14159265 * sun_light_color.xyz * m_exposure.z))
                                     : 0.0;
  const float3 tint = SkyTint(sky_values, sky_materials);
  const float3 sky_mean = min((sky_values.Load(SKY_VALUES_MEAN).rgb + SKY_FLOOR_COLOR * sky_materials[7].x) * m_exposure.z, 65504.0) * tint;
  const float4 measured = ground_color.Load(int3(0, 0, 0));
  const float3 ground_radiance = (measured.a > 0.0 ? measured.rgb : SKY_GROUND_ALBEDO)
                                 * (sky_mean + (has_sun ? sun_light_color.rgb * m_exposure.z * saturate(toward_sun.y) : 0.0));
  const FogSource source = AtmospherePhysicalFogSource(
      fog_materials, sky_materials, sky_values,
      direction, toward_sun, beam_irradiance, ground_radiance, fog_materials[2].w, m_exposure.z, false);
  const float lights_match = AtmosphereLightsMatch((fog_flags & 1u) != 0u, fog_object_rows[10].xyz, toward_sun);
  const float from_maps = fog_shadow_strength * lights_match;
  if (!(m_fogParam[1].x > 1.0e-6)) return float4(0.0, 0.0, 0.0, 1.0);
  // Sixteen stretches covering the volume's full range up to FogSliceDepth(127).
  float3 light = 0.0;
  float reached = 1.0;
  float thickness = 0.0;
  float near = 0.0;
  [loop]
  for (uint stretch = 1u; stretch <= 16u; ++stretch) {
    const float far = exp2(float(stretch) / 16.0 / m_fogParam[1].x);
    thickness += FogMediumThickness(fog_materials, near, far, m_eyepos.y - terrain_object_rows[11].y, direction.y, fog_height_falloff);
    const float passed = exp(-thickness * fog_materials[0].x);
    const float slab = reached - passed;
    const float cloud_vis = use_raw_cloud_gaps
                                ? smoothstep(0.42, 0.92, CloudShadowRawWorld(cloud_shadow_map, linear_wrap, m_eyepos.xyz, direction * (0.5 * (near + far)), toward_sun))
                                : CloudShadowWorld(cloud_shadow_map, linear_wrap, m_eyepos.xyz, direction * (0.5 * (near + far)), toward_sun);
    const float lit = lerp(1.0, cloud_vis, from_maps);
    const float ms_vis = lerp(lit, sqrt(max(lit, 0.0)), 0.35);
    light += (source.sunlit * lit + source.sunlit_ms * ms_vis + source.skylit) * slab;
    reached = passed;
    near = far;
  }
  return float4(max(light + fog_materials[7].xyz * (1.0 - reached), 0.0), saturate(reached));
}

SkyLight GetSkyLight(float3 direction) {
  // Lifted and tinted as the sky draw, so reflections and the ambient light
  // take the sky's color.
  const float3 lifted = SkyLiftedView(direction, sky_materials, m_eyepos.y);
  const float3 sky = min(SkyRadiance(sky_view, sky_mie_view, sky_values, linear_clamp, sky_materials[7].x, lifted) * m_exposure.z, 65504.0);
  float4 fog = float4(0.0, 0.0, 0.0, 1.0);
  [branch]
  if (any(fog_materials[2].xyz + fog_materials[3].xyz > 0.0)) {
    fog = FarFog(direction);
  }
  const float sky_fog_share = SkyFogAmount(sky_materials, lifted);
  SkyLight light;
  light.clear = sky * SkyTint(sky_values, sky_materials);
  light.passed = light.clear * (1.0 - (1.0 - fog.a) * sky_fog_share);
  light.fog = fog.rgb * sky_fog_share;

  [branch]
  if (direction.y > 0.0 && cloud_materials[1].w > 0.0) {
    // From the camera to the dome around it.
    const float3 dome = float3(object_rows[4].x, object_rows[5].y, object_rows[6].z);
    const float3 to_dome = direction / length(direction / dome);
    // The dome's vertex alpha rises by a quarter from ring to ring of the
    // mesh, at 11.25 degree steps from 11.25 degrees (1 at 56.25).
    const float dome_alpha = saturate((asin(saturate(to_dome.y / dome.y)) - 0.19634954) / 0.78539816);
    const float2 marched = CloudMarch(low_energy_noise, potential_noise, linear_wrap, cloud_materials, m_eyepos.xyz + to_dome, direction, dome_alpha);
    const float3 clouds = CloudLight(cloud_materials, object_rows[10].xyz / cloud_sun_share, m_exposure.z, direction, marched.x, SkyChange(sky_change, linear_clamp, direction));
    const float cloud_fog_share = CloudFogShare(cloud_materials, direction);
    const float cover = dome_alpha * (1.0 - marched.y);
    light.clear = lerp(light.clear, clouds, cover);
    light.passed = lerp(light.passed, clouds * (1.0 - (1.0 - fog.a) * cloud_fog_share), cover);
    light.fog = lerp(light.fog, fog.rgb * cloud_fog_share, cover);
  }
  return light;
}

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID, uint3 group: SV_GroupID, uint index: SV_GroupIndex) {
  if (environment_level_only < 0.5) {
    const float3 texel_direction = SkyEnvironmentDirection((float2(id.xy) + 0.5) / ENVIRONMENT_TEXELS);
    const SkyLight texel = GetSkyLight(texel_direction);
    // The ground eases in evenly across the horizon, avoiding a bright-sky bias
    // in GGX prefiltering for near-horizontal reflections.
    environment[id.xy] = float4(min(lerp(texel.passed + texel.fog, environment_level[uint2(13, 0)].rgb * m_exposure.z, smoothstep(-0.05, 0.05, -texel_direction.y)), 65504.0), 1.0);
    return;
  }

  if (any(group.xy != 0u)) return;
  level_samples[index] = GetSkyLight(LevelDirection(index));
  level_samples[index + 64u] = GetSkyLight(LevelDirection(index + 64u));
  GroupMemoryBarrierWithGroupSync();
  if (index != 0u) return;
  // The irradiance over pi on an upward surface of each part.
  SkyLight sky_level = (SkyLight)0;
  for (uint level_index = 0u; level_index < LEVEL_DIRECTIONS; ++level_index) {
    const float weight = LevelDirection(level_index).y * 2.0 / float(LEVEL_DIRECTIONS);
    sky_level.clear += level_samples[level_index].clear * weight;
    sky_level.passed += level_samples[level_index].passed * weight;
    sky_level.fog += level_samples[level_index].fog * weight;
  }
  const bool has_sun = length(sun_toward_light.xyz) > 1.0e-4;
  const float3 toward_sun = has_sun ? normalize(mul(float4(sun_toward_light.xyz, 0.0), sun_view).xyz) : float3(0.0, 1.0, 0.0);
  const float sun_height = has_sun ? saturate(toward_sun.y) : 0.0;
  const float3 open_sun_level = sun_light_color.rgb * m_exposure.z * sun_height;
  // FarFog runs in the scene's exposed physical units with no separate fog
  // exposure offset, so the fog contributes at full weight.
  const float3 map_level = sky_level.passed + sky_level.fog;
  // The light, projected on L2 spherical harmonics.
  float3 light[9] = (float3[9])0;
  for (uint sample_index = 0u; sample_index < LEVEL_DIRECTIONS; ++sample_index) {
    const float3 direction = LevelDirection(sample_index);
    const float3 radiance = (level_samples[sample_index].passed + level_samples[sample_index].fog) * (2.0 * SKY_PI / float(LEVEL_DIRECTIONS));
    float basis[9];
    ShBasis(float3(-direction.x, -direction.z, direction.y), basis);
    [unroll]
    for (uint term = 0u; term < 9u; ++term) {
      light[term] += radiance * basis[term];
    }
  }
  // Level ground of the scene's color (SKY_GROUND_ALBEDO until it is
  // measured) lit by the sky and the game's sun or moon light under the
  // clouds' shadow at the camera, the same radiance down every direction
  // under the horizon: only the constant and the vertical term see it.
  const float4 measured = ground_color.Load(int3(0, 0, 0));
  // Use the landscape-mean unshadowed sun level so a single cloud shadow
  // crossing the camera does not swing global SH ground bounce by up to 2.8x.
  const float3 sun_level = open_sun_level;
  const float3 ground = (measured.a > 0.0 ? measured.rgb : SKY_GROUND_ALBEDO) * (map_level + sun_level);
  light[0] += ground * (0.282095 * 2.0 * SKY_PI);
  light[2] -= ground * (0.488603 * SKY_PI);
  environment_level[uint2(13, 0)] = float4(ground / max(m_exposure.z, 1e-20), 1.0);
  // The sea's share of the sun it mirrors is traced off the game's waves. The
  // platforms keep part of the light off the water under them: half of the
  // sky's, and more of the sun's the higher it stands (atmosphere/sky/README.md).
  const float3 sea = (SEA_ALBEDO + SEA_SKY_REFLECTANCE) * 0.5 * map_level
                     + (SEA_ALBEDO + 0.02 + 0.33 * pow(1.0 - sun_height, 3.0)) * (1.0 - 0.8 * sun_height) * sun_level;
  environment_level[uint2(14, 0)] = float4(sea / max(m_exposure.z, 1e-20), environment_sea_light_height);

  // The game's sky light on level surfaces; exposed like the map in the first.
  float3 game_up;
  float3 game_down;
  [unroll]
  for (uint game_channel = 0u; game_channel < 3u; ++game_channel) {
    const float2 level = GetLevelLight(game_sky_light[4u * game_channel + 2u], game_sky_light[4u * game_channel + 3u]);
    game_up[game_channel] = level.x;
    game_down[game_channel] = level.y;
  }
  const bool game_known = any(game_up > 0.0);
  environment_level[uint2(0, 0)] = float4(game_up * m_exposure.z / max(sky_level.passed + sky_level.fog, 1e-20), game_known ? 1.0 : 0.0);
  // The irradiance's quadratic form (Ramamoorthi and Hanrahan 2001), over pi
  // and unexposed like the game's.
  const float scale = 1.0 / (SKY_PI * max(m_exposure.z, 1e-20));
  float3 light_up;
  float3 light_down;
  [unroll]
  for (uint channel = 0u; channel < 3u; ++channel) {
    const float4 l00_l1 = float4(light[0][channel], light[1][channel], light[2][channel], light[3][channel]) * scale;
    const float l2[5] = { light[4][channel] * scale, light[5][channel] * scale, light[6][channel] * scale, light[7][channel] * scale, light[8][channel] * scale };
    const uint row = 1u + channel * 4u;
    environment_level[uint2(row, 0)] = float4(0.429043 * l2[4], 0.429043 * l2[0], 0.429043 * l2[3], 0.511664 * l00_l1.w);
    environment_level[uint2(row + 1u, 0)] = float4(0.429043 * l2[0], -0.429043 * l2[4], 0.429043 * l2[1], 0.511664 * l00_l1.y);
    const float4 row_up = float4(0.429043 * l2[3], 0.429043 * l2[1], 0.743125 * l2[2], 0.511664 * l00_l1.z);
    const float4 row_constant = float4(0.511664 * l00_l1.w, 0.511664 * l00_l1.y, 0.511664 * l00_l1.z, 0.886227 * l00_l1.x - 0.247708 * l2[2]);
    environment_level[uint2(row + 2u, 0)] = row_up;
    environment_level[uint2(row + 3u, 0)] = row_constant;
    const float2 level = GetLevelLight(row_up, row_constant);
    light_up[channel] = level.x;
    light_down[channel] = level.y;
  }
  // At most 16 times, for a channel the game's sky leaves dark, and from below
  // within a quarter and four times the change from above, as the ambient light
  // on the ground is (lighting/indirect/compose/gtvbgi_add.cs_5_0.hlsl).
  const float3 change_up = game_known ? min(max(light_up, 0.0) / max(game_up, 1e-20), 16.0) : 1.0;
  const float3 change_down = game_known ? clamp(max(light_down, 0.0) / max(game_down, 1e-20), 0.25 * change_up, 4.0 * change_up) : 1.0;
  environment_level[uint2(15, 0)] = float4(change_up, 1.0);
  environment_level[uint2(16, 0)] = float4(change_down, 1.0);
}
