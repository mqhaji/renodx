#ifndef SRC_GAMES_GTA6_FOOTAGE_POSTFX_FOOTAGE_HLSLI_
#define SRC_GAMES_GTA6_FOOTAGE_POSTFX_FOOTAGE_HLSLI_

// Post-FX footage blend passes (PS_PostFXFootage_* and EPS_PostFXFootage_*):
// composites video/image footage onto the post-composite frame using one of
// 27 Photoshop blend modes across five texture layouts (plus the entity-mask
// variant of Normal/TexSingleRGBA).
//
// In vanilla HDR (is_hdr != 0), footage is scaled by cb[416].z
// (0x141d992d0 * item[+0xb4] on the +0xbef0 / +0xf060 post-composite draw
// lists with r8b = 0, or 1.0 * item[+0xb4] on +0xdb30 main-frame and
// +0xc600 / +0xe240 auxiliary mask/displacement lists with r8b = 1) and both
// layers are compressed linearly with x / (white + x) around the blend. Under
// RenoDX tone mappers, when is_hdr && white > 1, the blend runs in SDR
// effects space (BT.709 gamma 2.4 with 1 at Game Brightness, via
// EncodeForSdrEffects / DecodeFromSdrEffects) so every blend mode matches its
// SDR pivot and curve without depending on the game's paper-white slider.
//
// Resource types match the original DXIL: every 2D SRV is typed
// Texture2D<float4> (planar video and mask textures read .r; entity_mask reads
// .g), TexArrayRGBA is Texture2DArray<float4>, and params is a SlotBuffer
// (ByteAddressBuffer read directly from t252_space1 without t253_space1 base
// indirection).
//
// Each variant stub defines:
//   FOOTAGE_TEX_SET:
//     0 = TexSingleRGBA (single RGBA texture)
//     1 = TexArrayRGBA (Texture2DArray, slice round(cb[320].x))
//     2 = TexSetYYYA (luma + alpha planes)
//     3 = TexSetYUVA (Y, U, V, alpha planes + cb[128..176] matrix)
//     4 = TexSetICtCpA (I0, I1, Ct, Cp, alpha planes + PQ + optional Hable)
//   FOOTAGE_USE_ENTITY_MASK: 1 for EPS_PostFXFootage_Normal_TexSingleRGBA_UseEntityMask.
//   FOOTAGE_BLEND_MODE: 0..26 (see constants below).

#include "../composite/effects.hlsli"

#ifndef FOOTAGE_USE_ENTITY_MASK
#define FOOTAGE_USE_ENTITY_MASK 0
#endif

#define FOOTAGE_BLEND_NORMAL        0
#define FOOTAGE_BLEND_DISSOLVE      1
#define FOOTAGE_BLEND_DARKEN        2
#define FOOTAGE_BLEND_MULTIPLY      3
#define FOOTAGE_BLEND_COLOR_BURN    4
#define FOOTAGE_BLEND_LINEAR_BURN   5
#define FOOTAGE_BLEND_DARKER_COLOR  6
#define FOOTAGE_BLEND_LIGHTEN       7
#define FOOTAGE_BLEND_SCREEN        8
#define FOOTAGE_BLEND_COLOR_DODGE   9
#define FOOTAGE_BLEND_LINEAR_DODGE  10
#define FOOTAGE_BLEND_LIGHTER_COLOR 11
#define FOOTAGE_BLEND_OVERLAY       12
#define FOOTAGE_BLEND_SOFT_LIGHT    13
#define FOOTAGE_BLEND_HARD_LIGHT    14
#define FOOTAGE_BLEND_VIVID_LIGHT   15
#define FOOTAGE_BLEND_LINEAR_LIGHT  16
#define FOOTAGE_BLEND_PIN_LIGHT     17
#define FOOTAGE_BLEND_HARD_MIX      18
#define FOOTAGE_BLEND_DIFFERENCE    19
#define FOOTAGE_BLEND_EXCLUSION     20
#define FOOTAGE_BLEND_SUBTRACT      21
#define FOOTAGE_BLEND_DIVIDE        22
#define FOOTAGE_BLEND_HUE           23
#define FOOTAGE_BLEND_SATURATION    24
#define FOOTAGE_BLEND_COLOR         25
#define FOOTAGE_BLEND_LUMINOSITY    26

// Slot offsets from the pass's first slot (root_constants[2 + rc[2].w].y).
// FOOTAGE_SLOT_BACKGROUND is the target being composited over: the main
// post-composite frame (r11g11b10_float in HDR, r10g10b10a2_unorm in SDR) or
// auxiliary target 0x14765a540 on r8b = 1 mask/displacement passes.
#if FOOTAGE_TEX_SET == 0
#if FOOTAGE_USE_ENTITY_MASK
static const uint FOOTAGE_SLOT_MASK = 32u;
static const uint FOOTAGE_SLOT_ENTITY_MASK = 64u;
static const uint FOOTAGE_SLOT_COLOR = 96u;
static const uint FOOTAGE_SLOT_BACKGROUND = 128u;
static const uint FOOTAGE_SLOT_COLOR_RAMP = 160u;
static const uint FOOTAGE_SLOT_PARAMS = 192u;
#else
static const uint FOOTAGE_SLOT_MASK = 32u;
static const uint FOOTAGE_SLOT_COLOR = 64u;
static const uint FOOTAGE_SLOT_BACKGROUND = 96u;
static const uint FOOTAGE_SLOT_COLOR_RAMP = 128u;
static const uint FOOTAGE_SLOT_PARAMS = 160u;
#endif
#elif FOOTAGE_TEX_SET == 1
static const uint FOOTAGE_SLOT_MASK = 32u;
static const uint FOOTAGE_SLOT_BACKGROUND = 64u;
static const uint FOOTAGE_SLOT_COLOR = 96u;
static const uint FOOTAGE_SLOT_COLOR_RAMP = 128u;
static const uint FOOTAGE_SLOT_PARAMS = 160u;
#elif FOOTAGE_TEX_SET == 2
static const uint FOOTAGE_SLOT_MASK = 32u;
static const uint FOOTAGE_SLOT_LUMA = 64u;
static const uint FOOTAGE_SLOT_ALPHA = 96u;
static const uint FOOTAGE_SLOT_BACKGROUND = 128u;
static const uint FOOTAGE_SLOT_COLOR_RAMP = 160u;
static const uint FOOTAGE_SLOT_PARAMS = 192u;
#elif FOOTAGE_TEX_SET == 3
static const uint FOOTAGE_SLOT_MASK = 32u;
static const uint FOOTAGE_SLOT_Y = 64u;
static const uint FOOTAGE_SLOT_V = 96u;
static const uint FOOTAGE_SLOT_ALPHA = 128u;
static const uint FOOTAGE_SLOT_BACKGROUND = 160u;
static const uint FOOTAGE_SLOT_COLOR_RAMP = 192u;
static const uint FOOTAGE_SLOT_U = 224u;
static const uint FOOTAGE_SLOT_PARAMS = 256u;
#elif FOOTAGE_TEX_SET == 4
static const uint FOOTAGE_SLOT_MASK = 32u;
static const uint FOOTAGE_SLOT_I0 = 64u;
static const uint FOOTAGE_SLOT_CP = 96u;
static const uint FOOTAGE_SLOT_I1 = 128u;
static const uint FOOTAGE_SLOT_ALPHA = 160u;
static const uint FOOTAGE_SLOT_BACKGROUND = 192u;
static const uint FOOTAGE_SLOT_COLOR_RAMP = 224u;
static const uint FOOTAGE_SLOT_CT = 256u;
static const uint FOOTAGE_SLOT_PARAMS = 288u;
#endif

// Parameter-buffer byte offsets (SlotBuffer at FOOTAGE_SLOT_PARAMS).
static const uint FOOTAGE_PARAM_TINT = 80u;             // float4: rgb tint, a footage alpha scale
static const uint FOOTAGE_PARAM_UV_TRANSFORM = 96u;     // float4: xy scale, zw bias
static const uint FOOTAGE_PARAM_YUV_U_COEFFS = 128u;    // float3
static const uint FOOTAGE_PARAM_YUV_V_COEFFS = 144u;    // float3
static const uint FOOTAGE_PARAM_YUV_BIAS = 160u;        // float3
static const uint FOOTAGE_PARAM_YUV_Y_COEFFS = 176u;    // float3
static const uint FOOTAGE_PARAM_CTCP_SCALE_BIAS = 192u; // float4: xy Ct/Cp scale, zw Ct/Cp bias
static const uint FOOTAGE_PARAM_INTENSITY_SCALE = 208u; // float: scale on I0 + I1
static const uint FOOTAGE_PARAM_PLANE_UV_SCALES = 224u; // float4: xy luma/alpha UV scale, zw chroma UV scale
static const uint FOOTAGE_PARAM_INV_SCREEN_SIZE = 304u; // float4: zw inverse screen width/height
static const uint FOOTAGE_PARAM_LAYER_ADJUST = 320u;    // float4: x array slice, y opacity scale, z fg scale, w fg bias
static const uint FOOTAGE_PARAM_COLOR_RAMP_V = 336u;    // float: color-ramp V coordinate (> 0 enables remap)
static const uint FOOTAGE_PARAM_FLAGS = 384u;           // uint4: y channel mode (1=luma, 2=alpha), z invert, w Hable tone map
static const uint FOOTAGE_PARAM_MODE_SAMPLERS = 400u;   // uint4: x is_hdr, y footage sampler index, z background sampler index
static const uint FOOTAGE_PARAM_HDR_PARAMS = 416u;      // float4: z reference white (nits), w asuint HDR black-toe flag
static const uint FOOTAGE_PARAM_ENCODE_GAMMA22 = 432u;  // uint: SDR gamma-2.2 encode flag for hardware-sRGB TexSingleRGBA

static const uint SAMPLER_HEAP_SIZE = 2048u;
#if FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DISSOLVE
static const float TWO_PI = 6.2831854820251465f;
static const float INV_TWO_PI = 0.15915493667125702f;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_HUE || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SATURATION \
    || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_COLOR || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LUMINOSITY
static const float TWO_PI = 6.2831854820251465f;
static const float PI = 3.1415927410125732f;
static const float HALF_PI = 1.5707963705062866f;
static const float INV_PI = 0.31830987334251404f;
static const float HCL_LUMA_NORMALIZATION = 0.9425879120826721f;  // 1 / (2 * exp(3 / 100) - 1)
static const float HCL_GAMMA_LOG2E = 0.04328085109591484f;        // log2(e) * (3 / 100)
#endif

#if FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_HUE || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SATURATION \
    || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_COLOR || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LUMINOSITY

float3 ConvertRgbToHcl(float3 rgb) {
  float min_channel = min(rgb.r, min(rgb.g, rgb.b));
  float max_channel = max(rgb.r, max(rgb.g, rgb.b));
  float chroma = max_channel - min_channel;
  float hue_pi = 0.f;
  float chroma_weight = HCL_GAMMA_LOG2E;

  if (chroma != 0.f) {
    float delta_rg = rgb.r - rgb.g;
    float delta_gb = rgb.g - rgb.b;
    if (delta_rg == 0.f) {
      hue_pi = delta_gb < 0.f ? -0.5f : 0.5f;
    } else {
      float ratio = delta_gb / delta_rg;
      float abs_ratio = abs(ratio);
      float atan_arg = abs_ratio > 1.f ? (1.f / abs_ratio) : abs_ratio;
      float atan_arg_sq = atan_arg * atan_arg;
      float atan_poly = mad(mad(mad(mad(atan_arg_sq, 0.0208350997f, -0.0851330012f), atan_arg_sq, 0.180141002f), atan_arg_sq, -0.330299497f), atan_arg_sq, 0.999866009f);
      float angle = abs_ratio > 1.f ? mad(-atan_arg, atan_poly, HALF_PI) : (atan_arg * atan_poly);
      if (ratio < 0.f) angle = -angle;
      if (delta_rg < 0.f) angle += (delta_gb >= 0.f ? PI : -PI);
      hue_pi = angle * INV_PI;
    }
    chroma_weight *= min_channel / max_channel;
  }

  chroma_weight = exp2(chroma_weight);
  float hue = frac(mad(0.5f, hue_pi, -min(frac(hue_pi), frac(-hue_pi)) * (1.f / 6.f)));
  hue = hue >= 1.f ? 0.99999994f : hue;
  float luma = mad(chroma_weight, max_channel + min_channel, -min_channel) * HCL_LUMA_NORMALIZATION;
  return float3(hue, chroma_weight * chroma, luma);
}

float3 ConvertHclToRgb(float3 hcl, bool guard_denominators) {
  if (hcl.z == 0.f) return 0.f;

  float hue = hcl.x;
  float chroma = hcl.y;
  float luma = hcl.z * (1.f / HCL_LUMA_NORMALIZATION);
  float hue_offset = hue + min(frac(2.f * hue) * 0.25f, frac(-2.f * hue) * 0.125f);
  float turns = hue_offset - trunc(hue_offset);
  turns -= round(turns);
  float angle = turns * TWO_PI;
  float sin_angle = abs(turns) == 0.5f ? 0.f : sin(angle);
  float cos_angle = abs(turns) == 0.25f ? 0.f : cos(angle);
  float chroma_weight = exp2(HCL_GAMMA_LOG2E * mad(-chroma, guard_denominators ? (1.f / max(luma, 1e-6f)) : (1.f / luma), 1.f));
  float tangent = guard_denominators ? (sin_angle / (abs(cos_angle) < 1e-6f ? (cos_angle < 0.f ? -1e-6f : 1e-6f) : cos_angle)) : (sin_angle / cos_angle);
  float safe_tangent = guard_denominators && abs(tangent) < 1e-6f ? (tangent < 0.f ? -1e-6f : 1e-6f) : tangent;
  float hue_sector = 6.f * hue;

  float3 rgb;
  if (hue_sector <= 1.f) {
    rgb = float3(1.f, tangent / (1.f + tangent), 0.f);
  } else if (hue_sector <= 2.f) {
    float one_plus_tangent = 1.f + tangent;
    rgb = float3(one_plus_tangent * (1.f / safe_tangent), 1.f, 0.f);
  } else if (hue_sector <= 3.f) {
    rgb = float3(0.f, 1.f, 1.f + tangent);
  } else if (hue_sector <= 4.f) {
    rgb = float3(0.f, 1.f / (1.f + tangent), 1.f);
  } else if (hue_sector <= 5.f) {
    rgb = float3(1.f / (-safe_tangent), 0.f, 1.f);
  } else {
    rgb = float3(1.f, 0.f, -tangent);
  }

  float weight_denom = mad(2.f, chroma_weight, -1.f);
  float min_channel_base = (luma - chroma) * (guard_denominators ? (1.f / max(weight_denom, 1e-6f)) : (1.f / weight_denom));
  return mad(rgb, chroma * (1.f / chroma_weight), min_channel_base);
}

#endif

float3 ApplyFootageBlendMode(float3 foreground, float3 background, bool use_sdr_effects) {
#if FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_NORMAL || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DISSOLVE
  return foreground;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DARKEN
  return min(foreground, background);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_MULTIPLY
  return (use_sdr_effects ? max(foreground, 0.f) : foreground) * background;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_COLOR_BURN
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    return saturate(1.f - (1.f - background_sdr) * (1.f / max(foreground_sdr, 1e-6f))) + (background - background_sdr);
  }
  return mad(-(1.f - background), 1.f / foreground, 1.f);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LINEAR_BURN
  if (use_sdr_effects) return max(min(background, 0.f), background + foreground - 1.f);
  return background + foreground - 1.f;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DARKER_COLOR
  return ComputeBt709Luminance(foreground) < ComputeBt709Luminance(background) ? foreground : background;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LIGHTEN
  return max(foreground, background);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SCREEN
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    return saturate(1.f - (1.f - background_sdr) * (1.f - foreground_sdr)) + (background - background_sdr);
  }
  return mad(-(1.f - background), 1.f - foreground, 1.f);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_COLOR_DODGE
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    return saturate(background_sdr * (1.f / max(1.f - foreground_sdr, 1e-6f))) + (background - background_sdr);
  }
  return background * (1.f / (1.f - foreground));
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LINEAR_DODGE
  return background + (use_sdr_effects ? max(foreground, 0.f) : foreground);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LIGHTER_COLOR
  return ComputeBt709Luminance(foreground) > ComputeBt709Luminance(background) ? foreground : background;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_OVERLAY
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    float3 dark = 2.f * foreground_sdr * background_sdr;
    float3 light = mad(-2.f * (1.f - foreground_sdr), 1.f - background_sdr, 1.f);
    return saturate(select(background_sdr < 0.5f, dark, light)) + (background - background_sdr);
  }
  return select(background < 0.5f, foreground * (background + background), mad(-2.f * (1.f - foreground), 1.f - background, 1.f));
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SOFT_LIGHT
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    float3 dark = mad(background_sdr, mad(-2.f, foreground_sdr, 1.f), 2.f * foreground_sdr) * background_sdr;
    float3 light = mad(sqrt(background_sdr), mad(2.f, foreground_sdr, -1.f), (1.f - foreground_sdr) * (2.f * background_sdr));
    return saturate(select(foreground_sdr < 0.5f, dark, light)) + (background - background_sdr);
  }
  return select(foreground < 0.5f, mad(background, mad(-2.f, foreground, 1.f), foreground + foreground) * background, mad(sqrt(background), mad(2.f, foreground, -1.f), (1.f - foreground) * (background + background)));
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_HARD_LIGHT
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    float3 dark = 2.f * foreground_sdr * background_sdr;
    float3 light = mad(-2.f * (1.f - foreground_sdr), 1.f - background_sdr, 1.f);
    return saturate(select(foreground_sdr < 0.5f, dark, light)) + (background - background_sdr);
  }
  return select(foreground < 0.5f, foreground * (background + background), mad(-2.f * (1.f - foreground), 1.f - background, 1.f));
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_VIVID_LIGHT
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    float3 burn = mad(-(1.f - background_sdr), 1.f / max(foreground_sdr + foreground_sdr, 1e-6f), 1.f);
    float3 dodge = background_sdr * (1.f / max(mad(-2.f, foreground_sdr, 2.f), 1e-6f));
    return saturate(select(foreground_sdr < 0.5f, burn, dodge)) + (background - background_sdr);
  }
  return select(foreground < 0.5f, mad(-(1.f - background), 1.f / (foreground + foreground), 1.f), background * (1.f / mad(-2.f, foreground, 2.f)));
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LINEAR_LIGHT
  if (use_sdr_effects) return max(min(background, 0.f), background + mad(2.f, foreground, -1.f));
  return background + mad(2.f, foreground, -1.f);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_PIN_LIGHT
  return select(foreground < 0.5f, min(foreground + foreground, background), max(mad(2.f, foreground, -1.f), background));
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_HARD_MIX
  return select(background + mad(2.f, foreground, -1.f) < 0.5f, 0.f, 1.f);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DIFFERENCE
  return abs(foreground - background);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_EXCLUSION
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    return saturate(mad(-2.f * foreground_sdr, background_sdr, foreground_sdr + background_sdr)) + (background - background_sdr);
  }
  return mad(-2.f * foreground, background, foreground + background);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SUBTRACT
  if (use_sdr_effects) return max(min(background, 0.f), background - foreground);
  return background - foreground;
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DIVIDE
  if (use_sdr_effects) {
    float3 background_sdr = saturate(background);
    float3 foreground_sdr = saturate(foreground);
    return saturate(select(foreground_sdr > 0.f, background_sdr * (1.f / max(foreground_sdr, 1e-6f)), 0.f)) + (background - background_sdr);
  }
  return select(foreground > 0.f, background * (1.f / foreground), 0.f);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_HUE || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SATURATION \
    || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_COLOR || FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_LUMINOSITY
  float3 background_sdr = use_sdr_effects ? saturate(background) : background;
  float3 foreground_sdr = use_sdr_effects ? saturate(foreground) : foreground;
  float3 hcl_foreground = ConvertRgbToHcl(foreground_sdr);
  float3 hcl_background = ConvertRgbToHcl(background_sdr);
#if FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_HUE
  float3 blended = ConvertHclToRgb(float3(hcl_foreground.x, hcl_background.y, hcl_background.z), use_sdr_effects);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_SATURATION
  float3 blended = ConvertHclToRgb(float3(hcl_background.x, hcl_foreground.y, hcl_background.z), use_sdr_effects);
#elif FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_COLOR
  float3 blended = ConvertHclToRgb(float3(hcl_foreground.x, hcl_foreground.y, hcl_background.z), use_sdr_effects);
#else
  float3 blended = ConvertHclToRgb(float3(hcl_background.x, hcl_background.y, hcl_foreground.z), use_sdr_effects);
#endif
  return use_sdr_effects ? (saturate(blended) + (background - background_sdr)) : blended;
#endif
}

float4 main(
    precise noperspective float4 sv_position : SV_Position,
    linear float2 uv : TEXCOORD0,
    linear float2 mask_uv : TEXCOORD4
#if FOOTAGE_TEX_SET == 4
    , linear float4 hable_params_a : TEXCOORD1,
    linear float4 hable_params_b : TEXCOORD2,
    linear float4 hable_exposure : TEXCOORD3
#endif
) : SV_Target {
  // postfx_footage reads its slot base from .y of the row picked by root word 11.
  uint slot = root_constants[2u + root_constants[2].w].y;
  SlotBuffer params = LoadSlotBuffer(slot + FOOTAGE_SLOT_PARAMS);

  float4 tint = params.Float4(FOOTAGE_PARAM_TINT);
  float4 uv_transform = params.Float4(FOOTAGE_PARAM_UV_TRANSFORM);
  float4 layer_adjust = params.Float4(FOOTAGE_PARAM_LAYER_ADJUST);
  float color_ramp_v = params.Float(FOOTAGE_PARAM_COLOR_RAMP_V);
  uint4 mode_samplers = params.Uint4(FOOTAGE_PARAM_MODE_SAMPLERS);
  bool is_hdr = mode_samplers.x != 0u;
  SamplerState footage_sampler = SamplerDescriptorHeap[min(mode_samplers.y, SAMPLER_HEAP_SIZE - 1u)];
  SamplerState background_sampler = SamplerDescriptorHeap[min(mode_samplers.z, SAMPLER_HEAP_SIZE - 1u)];

#if FOOTAGE_TEX_SET == 0
  float2 footage_uv = mad(uv_transform.xy, uv, uv_transform.zw);
  Texture2D<float4> footage_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_COLOR)];
  float4 footage_sample = footage_texture.SampleLevel(footage_sampler, footage_uv, 0.f);
  float sampled_alpha = footage_sample.a;
#elif FOOTAGE_TEX_SET == 1
  float2 footage_uv = mad(uv_transform.xy, uv, uv_transform.zw);
  Texture2DArray<float4> footage_array_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_COLOR)];
  float4 footage_sample = footage_array_texture.SampleLevel(footage_sampler, float3(footage_uv, round(layer_adjust.x)), 0.f);
  float sampled_alpha = footage_sample.a;
#else
  float4 plane_uv_scales = params.Float4(FOOTAGE_PARAM_PLANE_UV_SCALES);
  float2 luma_uv = mad(uv_transform.xy, uv * plane_uv_scales.xy, uv_transform.zw);
  Texture2D<float4> alpha_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_ALPHA)];
  float sampled_alpha = alpha_plane_texture.Sample(footage_sampler, luma_uv).r;
#endif

  Texture2D<float4> mask_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_MASK)];
  float mask = mask_texture.SampleLevel(s0, mask_uv, 0.f).r;
  float footage_alpha = tint.a * sampled_alpha;

#if FOOTAGE_BLEND_MODE == FOOTAGE_BLEND_DISSOLVE
  precise float angle = mad(23.140695571899414f, uv.x, 2.665144205093384f * uv.y);
  precise float scaled_turns = angle * INV_TWO_PI;
  precise float turns = mad(angle, INV_TWO_PI, -trunc(scaled_turns));
  turns -= round(turns);
  precise float noise_cos = abs(turns) == 0.25f ? 0.f : cos(turns * TWO_PI);
  precise float noise = min(frac(127507.f * noise_cos), 0.99999994f);
  float blend_alpha = (layer_adjust.y * footage_alpha >= noise ? footage_alpha : 0.f) * mask;
#else
  float blend_alpha = layer_adjust.y * footage_alpha * mask;
#endif

  bool is_visible = blend_alpha > 0.f;

  float4 hdr_params = params.Float4(FOOTAGE_PARAM_HDR_PARAMS);
  float reference_white = hdr_params.z;
  bool apply_hdr_black_toe = asuint(hdr_params.w) != 0u;
  // Require reference_white > 1 so r8b=1 draws with white <= 1 (e.g. auxiliary mask/displacement target 0x14765a540) stay vanilla.
  bool use_sdr_effects = (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA) && is_hdr && (reference_white > 1.f);

#if FOOTAGE_TEX_SET == 0
  float3 foreground = footage_sample.rgb;
  bool encode_gamma22 = params.Uint(FOOTAGE_PARAM_ENCODE_GAMMA22) != 0u;
  if (encode_gamma22) {
    foreground = pow(foreground, 0.454545438f);  // 1 / 2.2
  } else if (use_sdr_effects) {
    foreground = pow(max(0.f, foreground), 0.454545438f);
  }
#elif FOOTAGE_TEX_SET == 1
  float3 foreground = footage_sample.rgb;
#elif FOOTAGE_TEX_SET == 2
  Texture2D<float4> luma_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_LUMA)];
  float3 foreground = luma_plane_texture.Sample(footage_sampler, luma_uv).r.xxx;
#elif FOOTAGE_TEX_SET == 3
  float2 chroma_uv = mad(uv_transform.xy, uv * plane_uv_scales.zw, uv_transform.zw);
  Texture2D<float4> y_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_Y)];
  Texture2D<float4> u_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_U)];
  Texture2D<float4> v_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_V)];
  float y = y_plane_texture.Sample(footage_sampler, luma_uv).r;
  float u = u_plane_texture.Sample(footage_sampler, chroma_uv).r;
  float v = v_plane_texture.Sample(footage_sampler, chroma_uv).r;
  float3 foreground = params.Float3(FOOTAGE_PARAM_YUV_Y_COEFFS) * y
      + params.Float3(FOOTAGE_PARAM_YUV_U_COEFFS) * u
      + params.Float3(FOOTAGE_PARAM_YUV_V_COEFFS) * v
      + params.Float3(FOOTAGE_PARAM_YUV_BIAS);
#elif FOOTAGE_TEX_SET == 4
  float2 chroma_uv = mad(uv_transform.xy, uv * plane_uv_scales.zw, uv_transform.zw);
  Texture2D<float4> intensity0_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_I0)];
  Texture2D<float4> intensity1_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_I1)];
  Texture2D<float4> ct_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_CT)];
  Texture2D<float4> cp_plane_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_CP)];
  float4 ctcp_scale_bias = params.Float4(FOOTAGE_PARAM_CTCP_SCALE_BIAS);
  float intensity_sum = intensity0_plane_texture.Sample(footage_sampler, luma_uv).r
      + intensity1_plane_texture.Sample(footage_sampler, luma_uv).r;
  float ictcp_i = params.Float(FOOTAGE_PARAM_INTENSITY_SCALE) * intensity_sum;
  float ictcp_ct = mad(ctcp_scale_bias.x, ct_plane_texture.Sample(footage_sampler, chroma_uv).r, ctcp_scale_bias.z);
  float ictcp_cp = mad(ctcp_scale_bias.y, cp_plane_texture.Sample(footage_sampler, chroma_uv).r, ctcp_scale_bias.w);

  float3 lms_prime = max(0.f, float3(
      mad(0.111029625f, ictcp_cp, mad(0.00860903692f, ictcp_ct, ictcp_i)),
      mad(-0.111029625f, ictcp_cp, mad(-0.00860903692f, ictcp_ct, ictcp_i)),
      mad(-0.320627183f, ictcp_cp, mad(0.560031354f, ictcp_ct, ictcp_i))));
  float3 pq_power = pow(lms_prime, 0.0126833133f);  // 1 / 78.84375
  float3 lms = pow(abs(max(0.f, pq_power - 0.8359375f) / mad(-18.6875f, pq_power, 18.8515625f)), 6.27739477f);  // 1 / 0.159301758

  // ITU-R BT.2100 LMS to linear BT.2020 * 125 (1.0 = 80 nits, 125.0 = 10000 nits).
  float3 foreground = float3(
      mad(8.7306776f, lms.z, mad(429.575836f, lms.x, -313.306519f * lms.y)),
      mad(-24.0338612f, lms.z, mad(247.950058f, lms.y, -98.9161987f * lms.x)),
      mad(140.607956f, lms.z, mad(-12.3642139f, lms.y, -3.24373746f * lms.x)));

  if (params.Uint4(FOOTAGE_PARAM_FLAGS).w != 0u) {
    float3 hable_input = max(0.f, foreground * hable_exposure.x);
    foreground = saturate(mad(mad(mad(hable_input, hable_params_a.x, hable_params_b.x), hable_input, hable_params_b.y), 1.f / mad(mad(hable_input, hable_params_a.x, hable_params_a.y), hable_input, hable_params_b.z), -hable_params_b.w) * hable_params_a.z);
  }
#endif

  foreground = max(0.f, mad(layer_adjust.z, foreground, layer_adjust.w));

#if FOOTAGE_TEX_SET == 2
  float color_ramp_u = foreground.r;
#else
  float color_ramp_u = ComputeBt709Luminance(foreground);
#endif
  Texture2D<float4> color_ramp_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_COLOR_RAMP)];
  float3 color_ramp_sample = color_ramp_texture.Sample(footage_sampler, float2(color_ramp_u, color_ramp_v)).rgb;
  foreground = (color_ramp_v > 0.f ? color_ramp_sample : foreground) * tint.rgb;

  if (is_hdr && !use_sdr_effects) {
    if (apply_hdr_black_toe) {
      float3 toe = saturate((foreground - (1.f / 255.f)) * (255.f / 63.f));
      foreground *= toe * toe * mad(-2.f, toe, 3.f);
    }
    foreground *= reference_white;
  } else if (use_sdr_effects) {
#if FOOTAGE_TEX_SET == 4
    if (apply_hdr_black_toe) {
      float3 toe = saturate((foreground - (1.f / 255.f)) * (255.f / 63.f));
      foreground *= toe * toe * mad(-2.f, toe, 3.f);
    }
    foreground = renodx::color::gamma::EncodeSafe(renodx::color::bt709::from::BT2020(foreground), 2.4f);
#endif
  }

  uint4 flags = params.Uint4(FOOTAGE_PARAM_FLAGS);
  if (flags.y == 1u) {
    foreground = mad(0.0721f, foreground.b, mad(0.2125f, foreground.r, 0.7154f * foreground.g)).xxx;
  } else if (flags.y == 2u) {
    foreground = footage_alpha.xxx;
  }
  if (flags.z != 0u) foreground = 1.f - foreground;

  float2 screen_uv = sv_position.xy * params.Float4(FOOTAGE_PARAM_INV_SCREEN_SIZE).zw;
  Texture2D<float4> background_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_BACKGROUND)];
  float3 raw_background = background_texture.Sample(background_sampler, screen_uv).rgb;
  float3 background = raw_background;

  if (use_sdr_effects) {
    background = EncodeForSdrEffects(background);
  } else if (is_hdr) {
    foreground = ApplyReinhard(foreground, reference_white);
    background = ApplyReinhard(background, reference_white);
  }

  float3 blended_color = mad(ApplyFootageBlendMode(foreground, background, use_sdr_effects) - background, blend_alpha, background);

  if (use_sdr_effects) {
    blended_color = DecodeFromSdrEffects(blended_color);
  } else if (is_hdr) {
    blended_color = InvertReinhard(blended_color, reference_white);
  }

#if FOOTAGE_USE_ENTITY_MASK
  Texture2D<float4> entity_mask_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + FOOTAGE_SLOT_ENTITY_MASK)];
  float entity_mask = entity_mask_texture.SampleLevel(s0, screen_uv, 0.f).g;
  if (entity_mask != 1.f) blended_color = raw_background;
#endif

  if (!is_visible) discard;
  return float4(blended_color, 1.f);
}

#endif  // SRC_GAMES_GTA6_FOOTAGE_POSTFX_FOOTAGE_HLSLI_
