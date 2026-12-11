// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_SKY_ATMOSPHERE_HLSLI_
#define SRC_GAMES_MGSV_SKY_ATMOSPHERE_HLSLI_

// The physical sky: Hillaire's 2020 tables ("A Scalable and Production Ready
// Sky and Atmosphere Rendering Technique") on the engine's planet, with the
// air of Bruneton's 2017 reference atmosphere and the aerosols measured in the
// game's region (sky/runtime.hpp). Light is carried at four
// wavelengths, 630, 560, 490 and 430 nm (Garcia Linan 2023), and turned into
// linear BT.709 at the end, which keeps sunset and twilight colors that three
// channels used as RGB miss. Distances are in kilometers. The transmittance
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

// Bruneton 2017's air at the four wavelengths, per km at the ground: Rayleigh
// 1.24062e-6 / lambda^4 per m (lambda in um) over 8 km, and an ozone tent of
// 300 Dobson units between 10 and 40 km with the Bremen cross sections.
static const float4 SKY_RAYLEIGH = float4(7.875e-3, 12.615e-3, 21.521e-3, 36.288e-3);
static const float SKY_RAYLEIGH_HEIGHT = 8.0;
static const float SKY_OZONE_CENTER = 25.0;
static const float SKY_OZONE_HALF_WIDTH = 15.0;
static const float4 SKY_OZONE_ABSORPTION = float4(1.7277e-3, 2.2925e-3, 0.48452e-3, 0.045416e-3);
// Under overcast the aerosols turn into a humid haze, the same at every
// wavelength, that reaches the engine's cloudy Mie coefficient.
static const float SKY_MIE_OVERCAST = 0.05;
// AERONET's inversions give 0.67 to 0.73 in every region.
static const float SKY_MIE_ANISOTROPY = 0.7;
static const float SKY_GROUND_ALBEDO = 0.1;

// Four wavelengths to linear BT.709: a 4x3 matrix fit against CIE 1931
// integration of the full spectrum (with the ASTM G-173 sun) over sun heights
// from noon to twilight, scaled so the sun above the air is (1, 1, 1) at one
// lux, the white the engine gives its sun light.
static const float4x3 SKY_SPECTRAL_TO_RGB = float4x3(
    0.872929, -0.049958, -0.018571,
    0.421854, 0.791573, -0.142492,
    -0.420362, 0.381934, 0.495731,
    0.125579, -0.123549, 0.665332);

float3 SkySpectralToRgb(float4 spectral) {
  return mul(spectral, SKY_SPECTRAL_TO_RGB);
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

// Henyey-Greenstein, the lobe the conversion matrix was fit with.
float SkyMiePhase(float nu) {
  const float g = SKY_MIE_ANISOTROPY;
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
// view tables (sun_mean is the values table's first texel). Below the horizon
// the game repeats the horizon. The game adds a flat floor of sky light, its
// sky material's 7.x, which carries the dusk and night levels it authored; it
// is added here at the same mean luminance in the physical sky's shape.
float3 SkyRadiance(Texture2D<float4> sky_view, Texture2D<float4> mie_view, SamplerState linear_clamp, float4 sun_mean, float background, float3 view) {
  const float3 above = float3(view.x, max(0.0, view.y), view.z);
  const float2 uv = SkySkyViewUv(SKY_CAMERA_RADIUS, above.y, SkyLightViewCos(view, sun_mean.xyz));
  const float3 scattered = sky_view.SampleLevel(linear_clamp, uv, 0.0).rgb + mie_view.SampleLevel(linear_clamp, uv, 0.0).rgb * SkyMiePhase(dot(above, sun_mean.xyz));
  return max(0.0, scattered) * (1.0 + background * SKY_FLOOR_LUMINANCE / max(sun_mean.w, 1e-20));
}

// The game's far fog over its sky, as the sky draw lays it: fog is the fog
// volume's far slice there, scale the scene's fog scale (m_fogParam[1].y) and
// materials the sky draw's. The fog keeps the game's horizon, lifted with the
// camera's height; the game lifts its sky and sun with it too, which the
// physical sky leaves out.
float3 SkyFarFog(float3 color, float4 fog, float scale, float4 materials[8], float eye_height, float3 view) {
  const float fog_up = max(0.0, normalize(view + float3(0.0, (eye_height * materials[2].w - materials[6].z) / materials[2].y, 0.0)).y);
  const float height = saturate(materials[6].y * (fog_up - 1.0));
  const float amount = materials[1].w + materials[5].w * height * (1.0 + materials[6].x) / (1.0 + materials[6].x * height);
  return color * (1.0 - (1.0 - fog.a) * amount) + fog.rgb * scale * amount;
}

#endif  // SRC_GAMES_MGSV_SKY_ATMOSPHERE_HLSLI_
