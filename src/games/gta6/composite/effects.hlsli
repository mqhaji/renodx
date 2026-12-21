#ifndef SRC_GAMES_GTA6_COMPOSITE_EFFECTS_HLSLI_
#define SRC_GAMES_GTA6_COMPOSITE_EFFECTS_HLSLI_

#include "../post.hlsli"

// The vignette and film grain, which the post composite and the late
// composite both run, and the SDR encoding RenoDX's tone mappers run them in.

float ComputeBt709Luminance(float3 color) {
  return mad(0.0722f, color.b, mad(0.2126f, color.r, 0.7152f * color.g));
}

// x / (white + x) and its inverse.
float3 ApplyReinhard(float3 color, float white) {
  return color * (1.f / (white + color));
}

float3 InvertReinhard(float3 color, float white) {
  return white * color * (1.f / max(1e-6f, 1.f - color));
}

static const float FILM_GRAIN_OFFSETS[8] = { 0.07f, 0.11f, 0.13f, 0.17f, 0.19f, 0.23f, 0.29f, 0.31f };

// frac(sin(dot(p, (25.9796, 156.466))) * 43758.5469), with the sine in turns
// reduced to -0.5..0.5 as the console computes it: the hash amplifies any
// rounding difference.
float ComputeSineHash(float2 p) {
  precise float angle = mad(25.97960090637207f, p.x, 156.46600341796875f * p.y);
  precise float turns = mad(angle, 0.15915493667125702f, -trunc(angle * 0.15915493667125702f));
  turns -= round(turns);
  precise float sine = abs(turns) == 0.5f ? 0.f : sin(turns * 6.2831854820251465f);
  return min(frac(43758.546875f * sine), 0.99999994f);
}

// BT.709 at gamma 2.4 with 1 at Game Brightness, as SDR's effects see it.
float3 EncodeForSdrEffects(float3 ap1_nits) {
  return renodx::color::gamma::EncodeSafe(mul(renodx::color::AP1_TO_BT709_MAT, ap1_nits) / RENODX_DIFFUSE_WHITE_NITS, 2.4f);
}

// Back to linear AP1 nits. The SDR tone mapper clamps to 0..1 first, as SDR's
// unorm target does.
float3 DecodeFromSdrEffects(float3 encoded) {
  if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_SDR) encoded = saturate(encoded);
  return mul(renodx::color::BT709_TO_AP1_MAT, renodx::color::gamma::DecodeSafe(encoded, 2.4f) * RENODX_DIFFUSE_WHITE_NITS);
}

// An ellipse into a 1D ramp, blended toward a color, on x / (white + x)
// when white is above 1. The game's HDR sets white to 0.1 times its
// paper-white reference in nits; SDR sets 0, which the SDR effects follow.
float3 ApplyVignette(float3 color, SlotBuffer params, uint ramp_slot, SamplerState ramp_sampler, float2 uv, bool use_sdr_effects) {
  float4 vignette = params.Float4(544);  // xyz: color, w: strength
  if (asint(vignette.w) != 0) {
    Texture1D<float4> vignette_texture = ResourceDescriptorHeap[GetSlotDescriptor(ramp_slot)];
    float amount = vignette.w * vignette_texture.Sample(ramp_sampler, saturate(ComputeVignetteDistance(params, 528u, uv, 1.f))).w;
    if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA && RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_SDR) {
      amount *= RENODX_VIGNETTE_STRENGTH;
    }
    float white = params.Float4(576).z;
    bool use_compression = white > 1.f && !use_sdr_effects;
    float3 target = vignette.rgb;
    if (use_compression) {
      color = ApplyReinhard(color, white);
      target = clamp(target, 0.f, 0.5f);
    }
    color = mad(target - color, amount, color);
    if (use_compression) color = InvertReinhard(color, white);
  }
  return color;
}

// Eight sine hashes of the moving screen position, averaged, then blended
// in additively, as soft light or as overlay, optionally on x / (white + x).
// The game's HDR turns that compression on with the peak in nits as white and
// scales the strength by 0.5 (soft light, overlay) or 0.05 (additive); SDR
// does neither, and the SDR effects follow SDR.
float3 ApplyFilmGrain(float3 color, SlotBuffer params, float2 uv, bool use_sdr_effects) {
  float4 film = params.Float4(144);  // x: on, y: compression white, z: soft light, w: overlay
  if (asint(film.x) != 0) {
    float4 film_noise = params.Float4(112);  // x: time, z: offset, w: tiling
    float4 film_blend = params.Float4(128);  // x: strength, y: less in highlights, z: compress, w: blend (else grain only)
    float2 position = film_noise.w * uv;
    precise float sum = 0.f;
    [unroll]
    for (uint i = 0; i < 8u; ++i) {
      sum += ComputeSineHash(mad(FILM_GRAIN_OFFSETS[i], film_noise.x, position));
    }
    float film_grain = saturate(mad(0.125f, sum, film_noise.z));

    if (asint(film_blend.w) == 0) {
      color = film_grain;
    } else {
      bool has_hdr_params = asint(film_blend.z) != 0;
      bool use_compression = has_hdr_params && !use_sdr_effects;
      bool use_blend_mode = asint(film.z) != 0 || asint(film.w) != 0;
      float strength = has_hdr_params && use_sdr_effects ? film_blend.x / (use_blend_mode ? 0.5f : 0.05f) : film_blend.x;
      if (use_compression) color = ApplyReinhard(color, film.y);
      if (asint(film_blend.y) != 0) {
        float bt709 = ComputeBt709Luminance(color);
        film_grain = mad(bt709 * bt709 * (-0.5f * film_grain), bt709, film_grain);
      }
      if (asint(film.z) != 0) {
        // RenoDX's tone mappers make it odd around 0, so channels outside
        // BT.709 keep their sign; the game's square root gives NaN there.
        bool keep_sign = RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA;
        float3 dark = color * mad(1.f - 2.f * film_grain, keep_sign ? abs(color) : color, 2.f * film_grain);
        float3 root = keep_sign ? renodx::math::SignSqrt(color) : sqrt(color);
        float3 light = mad(root, 2.f * film_grain - 1.f, color * (2.f * (1.f - film_grain)));
        color = mad(strength, (film_grain < 0.5f ? dark : light) - color, color);
      } else if (asint(film.w) != 0) {
        float3 dark = color * (2.f * film_grain);
        float3 light = mad(-2.f * (1.f - color), 1.f - film_grain, 1.f);
        color = mad(strength, select(color < 0.5f, dark, light) - color, color);
      } else {
        color = max(0.025f * color, strength * (film_grain - 0.5f) + color);
      }
      if (use_compression) color = InvertReinhard(color, film.y);
    }
  }
  return color;
}

#endif  // SRC_GAMES_GTA6_COMPOSITE_EFFECTS_HLSLI_
