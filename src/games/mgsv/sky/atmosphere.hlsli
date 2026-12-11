// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_SKY_ATMOSPHERE_HLSLI_
#define SRC_GAMES_MGSV_SKY_ATMOSPHERE_HLSLI_

// The physical sky: Hillaire's 2020 tables ("A Scalable and Production Ready
// Sky and Atmosphere Rendering Technique") on the engine's planet, with the
// air of Bruneton's 2017 reference atmosphere, without ozone, and the
// engine's haze. Light is carried at the game's sky wavelengths, 680, 550 and 440
// nm, as red, green and blue under a white sun, the colors its weather tints
// were authored on; true colors (CIE) have about a third more red against
// green and blue, which those tints turn lavender, and ozone turns dusk pink.
// The tables keep four channels; the fourth repeats blue. Distances are in
// kilometers. The transmittance
// and multiple scattering tables are for one unit of irradiance per
// wavelength from the light above the air; the sky view tables carry the sun's
// and moon's levels.

static const float SKY_GROUND_RADIUS = 6360.0;
static const float SKY_TOP_RADIUS = 6420.0;
static const float SKY_PI = 3.14159265;
// The game's observer, about 10 m above the ground.
static const float SKY_CAMERA_RADIUS = 6360.00977;

static const uint2 SKY_TRANSMITTANCE_SIZE = uint2(256u, 64u);
static const uint2 SKY_MULTIPLE_SCATTERING_SIZE = uint2(32u, 32u);
static const uint2 SKY_VIEW_SIZE = uint2(192u, 108u);

// Bruneton 2017's Rayleigh scattering per km at the ground, 1.24062e-6 /
// lambda^4 per m (lambda in um) over 8 km; the game's own coefficients.
static const float4 SKY_RAYLEIGH = float4(5.802e-3, 13.558e-3, 33.101e-3, 33.101e-3);
static const float SKY_RAYLEIGH_HEIGHT = 8.0;
// The engine's clear weather haze: scattering per km at the ground, the same
// at every wavelength, the share of its extinction that scatters and its
// scale height.
static const float SKY_AEROSOL_ALBEDO = 0.9;
static const float SKY_AEROSOL_HEIGHT = 3.0;
static const float4 SKY_AEROSOL_SCATTERING = 0.004;
// Under overcast the aerosols turn into a humid haze, the same at every
// wavelength, that reaches the engine's cloudy Mie coefficient.
static const float SKY_MIE_OVERCAST = 0.05;
// The engine's: clear, and cloudy, an overcast deck spreading the light
// evenly.
static const float SKY_MIE_ANISOTROPY = 0.67;
static const float SKY_MIE_ANISOTROPY_OVERCAST = 0.05;
// The tables' ground, and the ambient light's until the scene's is measured.
static const float SKY_GROUND_ALBEDO = 0.1;

// The channels as linear BT.709; the sun above the air is (1, 1, 1) at one lux.
float3 SkySpectralToRgb(float4 spectral) {
  return spectral.rgb;
}

float SkyDistanceToTop(float radius, float mu) {
  return max(0.0, -radius * mu + sqrt(max(radius * radius * (mu * mu - 1.0) + SKY_TOP_RADIUS * SKY_TOP_RADIUS, 0.0)));
}

// Whether a ray from the radius, at the cosine mu from the zenith, meets the ground.
bool SkyHitsGround(float radius, float mu) {
  return mu < 0.0 && radius * radius * (mu * mu - 1.0) + SKY_GROUND_RADIUS * SKY_GROUND_RADIUS >= 0.0;
}

float SkyDistanceToGround(float radius, float mu) {
  return max(0.0, -radius * mu - sqrt(max(radius * radius * (mu * mu - 1.0) + SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0)));
}

// Texel centers at 0 and 1 of the unit range.
float SkyUnitToUv(float x, float texels) {
  return 0.5 / texels + x * (1.0 - 1.0 / texels);
}
float SkyUvToUnit(float u, float texels) {
  return (u - 0.5 / texels) / (1.0 - 1.0 / texels);
}

// Bruneton 2017's mapping of the transmittance table.
float2 SkyTransmittanceUv(float radius, float mu) {
  const float horizon = sqrt(SKY_TOP_RADIUS * SKY_TOP_RADIUS - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS);
  const float rho = sqrt(max(radius * radius - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0));
  const float d_min = SKY_TOP_RADIUS - radius;
  const float d_max = rho + horizon;
  const float x_mu = (SkyDistanceToTop(radius, mu) - d_min) / (d_max - d_min);
  return float2(SkyUnitToUv(x_mu, SKY_TRANSMITTANCE_SIZE.x), SkyUnitToUv(rho / horizon, SKY_TRANSMITTANCE_SIZE.y));
}

void SkyTransmittanceRadiusMu(float2 uv, out float radius, out float mu) {
  const float horizon = sqrt(SKY_TOP_RADIUS * SKY_TOP_RADIUS - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS);
  const float rho = horizon * SkyUvToUnit(uv.y, SKY_TRANSMITTANCE_SIZE.y);
  radius = sqrt(rho * rho + SKY_GROUND_RADIUS * SKY_GROUND_RADIUS);
  const float d_min = SKY_TOP_RADIUS - radius;
  const float d = d_min + SkyUvToUnit(uv.x, SKY_TRANSMITTANCE_SIZE.x) * (rho + horizon - d_min);
  mu = d == 0.0 ? 1.0 : clamp((horizon * horizon - rho * rho - d * d) / (2.0 * radius * d), -1.0, 1.0);
}

// Transmittance from the radius to the top of the air along mu, 0 where the
// planet is in the way.
float4 SkyTransmittance(Texture2D<float4> table, SamplerState linear_clamp, float radius, float mu) {
  if (SkyHitsGround(radius, mu)) return 0.0;
  return table.SampleLevel(linear_clamp, SkyTransmittanceUv(radius, mu), 0.0);
}

// Light scattered toward a point once per unit scattering, for every order
// from the second on (Hillaire 2020, section 5.5).
float4 SkyMultipleScattering(Texture2D<float4> table, SamplerState linear_clamp, float radius, float mu_light) {
  const float2 uv = float2(mu_light * 0.5 + 0.5, (radius - SKY_GROUND_RADIUS) / (SKY_TOP_RADIUS - SKY_GROUND_RADIUS));
  return table.SampleLevel(linear_clamp, float2(SkyUnitToUv(uv.x, SKY_MULTIPLE_SCATTERING_SIZE.x), SkyUnitToUv(uv.y, SKY_MULTIPLE_SCATTERING_SIZE.y)), 0.0);
}

float SkyRayleighPhase(float nu) {
  return 3.0 / (16.0 * SKY_PI) * (1.0 + nu * nu);
}

// Henyey-Greenstein with anisotropy g.
float SkyMiePhase(float nu, float g) {
  const float denominator = 1.0 + g * g - 2.0 * g * nu;
  return (1.0 - g * g) / (4.0 * SKY_PI * denominator * sqrt(denominator));
}

// The sky view table (Hillaire 2020, section 5.3): around the zenith, with
// the light at azimuth 0. Rows crowd at the horizon; the upper half is the
// sky, the lower half the ground.
float2 SkySkyViewUv(float radius, float mu, float light_view_cos) {
  const float horizon = sqrt(max(radius * radius - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0));
  const float beta = acos(horizon / radius);
  const float zenith_horizon = SKY_PI - beta;
  float v;
  if (!SkyHitsGround(radius, mu)) {
    v = 0.5 * (1.0 - sqrt(max(1.0 - acos(mu) / zenith_horizon, 0.0)));
  } else {
    v = 0.5 + 0.5 * sqrt(saturate((acos(mu) - zenith_horizon) / beta));
  }
  const float u = sqrt(saturate(0.5 - 0.5 * light_view_cos));
  return float2(SkyUnitToUv(u, SKY_VIEW_SIZE.x), SkyUnitToUv(v, SKY_VIEW_SIZE.y));
}

void SkySkyViewDirection(float2 uv, float radius, out float mu, out float light_view_cos) {
  const float horizon = sqrt(max(radius * radius - SKY_GROUND_RADIUS * SKY_GROUND_RADIUS, 0.0));
  const float beta = acos(horizon / radius);
  const float zenith_horizon = SKY_PI - beta;
  const float u = SkyUvToUnit(uv.x, SKY_VIEW_SIZE.x);
  const float v = SkyUvToUnit(uv.y, SKY_VIEW_SIZE.y);
  if (v < 0.5) {
    const float t = 1.0 - 2.0 * v;
    mu = cos(zenith_horizon * (1.0 - t * t));
  } else {
    const float t = 2.0 * v - 1.0;
    mu = cos(zenith_horizon + beta * t * t);
  }
  light_view_cos = 1.0 - 2.0 * u * u;
}

// The cosine of the azimuth between a direction and the light, both with y up.
float SkyLightViewCos(float3 direction, float3 light) {
  const float2 a = direction.xz;
  const float2 b = light.xz;
  const float lengths = sqrt(dot(a, a) * dot(b, b));
  return lengths > 1e-8 ? clamp(dot(a, b) / lengths, -1.0, 1.0) : 1.0;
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

// The luminance of the game's flat floor of sky light per unit of its level.
static const float SKY_FLOOR_LUMINANCE = 0.2126 * 0.003284 + 0.7152 * 0.00411 + 0.0722 * 0.00624;

// The sky's light along a direction, y up, without the discs, from the sky
// view tables (sun_mean is the values table's first texel, mie_anisotropy
// the second's z, radius the camera's, the third's w). Below the horizon the game repeats the
// horizon. The game adds a flat floor of sky light, its
// sky material's 7.x, which carries the dusk and night levels it authored; it
// is added here at the same mean luminance in the physical sky's shape.
float3 SkyRadiance(Texture2D<float4> sky_view, Texture2D<float4> mie_view, SamplerState linear_clamp, float4 sun_mean, float mie_anisotropy, float radius, float background, float3 view) {
  const float3 above = float3(view.x, max(0.0, view.y), view.z);
  const float2 uv = SkySkyViewUv(radius, above.y, SkyLightViewCos(view, sun_mean.xyz));
  const float3 scattered = sky_view.SampleLevel(linear_clamp, uv, 0.0).rgb + mie_view.SampleLevel(linear_clamp, uv, 0.0).rgb * SkyMiePhase(dot(above, sun_mean.xyz), mie_anisotropy);
  return max(0.0, scattered) * (1.0 + background * SKY_FLOOR_LUMINANCE / max(sun_mean.w, 1e-20));
}

// The game's horizon lift, materials the sky draw's: the view raised by
// (eye height x isNotFollowCam - offsetPosY) / dist, which lowers the horizon
// in the ACC and the sortie and is about zero on the maps.
float3 SkyLiftedView(float3 view, float4 materials[8], float eye_height) {
  return normalize(view + float3(0.0, (eye_height * materials[2].w - materials[6].z) / materials[2].y, 0.0));
}

// The game's clouds and far fog pass the share of the sky behind them that
// looks right against a sky about as bright as a lit surface: an optical
// depth of 3 already reads as solid. A cloud or fog that looks solid is far
// deeper than that to a direct beam, so the sun's and moon's discs pass by
// that many times the optical depth.
static const float SKY_BEAM_DEPTH_SCALE = 8.0;

// The share of the sun's or moon's direct beam that passes where the game
// lets `through` of the sky pass.
float SkyBeam(float through) {
  return pow(saturate(through), SKY_BEAM_DEPTH_SCALE);
}

// The game's sky color (SetSkyColor's tint, orange at a low sun), materials
// the sky draw's.
float3 SkyTint(float4 materials[8]) {
  return float3(materials[0].w, materials[4].w, materials[6].w);
}

// How much of its far fog the game lays over the sky along the lifted view.
float SkyFogAmount(float4 materials[8], float3 view) {
  const float height = saturate(materials[6].y * (max(0.0, view.y) - 1.0));
  return materials[1].w + materials[5].w * height * (1.0 + materials[6].x) / (1.0 + materials[6].x * height);
}

// The sky under the game's sky color and far fog, as the sky draw lays them:
// fog is the fog volume's far slice there, scale the scene's fog scale
// (m_fogParam[1].y), view lifted.
float3 SkyTintAndFog(float3 color, float4 fog, float scale, float4 materials[8], float3 view) {
  const float amount = SkyFogAmount(materials, view);
  return color * SkyTint(materials) * (1.0 - (1.0 - fog.a) * amount) + fog.rgb * scale * amount;
}

#endif  // SRC_GAMES_MGSV_SKY_ATMOSPHERE_HLSLI_
