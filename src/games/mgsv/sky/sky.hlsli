// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_SKY_SKY_HLSLI_
#define SRC_GAMES_MGSV_SKY_SKY_HLSLI_

// The sky draw's declarations (Sky_Draw_Tpp and Sky_Draw_TppBaked) and, with
// Sky on Enhanced, the physical sky in place of the game's baked table and
// sprite: the tables computed on D3D12 (sky/runtime.hpp) for the sun and the
// moon at the game's sky levels, which its exposure and far fog are
// authored for, and the sun and moon as discs of the game's sprites' size. The
// weather's flat floor of sky light is kept as a level, in the physical sky's
// shape. The game's horizon lift, sky color, far fog, dither, tone map and
// encoding stay.
#include "../tonemap/tonemap.hlsli"
#include "../atmosphere/fog/fog_read.hlsli"
#include "atmosphere.hlsli"

// clang-format off
cbuffer cPSScene : register(b2) {
  struct
  {
    float4x4 m_projectionView;
    float4x4 m_projection;
    float4x4 m_view;
    float4x4 m_shadowProjection;
    float4x4 m_shadowProjection2;
    float4 m_eyepos;
    float4 m_projectionParam;
    float4 m_viewportSize;
    float4 m_exposure;
    float4 m_fogParam[3];
    float4 m_fogColor;
    float4 m_cameraCenterOffset;
    float4 m_shadowMapResolutions;
  } g_psScene: packoffset(c0);
}

cbuffer cPSObject : register(b5) {
  struct
  {
    float4x4 m_viewWorld;
    float4x4 m_world;
    float4 m_useWeightCount;
    float4 m_localParam[4];
  } g_psObject: packoffset(c0);
}

cbuffer cPSMaterial : register(b4) {
  struct
  {
    float4 m_materials[8];
  } g_psMaterial: packoffset(c0);
}

cbuffer cPSSystem : register(b0) {
  struct
  {
    float4 m_param;
    float4 m_renderInfo;
    float4 m_renderBuffer;
    float4 m_dominantLightDir;
  } g_psSystem: packoffset(c0);
}
// clang-format on

SamplerState inMoonSampler_s : register(s0);
SamplerState g_samplerPoint_Wrap_s : register(s8);
SamplerState g_samplerLinear_Clamp_s : register(s11);
Texture2D<float4> inMoonTexture : register(t0);
Texture2D<float4> inInscattering : register(t3);
Texture2D<float4> inMesh : register(t8);
Texture2D<float4> g_tex_fog : register(t12);
// Bound by sky/runtime.hpp, or null (sky_view.cs_6_8.hlsl, sky_transmittance.cs_6_8.hlsl).
Texture2D<float4> sky_view : register(t4);
Texture2D<float4> sky_mie_view : register(t5);
Texture2D<float4> sky_transmittance : register(t6);
Texture2D<float4> sky_values : register(t7);
// The sky environment map (sky_environment.cs_5_0.hlsl), for the Sky Debug View.
Texture2D<float4> sky_environment : register(t9);

// Angular radii, in radians, of the game's sprites: its quad is 0.04 across at
// unit distance, 128 texels, and the sun's disc spans 29 texels from the
// center, the moon's 52. The real ones are about 4.6e-3.
static const float SKY_SUN_RADIUS = 29.0 * 0.02 / 64.0;
static const float SKY_MOON_RADIUS = 52.0 * 0.02 / 64.0;
// Limb darkening, the cosine at the sun's surface to a power per channel
// (Pierce and Slaughter, in Hestroffer and Magnan 1998, interpolated to the
// channels' wavelengths).
static const float3 SKY_SUN_LIMB = float3(0.376, 0.515, 0.633);
// The moon reflects sunlight a little redder (Jensen et al. 2001), scaled so
// the disc casts the moon's lux.
static const float3 SKY_MOON_COLOR = float3(1.1664, 0.9704, 0.8031);
// The moon's mean level as a share of the display's peak.
static const float SKY_MOON_LEVEL = 0.5;
// The share of the moon texture's width its disc covers.
static const float SKY_MOON_TEXTURE_RADIUS = 0.454;

// The disc of the angular radius around the body that casts the lux, through
// the air along the view, darkened toward its limb as the cosine of the
// surface's angle from the view to the power limb. rgb: its light on the
// pixel; a: the share of the pixel it covers.
float4 SkyDisc(float3 view, float3 body, float radius, float camera_radius, float lux, float3 limb, float3 color) {
  // Precise at small angles, unlike acos of the dot product. The edge spans
  // two pixels.
  const float angle = 2.0 * asin(0.5 * length(view - body));
  const float coverage = saturate((radius - angle) / max(2.0 * fwidth(angle), 1e-7) + 0.5);
  if (coverage <= 0.0) return 0.0;
  const float from_center = min(angle / radius, 1.0);
  const float surface_cosine = sqrt(max(1.0 - from_center * from_center, 1e-8));
  const float solid_angle = 2.0 * SKY_PI * (1.0 - cos(radius));
  const float3 transmittance = SkyTransmittance(sky_transmittance, g_samplerLinear_Clamp_s, camera_radius, view.y);
  // (limb + 2) / 2 keeps the disc's mean radiance at lux over its solid angle.
  return float4(coverage * lux / solid_angle * pow(surface_cosine, limb) * (limb + 2.0) * 0.5 * color * transmittance, coverage);
}

// What the sky shows of a disc. The sun is far past the tone map's peak and
// shows white, so the edge stops at the level that reaches the peak: at the
// disc's level every pixel it touches clips and the edge shows as a cut-out.
float3 SkyDiscShown(float4 disc, float peak) {
  return disc.a < 1.0 ? min(disc.rgb, disc.a * peak) : disc.rgb;
}

// The values table's flag: zero, or no table bound, draws the game's sky.
bool PhysicalSkyBound() {
  return sky_values.Load(SKY_VALUES_DISCS).w > 0.5;
}

// position, view_ray and sprite are the sky draw's SV_Position, TEXCOORD0 and
// TEXCOORD2.
float4 PhysicalSky(float4 position, float4 view_ray, float4 sprite) {
  const float4 materials[8] = g_psMaterial.m_materials;
  const float2 pixel = position.xy - 0.5;
  const float2 clip = pixel / g_psSystem.m_renderInfo.xy * float2(2, -2) + float2(-1, 1);

  const float3 view = SkyLiftedView(normalize(view_ray.xyz), materials, g_psScene.m_eyepos.y);
  const float2 discs_lux = sky_values.Load(SKY_VALUES_DISCS).xy;
  const float camera_radius = sky_values.Load(SKY_VALUES_CAMERA).w;
  const float3 toward_sun = sky_values.Load(SKY_VALUES_SUN).xyz;
  const float3 toward_moon = -toward_sun;
  const float3 sky = SkyRadiance(sky_view, sky_mie_view, sky_values, g_samplerLinear_Clamp_s, materials[7].x, view);

  // The moon's photo, normalized to its mean, on a disc facing the camera
  // with the sky's up at the top; read only near the disc.
  const float3 right = normalize(cross(float3(0, 1, 0), toward_moon));
  const float2 photo_uv = 0.5 + float2(dot(view, right), -dot(view, cross(toward_moon, right))) * (SKY_MOON_TEXTURE_RADIUS / SKY_MOON_RADIUS);
  const float2 photo_dx = ddx(photo_uv);
  const float2 photo_dy = ddy(photo_uv);
  float albedo = 1.0;
  [branch]
  if (dot(view, toward_moon) > cos(2.0 * SKY_MOON_RADIUS)) {
    const float3 photo = inMoonTexture.SampleGrad(inMoonSampler_s, photo_uv, photo_dx, photo_dy).rgb;
    const float3 photo_mean = inMoonTexture.SampleLevel(inMoonSampler_s, float2(0.5, 0.5), 16).rgb;
    albedo = dot(photo, float3(0.2126, 0.7152, 0.0722)) / max(dot(photo_mean, float3(0.2126, 0.7152, 0.0722)), 1e-4);
  }
  // The display's peak, before exposure.
  const float peak = (RENODX_TONE_MAP_TYPE != 0.0 ? RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS : 1.0) / g_psScene.m_exposure.z;
  const float4 sun_disc = SkyDisc(view, toward_sun, SKY_SUN_RADIUS, camera_radius, discs_lux.x, SKY_SUN_LIMB, 1.0);
  // Full: the game's date is a day before a full moon. At full phase the
  // Lommel-Seeliger law gives an even disc. Exposed for the night, the moon is
  // tens of thousands of times the peak and shows as a white disc; the eye
  // adapts to it and sees its markings, so its mean stops below the peak.
  const float4 moon_disc = SkyDisc(view, toward_moon, SKY_MOON_RADIUS, camera_radius, discs_lux.y * albedo, 0.0, SKY_MOON_COLOR);
  const float moon_shown = min(1.0, SKY_MOON_LEVEL * peak * 2.0 * SKY_PI * (1.0 - cos(SKY_MOON_RADIUS)) / max(discs_lux.y, 1e-20));
  const float3 discs = SkyDiscShown(sun_disc, peak) + SkyDiscShown(float4(moon_disc.rgb * moon_shown, moon_disc.a), peak);

  // What the game shows of its sun and moon sprite (sprite.a: about 1 less the
  // weather's cloudiness, and 0 between the sun's last light and the moon's
  // first), its far fog and the clouds drawn later
  // (atmosphere/clouds/cloud_blend.hlsli) pass the discs as beams. A disc
  // shown below its beam's level stays as it is until they dim the beam under
  // it.
  const float4 fog = FogVolumeSample(g_tex_fog, g_samplerLinear_Clamp_s, clip * float2(0.0146484375, 0.123046875) + float2(0.984375, 0.875));
  const float3 air = SkyTintAndFog(min(sky * g_psScene.m_exposure.z, 65504.0), fog, g_psScene.m_fogParam[1].y, materials, view);
  const float beams = dot(sun_disc.rgb + moon_disc.rgb, 1.0) / max(dot(discs, 1.0), 1e-20) * SkyBeamShare(sprite.a * (1.0 - (1.0 - fog.a) * SkyFogAmount(materials, view)));
  float3 color = air + min(discs * g_psScene.m_exposure.z, 65504.0) * SkyTint(materials) * min(beams, 1.0);
  // The beams over the pixel's light.
  float beams_share = (1.0 - saturate(dot(air, 1.0) / max(dot(color, 1.0), 1e-20))) * max(beams, 1.0);

  // The Sky Debug View: the environment map along the view, which should match
  // the sky without its discs, and the whole map in the corner.
  if (CUSTOM_SKY_DEBUG_VIEW == 1.0) {
    const float2 corner = pixel / 512.0;
    color = sky_environment.SampleLevel(g_samplerLinear_Clamp_s, all(corner < 1.0) ? corner : SkyEnvironmentUv(view), 0).rgb;
    beams_share = 0.0;
  }

  // The game's 8x8 dither is kept only without temporal reconstruction, which
  // would take its fixed pattern for detail.
  if (CUSTOM_RECONSTRUCTION_MODE == 0.0) {
    color += (inMesh.Sample(g_samplerPoint_Wrap_s, frac(pixel * 0.125)).x - 0.5) / 128;
  }

  color = ApplyTppTonemap(color, materials[1].xyz);
  // Alpha is 0 from the game's sky; here it is minus the beams' share.
  return float4(color <= 0.00313080009 ? 12.9200001 * color : 1.05499995 * exp2(0.416666657 * log2(max(9.99999975e-06, color))) - 0.0549999997, -min(beams_share, 65504.0));
}

#endif  // SRC_GAMES_MGSV_SKY_SKY_HLSLI_
