// SPDX-License-Identifier: MIT

// The sky change map: along each direction, the physical sky's light over the
// light of the sky the game draws there. The game lights its clouds for its
// sky, so the cloud ports and the sky environment map put this on the clouds'
// light (SkyChange in atmosphere.hlsli), and a cloud stays as bright against
// the sky behind it as the game has it. Octahedral like the environment map
// (SkyEnvironmentDirection), filled in the sky draw's command list ahead of
// the draw (atmosphere/sky/runtime.hpp).
//
// Both skies are taken along the lifted view under their sky colors, before the
// far fog, which they share. The game's is its sky shader's
// (Sky_Draw_TppBaked): the in-scatter table with its Rayleigh and Mie phases,
// the overcast gray, the light's level and the flat floor, without the sprite.
//
// Alpha limits the clouds' flat ambient light (CloudLight in
// atmosphere/clouds/cloud_march.hlsli). It stands for the sky's light on them,
// so under a closed sky it is no brighter than the sky behind them; the game
// makes it up to ten times as strong at night.

#include "./atmosphere.hlsli"

// The start of the sky draw's cPSScene, down to its exposure.
cbuffer SkyDrawScene : register(b0) {
  float4x4 scene_matrices[5];
  float4 m_eyepos;
  float4 m_projectionParam;
  float4 m_viewportSize;
  float4 m_exposure;
}

// The sky draw's cPSMaterial.
cbuffer SkyDrawMaterial : register(b1) {
  float4 sky_materials[8];
}

// The start of the sky draw's cPSObject by rows. [10].x: localParam[1].x, the
// overcast gray's share of the Rayleigh light.
cbuffer SkyDrawObject : register(b2) {
  float4 sky_object_rows[11];
}

// The sky's sky view, Mie view and values tables.
Texture2D<float4> sky_view : register(t0);
Texture2D<float4> sky_mie_view : register(t1);
Texture2D<float4> sky_values : register(t2);
// The sky draw's inInscattering: eight slices by the angle to the light, each
// with the light's height across and the view's down.
Texture2D<float4> game_inscattering : register(t3);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> change : register(u0);

// The map's texels a side (CHANGE_TEXELS in atmosphere/sky/runtime.hpp).
static const float SKY_CHANGE_TEXELS = 32.0;
// Directions per texel a side. The texel holds the ratio of their sums, so a
// difference narrower than a texel, such as the glow around the sun, moves it
// little.
static const uint TEXEL_DIRECTIONS = 4u;

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  // The values table's flag, as the sky draw reads it (sky.hlsli): zero once
  // Sky is set to Vanilla or the sky fails, and a list recorded before then
  // draws the game's sky, so nothing changes.
  if (sky_values.Load(SKY_VALUES_DISCS).w <= 0.5) {
    change[id.xy] = 0.0;
    return;
  }
  const float cloudiness = sky_object_rows[10].x;
  const float3 game_light = sky_materials[3].xyz;
  // The table's coordinate for the light's height, as the game's shader has it.
  const float light_height = (atan(5.34962368 * max(-0.1975, game_light.y)) / 1.1 + 0.74) * 0.5 * 0.96875 + 0.015625;
  float3 physical = 0.0;
  float3 game = 0.0;
  for (uint index = 0u; index < TEXEL_DIRECTIONS * TEXEL_DIRECTIONS; ++index) {
    const float2 uv = (float2(id.xy) + (float2(index % TEXEL_DIRECTIONS, index / TEXEL_DIRECTIONS) + 0.5) / float(TEXEL_DIRECTIONS)) / SKY_CHANGE_TEXELS;
    const float3 view = SkyLiftedView(SkyEnvironmentDirection(uv), sky_materials, m_eyepos.y);
    physical += min(SkyRadiance(sky_view, sky_mie_view, sky_values, linear_clamp, sky_materials[7].x, view) * m_exposure.z, 65504.0);

    const float3 above = float3(view.x, max(0.0, view.y), view.z);
    const float light_cosine = dot(above, game_light);
    // The view's coordinate: its distance to the top of the air over the longest.
    const float rise = SKY_CAMERA_RADIUS * above.y;
    const float view_height = 0.50390625 + 0.4921875 * (sqrt(rise * rise - 40449728.0 + 40449600.0 + 766800.0) - rise) / 886.949463;
    const float slice = 7.0 * (1.0 + light_cosine) / 2.0;
    const float2 table_uv = float2((floor(slice) + light_height) / 8.0, view_height);
    // rgb: Rayleigh light; a: the Mie light's red.
    const float4 scattered = max(0.0, lerp(game_inscattering.SampleLevel(linear_clamp, table_uv, 0.0),
                                           game_inscattering.SampleLevel(linear_clamp, table_uv + float2(0.125, 0.0), 0.0), frac(slice)));
    const float mie_phase = 0.0795774683 * (1.0 - sky_materials[2].x * sky_materials[2].x) / ((1.0 - sky_materials[2].x * light_cosine) * (1.0 - sky_materials[2].x * light_cosine));
    const float3 mie = scattered.rgb * scattered.a / max(scattered.r, 1.0e-4) * (sky_materials[0].x / sky_materials[0].xyz) * mie_phase;
    const float3 rayleigh = scattered.rgb * (0.0596831031 * (1.0 + light_cosine * light_cosine));
    const float3 overcast = 0.1 * (0.2 * mie + 0.8 * length(scattered.rgb));
    game += max(0.0, lerp(rayleigh, overcast, cloudiness) + mie) * min(65504.0, m_exposure.z * sky_materials[3].w)
            + SKY_FLOOR_COLOR * sky_materials[7].x * m_exposure.z;
  }
  physical *= SkyTint(sky_values, sky_materials);
  game *= SkyGameTint(sky_materials);
  // No change where the game's sky has no light to compare with. The limit is
  // unexposed, and rises out of reach as the sky opens.
  const float limit = max(game.r, max(game.g, game.b)) / (float(TEXEL_DIRECTIONS * TEXEL_DIRECTIONS) * max(m_exposure.z * cloudiness, 1e-20));
  change[id.xy] = all(game > 0.0) ? float4(clamp(physical / game, 0.25, 4.0), min(limit, SKY_CHANGE_NO_LIMIT)) : float4(1.0, 1.0, 1.0, SKY_CHANGE_NO_LIMIT);
}
