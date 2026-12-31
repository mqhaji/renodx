// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_SKY_NATIVE_SKY_DRAW_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_SKY_NATIVE_SKY_DRAW_HLSLI_

// The game's sky draw (Sky_Draw_Tpp.shdr): light scattered in the air, from a
// table (Bruneton and Neyret 2008), the sun or moon, the weather's flat light and
// the far fog. One source for three shaders. A shader's file defines its variant:
//   BAKED_TABLE    a table for one height alone
//   NO_SKY         only the far fog, over black
//
// Mod edits: with Sky on Enhanced the physical sky takes its place (sky.hlsli).
// ApplyTppTonemap skips the game's curve when RenoDX tone mapping is on.

#include "../sky.hlsli"

// Macros and not constants, because the compiler folds literals in double precision.
// The table's sizes: height, view angle, sun angle, and angle between the two.
#define RES_R           16.0
#define EXTRACTED_RES_R 4.0
#define RES_MU          128.0
#define RES_MU_S        32.0
#define RES_NU          8.0
// The ground's and the air's radius in kilometers, and the camera's, 10 meters up.
#define RG       6360.0
#define RT       6420.0
#define FIXED_R  6360.01
#define FIXED_R2 40449727.2001

float absSqrt(float value) {
  return sqrt(max(0, value));
}

// texture4D_Half_fixed_eyepos: Rayleigh scattering in rgb and Mie scattering's red
// in w. mu, muS: the view's and the sun's height. nu: the cosine between them.
float4 FetchScattering(float mu, float muS, float nu) {
  const float H = absSqrt(RT * RT - RG * RG);
  const float rho = absSqrt(FIXED_R2 - RG * RG);
  const float rmu = FIXED_R * mu;
  const float delta = rmu * rmu - FIXED_R2 + RG * RG;
  const float4 cst = (rmu < 0.0 && delta > 0.0) ? float4(1.0, 0.0, 0.0, 0.5 - 0.5 / RES_MU) : float4(-1.0, H * H, H, 0.5 + 0.5 / RES_MU);
  const float uMu = cst.w + (cst.x * rmu + sqrt(delta + cst.y)) / (rho + cst.z) * (0.5 - 1.0 / RES_MU);
  const float uMuS = 0.5 / RES_MU_S + (atan(max(muS, -0.1975) * tan(1.26 * 1.1)) / 1.1 + (1.0 - 0.26)) * 0.5 * (1.0 - 1.0 / RES_MU_S);
  float nu_blend = (nu + 1.0) / 2.0 * (RES_NU - 1.0);
  const float uNu = floor(nu_blend);
  nu_blend -= uNu;
#ifdef BAKED_TABLE
  const float2 uv1 = float2((uNu + uMuS) / RES_NU, uMu);
  const float2 uv2 = float2((uNu + uMuS + 1.0) / RES_NU, uMu);
  return inInscattering.Sample(g_samplerLinear_Clamp, uv1) * (1.0 - nu_blend) + inInscattering.Sample(g_samplerLinear_Clamp, uv2) * nu_blend;
#else
  const float uR = saturate((0.5 / RES_R + rho / H * (1.0 - 1.0 / RES_R)) * (RES_R / EXTRACTED_RES_R));
  const float layer = floor(uR * (EXTRACTED_RES_R - 1.0));
  const float2 uv1 = float2((uNu + uMuS) / RES_NU, (uMu + layer) / EXTRACTED_RES_R);
  const float2 uv2 = float2((uNu + uMuS + 1.0) / RES_NU, (uMu + layer) / EXTRACTED_RES_R);
  const float2 uv3 = float2((uNu + uMuS) / RES_NU, (uMu + layer + 1.0) / EXTRACTED_RES_R);
  const float2 uv4 = float2((uNu + uMuS + 1.0) / RES_NU, (uMu + layer + 1.0) / EXTRACTED_RES_R);
  const float4 color = inInscattering.Sample(g_samplerLinear_Clamp, uv1) * (1.0 - nu_blend) + inInscattering.Sample(g_samplerLinear_Clamp, uv2) * nu_blend;
  const float4 color2 = inInscattering.Sample(g_samplerLinear_Clamp, uv3) * (1.0 - nu_blend) + inInscattering.Sample(g_samplerLinear_Clamp, uv4) * nu_blend;
  return lerp(color, color2, uR * (EXTRACTED_RES_R - 1.0) - layer);
#endif
}

// inscatterApprox: the light the air scatters toward the camera. Cloudiness trades
// blue Rayleigh light for gray.
float3 GetInscatteredLight(float3 view, float4 sun, float mieK, float3 betaR, float cloudiness) {
  const float nu = dot(view, sun.xyz);
  const float phaseR = (3.0 / (16.0 * 3.141592654)) * (1.0 + nu * nu);
  const float phaseM = (1.0 - mieK * mieK) * (1.0 / (4.0 * 3.141592654)) / ((1.0 - mieK * nu) * (1.0 - mieK * nu));
  const float4 inscatter = max(FetchScattering(view.y, sun.y, nu), 0.0);
  const float3 mie = inscatter.rgb * inscatter.w / max(inscatter.r, 1e-4) * (betaR.r / betaR);
  const float3 cloudy = 0.1 * (length(inscatter.rgb) * 0.8 + mie * phaseM * 0.2);
  return max(inscatter.rgb * phaseR * (1.0 - cloudiness) + cloudy * cloudiness + mie * phaseM, 0.0) * sun.w;
}

void main(
    float4 position : SV_Position,
    float3 ray : TEXCOORD0,
    float4 texcoord : TEXCOORD1,  // zw: the coordinates on the sun's or moon's sprite, 0 to 1 on it.
    float4 sprite : TEXCOORD2,
    out float4 output : SV_Target0) {
  const float4 materials[8] = g_psMaterial.m_materials;
#ifndef NO_SKY
  // Mod edit: the physical sky once atmosphere/sky/runtime.hpp binds its tables.
  if (PhysicalSkyBound()) {
    output = PhysicalSky(position, ray, sprite);
    return;
  }
#endif
  const float2 pixel = position.xy - 0.5;
  const float2 clip_position = ScreenToClipCoordinate(pixel);

  // NViewRay: lifted, so that the horizon meets the ground.
  float3 view = normalize(normalize(ray) + 1.0 / materials[2].y * float3(0.0, materials[2].w * g_psScene.m_eyepos.y - materials[6].z, 0.0));
  view.y = max(view.y, 0.0);

  float3 color = 0.0;
#ifndef NO_SKY
  // NSunDirectColor
  const float2 sprite_uv = texcoord.zw;
  float4 disc = sprite * inMoonTexture.Sample(inMoonSampler, sprite_uv);
  float visible = all(bool4(step(sprite_uv, 1.0), step(0.0, sprite_uv)));
  visible *= view.y < 1e-4 ? 0.0 : 1.0;
  disc.rgb = max(0.0, disc.rgb * disc.a);
  // Mod edit: the game caps the disc at diffuse white for its 8-bit target.
  if (RENODX_TONE_MAP_TYPE == 0.0) disc.rgb = min(disc.rgb, 1.0);
  disc *= visible;

  // NLightSource2
  const float exposure = g_psScene.m_exposure.z;
  const float4 sun = float4(materials[3].xyz, min(min(1e3 / CUSTOM_POST_SCENE_EXPOSURE_SCALE, 65504.0), materials[3].w * exposure));
  const float3 background = float3(0.003284, 0.00411, 0.006240) * materials[7].x * exposure;

  color = GetInscatteredLight(view, sun, materials[2].x, materials[0].xyz, g_psObject.m_localParam[1].x) + background;
  color = disc.rgb + color * (1.0 - disc.a);
  color *= float3(materials[0].w, materials[4].w, materials[6].w);
#endif

  // Mod edit: a smooth read, stitched with near-field volumetric shafts when t16..t17 are bound.
  const float4 fog = ReadFurthestFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, g_psScene.m_fogParam[1].y, true);
  uint near_w = 0u, near_h = 0u;
  near_fog_resolved.GetDimensions(near_w, near_h);
  if (near_w > 0u && near_h > 0u && CUSTOM_FOG_NEAR_FIELD_ACTIVE) {
    const float z_max = FogNearFieldMaxDepthRead(g_psScene.m_fogParam[1].x);
    const float2 sky_uv = pixel / g_psSystem.m_renderInfo.xy;
    const float4 near_f = SampleNearFieldFog(near_fog_resolved, near_fog_depth, g_samplerLinear_Clamp, sky_uv, z_max, true, z_max);
    if (CUSTOM_ATMOSPHERE_DEBUG_VIEW == 4.0) {
      color = near_f.rgb;
    } else {
      const float fog_height = saturate((view.y - 1.0) * materials[6].y);
      const float fog_amount = materials[1].w + materials[5].w * ((materials[6].x * fog_height + fog_height) / (materials[6].x * fog_height + 1.0));
      const float4 vol_z0 = ReadVolumetricFog(g_tex_fog, g_samplerLinear_Clamp, clip_position, z_max, g_psScene.m_fogParam[1].xy, true);
      const float4 stitched = StitchNearAndFarFog(near_f, fog, vol_z0, fog_amount);
      color = color * stitched.a + stitched.rgb;
    }
  } else {
    color = ApplyFurthestFog(color, fog, view.y, materials[1].w, materials[5].w, materials[6].x, materials[6].y);
  }

  // Mod edit: the game's 8x8 dither is kept only without temporal reconstruction,
  // which would take its fixed pattern for detail. The target is float, so nothing
  // bands without it.
  if (CUSTOM_RECONSTRUCTION_MODE == 0.0) color += (inMesh.Sample(g_samplerPoint_Wrap, frac(pixel * (1.0 / 8.0))).r - 0.5) / 128.0;

  // Mod edit: the game also clamps to 0 to 1 here.
  color = ApplyTppTonemap(color, materials[1].xyz);
  output = float4(GammaCorrection(color), 0.0);
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_SKY_NATIVE_SKY_DRAW_HLSLI_
