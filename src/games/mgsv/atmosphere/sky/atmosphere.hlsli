// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_SKY_ATMOSPHERE_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_SKY_ATMOSPHERE_HLSLI_

// The physical sky: Hillaire's 2020 tables ("A Scalable and Production Ready
// Sky and Atmosphere Rendering Technique") on the engine's planet, for two
// airs. The sky drawn is real air (SkyRealAir). The game's air (SkyGameAir) is
// the one its weather colors were authored on: its mean color holds the drawn
// sky to most of the game's color (SkyTint), and the sun and moon shine through
// it. Distances are in kilometers. The transmittance and multiple scattering
// tables are for one unit of irradiance per wavelength from the light above the
// air; the sky view tables are linear BT.709 at the sun's and moon's levels.

static const float SKY_GROUND_RADIUS = 6360.0;
static const float SKY_TOP_RADIUS = 6420.0;
static const float SKY_PI = 3.14159265;
// The game's observer, about 10 m above the ground.
static const float SKY_CAMERA_RADIUS = 6360.00977;
// Angular radii, in radians. The sun uses close to its true angular radius
// (~0.286 deg, 0.0050 rad) instead of the game's oversized 0.52 deg sprite so
// its lux concentrates into a blinding solar core; the moon keeps the game's
// sprite size (0.93 deg).
static const float SKY_SUN_RADIUS = 0.0050;
static const float SKY_MOON_RADIUS = 52.0 * 0.02 / 64.0;

static const uint2 SKY_TRANSMITTANCE_SIZE = uint2(256u, 64u);
static const uint2 SKY_MULTIPLE_SCATTERING_SIZE = uint2(32u, 32u);
static const uint2 SKY_VIEW_SIZE = uint2(192u, 108u);

// The values table's texels (sky_view.cs_6_8.hlsl writes them). The first:
// toward the sun, y up, and in w the camera's radius the sky view tables are
// for. The second: the sun's and moon's lux, for their discs, and in w 1 once
// the tables are written. The rest are cosine-weighted mean colors above the
// horizon: of the sky drawn; of the game's air without the sun's or moon's
// light a closed sky passes on; and of that light through the game's air.
static const int3 SKY_VALUES_SUN = int3(0, 0, 0);
static const int3 SKY_VALUES_DISCS = int3(1, 0, 0);
static const int3 SKY_VALUES_MEAN = int3(2, 0, 0);
static const int3 SKY_VALUES_GAME_MEAN = int3(3, 0, 0);
static const int3 SKY_VALUES_GAME_PASSED_MEAN = int3(4, 0, 0);

static const float SKY_RAYLEIGH_HEIGHT = 8.0;
// The engine's haze, in every weather (the game's fog adds each weather's
// haze): scattering per km at the ground, the same at every wavelength, the
// share of its extinction that scatters and its scale height.
static const float SKY_AEROSOL_SCATTERING = 0.004;
static const float SKY_AEROSOL_ALBEDO = 0.9;
static const float SKY_AEROSOL_HEIGHT = 3.0;
// The engine's clear weather value.
static const float SKY_MIE_ANISOTROPY = 0.67;
// The tables' ground, and the ambient light's until the scene's is measured.
static const float SKY_GROUND_ALBEDO = 0.1;

// What an air scatters and absorbs per km by wavelength, besides the engine's
// haze: the Rayleigh scattering at the ground, and ozone at its layer's middle.
struct SkyAir {
  float4 rayleigh;
  float4 ozone;
  // The wavelengths' colors in linear BT.709 under a white sun (the sun above
  // the air is (1, 1, 1) at one lux).
  float4x3 colors;
};

// Bruneton 2017's air at 630, 560, 490 and 430 nm: Rayleigh scattering of
// 1.24062e-6 / lambda^4 per m, lambda in um, and 300 DU of ozone. The colors
// are fitted to this air's sky at 69 wavelengths under the CIE 1931 observer.
SkyAir SkyRealAir() {
  SkyAir air;
  air.rayleigh = float4(7.875e-3, 12.615e-3, 21.521e-3, 36.288e-3);
  air.ozone = float4(1.7277e-3, 2.2925e-3, 0.4845e-3, 0.0454e-3);
  air.colors = float4x3(
      0.872929, -0.049958, -0.018571,
      0.421854, 0.791573, -0.142492,
      -0.420362, 0.381934, 0.495731,
      0.125579, -0.123549, 0.665332);
  return air;
}

// The air of the game's baked sky: the same Rayleigh scattering at 680, 550 and
// 440 nm, taken as red, green and blue, and no ozone.
SkyAir SkyGameAir() {
  SkyAir air;
  air.rayleigh = float4(5.802e-3, 13.558e-3, 33.101e-3, 0.0);
  air.ozone = 0.0;
  air.colors = float4x3(1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0);
  return air;
}

// The air at a radius: what it scatters and takes out of a beam, per km.
struct SkyMedium {
  float4 rayleigh;
  float mie;
  float4 extinction;
};

SkyMedium SkyMediumAt(SkyAir air, float radius) {
  const float height = max(radius - SKY_GROUND_RADIUS, 0.0);
  SkyMedium medium;
  medium.rayleigh = air.rayleigh * exp(-height / SKY_RAYLEIGH_HEIGHT);
  medium.mie = SKY_AEROSOL_SCATTERING * exp(-height / SKY_AEROSOL_HEIGHT);
  // The ozone layer lies between 10 and 40 km.
  medium.extinction = medium.rayleigh + medium.mie / SKY_AEROSOL_ALBEDO + air.ozone * saturate(1.0 - abs(height - 25.0) / 15.0);
  return medium;
}

// A ray is given by the radius it starts at (its distance from the planet's
// center) and its zenith cosine there (the cosine of its angle from straight
// up).

// The distance along a ray to a shell of a larger radius.
float SkyDistanceToShell(float radius, float zenith_cosine, float shell_radius) {
  return max(0.0, -radius * zenith_cosine + sqrt(max(radius * radius * (zenith_cosine * zenith_cosine - 1.0) + shell_radius * shell_radius, 0.0)));
}

float SkyDistanceToTop(float radius, float zenith_cosine) {
  return SkyDistanceToShell(radius, zenith_cosine, SKY_TOP_RADIUS);
}

bool SkyHitsGround(float radius, float zenith_cosine) {
  return zenith_cosine < 0.0 && radius * radius * (zenith_cosine * zenith_cosine - 1.0) + SKY_GROUND_RADIUS * SKY_GROUND_RADIUS >= 0.0;
}

float SkyDistanceToGround(float radius, float zenith_cosine) {
  return max(0.0, -radius * zenith_cosine - sqrt(max(radius * radius * (zenith_cosine * zenith_cosine - 1.0) + SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0)));
}

// The radius a ray reaches after a distance.
float SkyRadiusAlong(float radius, float zenith_cosine, float ray_distance) {
  return sqrt(radius * radius + ray_distance * ray_distance + 2.0 * radius * ray_distance * zenith_cosine);
}

// Texel centers at 0 and 1 of the unit range.
float SkyUnitToUv(float unit, float texels) {
  return 0.5 / texels + unit * (1.0 - 1.0 / texels);
}
float SkyUvToUnit(float uv, float texels) {
  return (uv - 0.5 / texels) / (1.0 - 1.0 / texels);
}

// Bruneton 2017's mapping of the transmittance table. Across: the ray's
// distance to the top of the air, between the shortest and the longest from
// its radius. Down: the distance from its start to the horizon.
float2 SkyTransmittanceUv(float radius, float zenith_cosine) {
  const float horizon_to_top = sqrt(SKY_TOP_RADIUS * SKY_TOP_RADIUS - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS);
  const float horizon_distance = sqrt(max(radius * radius - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0));
  const float shortest = SKY_TOP_RADIUS - radius;
  const float longest = horizon_distance + horizon_to_top;
  const float across = (SkyDistanceToTop(radius, zenith_cosine) - shortest) / (longest - shortest);
  return float2(SkyUnitToUv(across, SKY_TRANSMITTANCE_SIZE.x), SkyUnitToUv(horizon_distance / horizon_to_top, SKY_TRANSMITTANCE_SIZE.y));
}

void SkyTransmittanceRay(float2 uv, out float radius, out float zenith_cosine) {
  const float horizon_to_top = sqrt(SKY_TOP_RADIUS * SKY_TOP_RADIUS - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS);
  const float horizon_distance = horizon_to_top * SkyUvToUnit(uv.y, SKY_TRANSMITTANCE_SIZE.y);
  radius = sqrt(horizon_distance * horizon_distance + SKY_GROUND_RADIUS * SKY_GROUND_RADIUS);
  const float shortest = SKY_TOP_RADIUS - radius;
  const float to_top = shortest + SkyUvToUnit(uv.x, SKY_TRANSMITTANCE_SIZE.x) * (horizon_distance + horizon_to_top - shortest);
  zenith_cosine = to_top == 0.0 ? 1.0 : clamp((horizon_to_top * horizon_to_top - horizon_distance * horizon_distance - to_top * to_top) / (2.0 * radius * to_top), -1.0, 1.0);
}

// Transmittance along a ray to the top of the air, 0 where the planet is in
// the way.
float4 SkyTransmittance(Texture2D<float4> table, SamplerState linear_clamp, float radius, float zenith_cosine) {
  if (SkyHitsGround(radius, zenith_cosine)) return 0.0;
  return table.SampleLevel(linear_clamp, SkyTransmittanceUv(radius, zenith_cosine), 0.0);
}

// Light scattered toward a point once per unit scattering, for every order
// from the second on (Hillaire 2020, section 5.5), by the point's radius and
// the light's zenith cosine there.
float4 SkyMultipleScattering(Texture2D<float4> table, SamplerState linear_clamp, float radius, float light_zenith_cosine) {
  const float2 unit = float2(light_zenith_cosine * 0.5 + 0.5, (radius - SKY_GROUND_RADIUS) / (SKY_TOP_RADIUS - SKY_GROUND_RADIUS));
  return table.SampleLevel(linear_clamp, float2(SkyUnitToUv(unit.x, SKY_MULTIPLE_SCATTERING_SIZE.x), SkyUnitToUv(unit.y, SKY_MULTIPLE_SCATTERING_SIZE.y)), 0.0);
}

// The phase functions, by the cosine of the angle between a ray and the
// direction toward the light.
float SkyRayleighPhase(float light_cosine) {
  return 3.0 / (16.0 * SKY_PI) * (1.0 + light_cosine * light_cosine);
}

// Henyey-Greenstein.
float SkyMiePhase(float light_cosine, float anisotropy) {
  const float denominator = 1.0 + anisotropy * anisotropy - 2.0 * anisotropy * light_cosine;
  return (1.0 - anisotropy * anisotropy) / (4.0 * SKY_PI * denominator * sqrt(denominator));
}

// Energy-conserving two-lobe aerosol phase (integral over sphere = 1):
// background clear haze (g=0.67) plus forward-scattering atmospheric
// aureole lobe (g=0.89) for the drawn sky.
float SkyMieAureolePhase(float light_cosine) {
  return 0.82 * SkyMiePhase(light_cosine, SKY_MIE_ANISOTROPY)
         + 0.18 * SkyMiePhase(light_cosine, 0.89);
}

// The sky view table (Hillaire 2020, section 5.3): around the zenith, with
// the light at azimuth 0. Rows crowd at the horizon; the upper half is the
// sky, the lower half the ground.
float2 SkyViewUv(float radius, float zenith_cosine, float light_azimuth_cosine) {
  const float horizon_distance = sqrt(max(radius * radius - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0));
  // How far the horizon lies under the level, and its angle from the zenith.
  const float horizon_dip = acos(horizon_distance / radius);
  const float horizon_angle = SKY_PI - horizon_dip;
  float v;
  if (SkyHitsGround(radius, zenith_cosine)) {
    v = 0.5 + 0.5 * sqrt(saturate((acos(zenith_cosine) - horizon_angle) / horizon_dip));
  } else {
    v = 0.5 * (1.0 - sqrt(max(1.0 - acos(zenith_cosine) / horizon_angle, 0.0)));
  }
  const float u = sqrt(saturate(0.5 - 0.5 * light_azimuth_cosine));
  return float2(SkyUnitToUv(u, SKY_VIEW_SIZE.x), SkyUnitToUv(v, SKY_VIEW_SIZE.y));
}

void SkyViewRay(float2 uv, float radius, out float zenith_cosine, out float light_azimuth_cosine) {
  const float horizon_distance = sqrt(max(radius * radius - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0));
  const float horizon_dip = acos(horizon_distance / radius);
  const float horizon_angle = SKY_PI - horizon_dip;
  const float u = SkyUvToUnit(uv.x, SKY_VIEW_SIZE.x);
  const float v = SkyUvToUnit(uv.y, SKY_VIEW_SIZE.y);
  if (v < 0.5) {
    const float above_horizon = 1.0 - 2.0 * v;
    zenith_cosine = cos(horizon_angle * (1.0 - above_horizon * above_horizon));
  } else {
    const float below_horizon = 2.0 * v - 1.0;
    zenith_cosine = cos(horizon_angle + horizon_dip * below_horizon * below_horizon);
  }
  light_azimuth_cosine = 1.0 - 2.0 * u * u;
}

// The cosine of the azimuth between a direction and the light, both with y up.
float SkyLightAzimuthCosine(float3 direction, float3 toward_light) {
  const float lengths = sqrt(dot(direction.xz, direction.xz) * dot(toward_light.xz, toward_light.xz));
  return lengths > 1e-8 ? clamp(dot(direction.xz, toward_light.xz) / lengths, -1.0, 1.0) : 1.0;
}

// The sky environment map's octahedral layout, y up: the upper hemisphere
// fills the square's inner diamond.
float3 SkyEnvironmentDirection(float2 uv) {
  const float2 square = uv * 2.0 - 1.0;
  float3 direction = float3(square.x, 1.0 - abs(square.x) - abs(square.y), square.y);
  if (direction.y < 0.0) direction.xz = (1.0 - abs(direction.zx)) * ((direction.xz >= 0.0) * 2.0 - 1.0);
  return normalize(direction);
}

float2 SkyEnvironmentUv(float3 direction) {
  float2 square = direction.xz / dot(abs(direction), 1.0);
  if (direction.y < 0.0) square = (1.0 - abs(square.yx)) * ((square >= 0.0) * 2.0 - 1.0);
  return square * 0.5 + 0.5;
}

// The mip of the sky environment map as blurred as a GGX lobe's reflection.
float SkyEnvironmentMip(float alpha) {
  return clamp(log2(alpha) + 6.0, 0.0, 8.0);
}

// The sky change map's alpha where nothing limits the clouds' ambient light:
// the largest half float.
static const float SKY_CHANGE_NO_LIMIT = 65504.0;

// From the sky change map (sky_change.cs_5_0.hlsl, in the environment map's
// layout), along a direction, y up. rgb: the physical sky's light over the
// game's. a: the most the clouds' unexposed ambient light can be before that
// change. An empty map, or none, changes nothing.
float4 SkyChange(Texture2D<float4> map, SamplerState linear_clamp, float3 direction) {
  const float4 change = map.SampleLevel(linear_clamp, SkyEnvironmentUv(direction), 0.0);
  return change.a > 0.0 ? change : float4(1.0, 1.0, 1.0, SKY_CHANGE_NO_LIMIT);
}

// The game's flat floor of sky light per unit of its level.
static const float3 SKY_FLOOR_COLOR = float3(0.003284, 0.00411, 0.00624);

// The sky's light along a direction, y up, without the discs, from the sky
// view tables and their values, before the sky's color (SkyTint). Below the
// horizon the game repeats the horizon. floor_level: the game's, its sky
// material's 7.x, which carries the dusk and night light it authored.
float3 SkyRadiance(Texture2D<float4> sky_view, Texture2D<float4> mie_view, Texture2D<float4> values, SamplerState linear_clamp, float floor_level, float3 view, bool circumsolar_aureole = false) {
  const float4 sun = values.Load(SKY_VALUES_SUN);
  const float3 above = float3(view.x, max(0.0, view.y), view.z);
  const float2 uv = SkyViewUv(sun.w, above.y, SkyLightAzimuthCosine(view, sun.xyz));
  const float mie_phase = circumsolar_aureole ? SkyMieAureolePhase(dot(above, sun.xyz)) : SkyMiePhase(dot(above, sun.xyz), SKY_MIE_ANISOTROPY);
  const float3 scattered = sky_view.SampleLevel(linear_clamp, uv, 0.0).rgb + mie_view.SampleLevel(linear_clamp, uv, 0.0).rgb * mie_phase;
  return max(0.0, scattered) + SKY_FLOOR_COLOR * floor_level;
}

// The game's horizon lift, materials the sky draw's: the view raised by
// (eye height x isNotFollowCam - offsetPosY) / dist, which lowers the horizon
// in the ACC and the sortie and is about zero on the maps.
float3 SkyLiftedView(float3 view, float4 materials[8], float eye_height) {
  if (abs(materials[2].y) <= 1e-6) return normalize(view);
  return normalize(view + float3(0.0, (eye_height * materials[2].w - materials[6].z) / materials[2].y, 0.0));
}

// The game's clouds and far fog pass the share of the sky behind them that
// looks right against a sky about as bright as a lit surface: an optical
// depth of 3 already reads as solid. A cloud or fog that looks solid is far
// deeper than that to a direct beam, so the sun's and moon's discs pass by
// that many times the optical depth.
static const float SKY_BEAM_DEPTH_SCALE = 8.0;

// The share of the sun's or moon's direct beam that passes where the game
// lets sky_share of the sky pass.
float SkyBeamShare(float sky_share) {
  return pow(saturate(sky_share), SKY_BEAM_DEPTH_SCALE);
}

// The game's sky color (SetSkyColor's tint, orange at a low sun), materials
// the sky draw's.
float3 SkyGameTint(float4 materials[8]) {
  return float3(materials[0].w, materials[4].w, materials[6].w);
}

// How much of the game's color the sky takes; the rest is real air's.
static const float SKY_GAME_COLOR_SHARE = 0.75;

// The color the sky is multiplied by, materials the sky draw's: like a filter
// of SKY_GAME_COLOR_SHARE of the thickness that would give its mean the color
// of the game's air under the game's sky color, at that sky's brightness. The
// sun's or moon's light a closed sky passes on is light the game puts on
// surfaces, not its sky's, so the game's sky color leaves it alone.
float3 SkyTint(Texture2D<float4> values, float4 materials[8]) {
  const float3 luminance = float3(0.2126, 0.7152, 0.0722);
  const float3 flat_light = SKY_FLOOR_COLOR * materials[7].x;
  const float3 game = (values.Load(SKY_VALUES_GAME_MEAN).rgb + flat_light) * SkyGameTint(materials) + values.Load(SKY_VALUES_GAME_PASSED_MEAN).rgb;
  const float3 mean = max(values.Load(SKY_VALUES_MEAN).rgb + flat_light, 1e-20);
  const float3 filter = pow(max(game / mean, 0.0), SKY_GAME_COLOR_SHARE);
  return filter * (dot(game, luminance) / max(dot(mean * filter, luminance), 1e-20));
}

// How much of its far fog the game lays over the sky along the lifted view.
float SkyFogAmount(float4 materials[8], float3 view) {
  const float height = saturate(materials[6].y * (max(0.0, view.y) - 1.0));
  return materials[1].w + materials[5].w * height * (1.0 + materials[6].x) / (1.0 + materials[6].x * height);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_SKY_ATMOSPHERE_HLSLI_
