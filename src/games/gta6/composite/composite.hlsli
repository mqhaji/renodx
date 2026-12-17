#ifndef SRC_GAMES_GTA6_COMPOSITE_COMPOSITE_HLSLI_
#define SRC_GAMES_GTA6_COMPOSITE_COMPOSITE_HLSLI_

// The post composite (PS_Composite*): turns the lit scene into the tone-mapped
// frame. Scene, screen tint and masked blend, scene scale, then either the
// legacy path (per-pixel exposure and a filmic curve, encoded to sRGB) or the
// LUT path (local exposure, bloom, contrast, curves, the grading LUT, depth
// and mask LUT blends, the tone-map LUT). Then vignette, night shift, screen
// overlay and dither. Alpha is the frame's luminance.
//
// The SDR and RenoDX tone mappers run the effects after the tone-map LUT on
// SDR's values, BT.709 encoded at gamma 2.4 with 1 at Game Brightness, and
// write the frame back in linear AP1 nits, which the float targets hold more
// finely. The SDR tone mapper clamps to 0..1 first, as SDR's unorm target does.
//
// Each variant sets:
//   COMPOSITE_NMB: 1 composites the NMB layer (premultiplied) over the scene.
//   COMPOSITE_NOISE: 1 adds the texture grain and the procedural film grain.
//   COMPOSITE_ROW_2: 1 reads the slots from root row 2; else word 10 picks
//     the row, counted from row 2.
//
// Slots from the pass's first slot: 0 exposure weights, 32 filmic curve,
// 96 LUT blends, 128 exposure, 160 vignette, 192 masked LUT, 256 exposure
// image, 320 NMB layer, 448 exposure curve, 576 grading LUT, 608 grain,
// 704 curves, 768 depth LUT, 928 blurred luminance, 992 tone-map LUT,
// 1024 depth, 1056 overlay, 1120 LUT mask, 1152 blend image, 1184 local
// exposure grid, 1216 scene, 1248 bloom, 1280 output flags, 1312 bloom
// jitter, 1344 parameters. From the frame's slot: 128 scene scale, 192 frame
// index, 672 blue noise.

#include "../post.hlsli"
#include "../quasilog.hlsli"

SamplerState s1 : register(s1);
SamplerState s2 : register(s2);

// The grading LUT (33^3) takes quasilog::Encode scaled to texel centers,
// folded into one mad on log2(x + black + 1e-7). The constants are the game's
// rounding: a different last bit moves texels in the LUT's filtering.
static const float GRADE_LUT_BLACK = 0.00310505204834044f;  // QUASI_LOG_BLACK + 1e-7
static const float GRADE_LUT_SCALE = 0.06926407665f;        // 32 / 33 / QUASI_LOG_STOPS
static const float GRADE_LUT_OFFSET = 0.592205286f;

float3 ComputeLutCoordinate(float3 code, float size) {
  return mad((size - 1.f) * (1.f / size), code, 0.5f * (1.f / size));
}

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

// The game's HDR gives the white point of x / (white + x) in nits. When the
// effects run on SDR-encoded values (gamma 2.4, 1 at Game Brightness), the
// white point is encoded the same way.
float EncodeWhiteForEffects(float white_nits, bool use_sdr_effects) {
  return use_sdr_effects ? pow(white_nits / RENODX_DIFFUSE_WHITE_NITS, 1.f / 2.4f) : white_nits;
}

// Exposure in EV that brings a luminance to the target, then limited and
// compressed. The target is either a fit (P896, P912) or, with P1040, a key
// over the luminance plus a gain times a fixed value or a curve of that EV.
float ComputeExposureFromLuminance(float luminance, bool use_key, SlotBuffer params, Texture1D<float4> curve) {
  float ev;
  if (!use_key) {
    float4 fit = params.Float4(896);
    ev = mad(fit.y, log(fit.w + luminance), fit.z + mad(params.Float(912), luminance, -10.f));
  } else {
    float4 key = params.Float4(1024);          // x: key, y: gain, z: fixed value, w: use the fixed value
    float4 curve_range = params.Float4(1008);  // xy: input, zw: output
    ev = log2(key.x * (1.f / max(1e-6f, luminance)));
    float value = key.z;
    if (asint(key.w) == 0) {
      float input = (clamp(ev, curve_range.x, curve_range.y) - curve_range.x) * (1.f / (curve_range.y - curve_range.x));
      value = clamp(curve.SampleLevel(s1, input, 0.f).x, curve_range.z, curve_range.w);
    }
    ev = mad(key.y, value, ev);
  }
  float4 limits = params.Float4(1056);  // xy: range, z: offset, w: compression
  ev = clamp(ev, limits.x, limits.y);
  return clamp(limits.z + mad(limits.w * abs(ev), (float)sign(ev), ev), limits.x, limits.y);
}

// A depth window for the LUT blends: rises from `start`, falls after `end`,
// plus a bias.
float ComputeDepthWeight(SlotBuffer blends, uint offset, float depth) {
  float start = blends.Float(offset);
  float rise = blends.Float(offset + 4u);
  float end = blends.Float(offset + 8u);
  float fall = blends.Float(offset + 12u);
  float bias = blends.Float(offset + 16u);
  return saturate((end > depth ? saturate((depth - start) * rise) : saturate(1.f - fall * (depth - end))) + bias);
}

#if COMPOSITE_NOISE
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
#endif

float4 main(
    precise noperspective float4 SV_Position: SV_Position,
    linear float4 TEXCOORD: TEXCOORD,
    linear float TEXCOORD1: TEXCOORD1) : SV_Target {
#if COMPOSITE_ROW_2
  uint4 row = root_constants[2];
#else
  uint4 row = root_constants[2u + root_constants[2].z];
#endif
  uint slot = row.y;
  uint frame_slot = row.x;

  // TEXCOORD.xy is the UV, TEXCOORD.z the exposure as a scale and TEXCOORD1
  // the same exposure in EV, from the vertex shader.
  float2 uv = TEXCOORD.xy;
  uint2 pixel = uint2(SV_Position.xy);
  SlotBuffer params = LoadSlotBuffer(slot + 1344u);
  Texture2D<float4> exposure_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 128u)];
  float scale = LoadParamBuffer(frame_slot + 128u).Float(0);
  uint noise_slice = LoadParamBuffer(frame_slot + 192u).Uint(1520) & 31u;
  Texture2DArray<float4> noise_texture = ResourceDescriptorHeap[GetSlotDescriptor(frame_slot + 672u)];
  bool use_luts = asint(params.Float4(1296).y) != 0;

  // --- Scene ---
  Texture2D<float4> scene_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1216u)];
  float3 color = scene_texture.Sample(s1, uv).rgb;
#if COMPOSITE_NMB
  Texture2D<float4> nmb_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 320u)];
  float4 nmb = nmb_texture.SampleLevel(s2, uv, 0.f);
  color = mad(1.f - nmb.a, color, nmb.rgb);
#endif
  color *= ComputeScreenTintDown(params, 592u, exposure_texture.Load(int3(2, 0, 0)).rgb, uv.y, 1.f);
  color *= ComputeScreenTintAcross(params, 592u, exposure_texture.Load(int3(3, 0, 0)).rgb, uv.x, 1.f);

  // The ellipse mask feeds the image blend and the spot tint.
  float4 spot_tint = params.Float4(608);  // xyz: tint, w: strength
  float ellipse = asint(spot_tint.w) != 0 ? ComputeEllipseMask(ComputeEllipseDistance(params, 592u, uv, 1.f)) * spot_tint.w : 0.f;

  float4 blend_weights = params.Float4(80);
  if (asint(blend_weights.x) != 0) {
    Texture2D<float4> blend_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1152u)];
    float3 blend = blend_texture.Sample(s1, uv).rgb;
    color = mad(blend - color, saturate(mad(saturate(ellipse), blend_weights.y, blend_weights.x)), color);
  }

  color *= scale;
  float luminance = ComputeExposureLuminance(color);

#if COMPOSITE_NOISE
  // Grain from a tiling texture, scaled by luminance.
  float4 grain = params.Float4(96);  // xy: offset, z: strength, w: tiling
  Texture2D<float4> grain_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 608u)];
  float2 grain_uv = min(frac(mad(grain.w, float2(1.6f, 0.9f) * uv, grain.xy)), 0.99999994f);
  float grain_noise = (grain_texture.Sample(s1, grain_uv).w - 0.5f) * luminance;
  color = max(0.5f * color, mad(grain.z, grain_noise, color));
#endif

  if (asint(spot_tint.w) != 0) {
    color = mad(mad(spot_tint.rgb, color, -color), ellipse, color);
  }

  if (!use_luts) {
    // --- Legacy: per-pixel exposure and a filmic curve ---
    float exposure = TEXCOORD.z;
    bool use_key = asint(params.Float(1040)) != 0;
    float2 weights = params.Float4(992).zw;
    if (use_key) {
      Buffer<float4> weights_buffer = ResourceDescriptorHeap[GetSlotDescriptor(slot)];
      weights = weights_buffer[0].xy;
    }
    weights = saturate(weights);
    if (any(weights != 0.f)) {
      // Blend from the vertex shader's EV toward the exposure image's, then
      // toward this pixel's.
      Texture2D<float4> image_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 256u)];
      Texture1D<float4> curve = ResourceDescriptorHeap[GetSlotDescriptor(slot + 448u)];
      float2 image_range = params.Float4(1072).yz;
      float image = clamp(ComputeExposureLuminance(scale * image_texture.Sample(s1, uv).rgb), image_range.x, image_range.y);
      float ev = mad(weights.x, ComputeExposureFromLuminance(image, use_key, params, curve) - TEXCOORD1, TEXCOORD1);
      ev = mad(weights.y, ComputeExposureFromLuminance(luminance, use_key, params, curve) - ev, ev);
      exposure = exp2(ev);
    }

    Buffer<float4> filmic = ResourceDescriptorHeap[GetSlotDescriptor(slot + 32u)];
    float4 a = filmic[0];
    float4 b = filmic[1];
    float3 x = max(0.f, color * exposure);
    color = saturate(mad(mad(mad(x, a.x, b.x), x, b.y), 1.f / mad(mad(x, a.x, a.y), x, b.z), -b.w) * a.z);
  } else {
    // --- Local exposure ---
    // The grid holds each tile's average log luminance per luminance bin;
    // the blurred texture is the fallback where a bin is empty. The scene
    // moves toward mid grey by the contrast below or above it, and keeps the
    // detail around that average.
    float local_exposure = 1.f;
    float4 local = params.Float4(960);  // x: on, y/z: contrast below/above mid grey, w: detail
    if (asint(local.x) != 0) {
      float2 range = exposure_texture.Load(int3(4, 0, 0)).yz;
      float log_exposure = log2(TEXCOORD.z);
      float log_luminance = log2(1e-8f + luminance);
      float log_min = log2(1e-8f + range.x);
      float log_max = log2(1e-8f + range.y);
      float bin = mad(0.96875f * (log_luminance - log_min), 1.f / max(1e-8f, log_max - log_min), 0.015625f);
      Texture3D<float4> grid_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1184u)];
      Texture2D<float4> blurred_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 928u)];
      float2 cell = grid_texture.Sample(s1, float3(uv, bin)).xy;
      float blurred = blurred_texture.Sample(s1, uv).x;
      float average = cell.y < 0.001f ? blurred : cell.x * (1.f / cell.y);
      float log_scene = log_exposure + log_luminance;
      float base = mad(params.Float(976), blurred - average, average + log_exposure);
      float from_grey = base - log2(QUASI_LOG_GREY);
      float contrast = from_grey > 0.f ? local.z : local.y;
      local_exposure = exp2(mad(contrast, from_grey, mad(local.w, log_scene - base, log2(QUASI_LOG_GREY) - log_scene)));
    }

    // --- Bloom, jittered by blue noise ---
    float4 bloom_params = params.Float4(64);  // x: strength, y: jitter
    float2 jitter = LoadSlotBuffer(slot + 1312u).Float2(64) * bloom_params.y;
    float2 noise = float2(SampleBlueNoise(noise_texture, pixel, noise_slice, false), SampleBlueNoise(noise_texture, pixel.yx, noise_slice, false));
    Texture2D<float4> bloom_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1248u)];
    float3 bloom = scale * bloom_texture.Sample(s2, mad(jitter, noise, uv)).rgb;
    color = max(0.f, mad(bloom_params.x, bloom, local_exposure * color) * TEXCOORD.z);

    // --- Contrast around a pivot ---
    float4 lut_params = params.Float4(1312);  // x: pivot, y: contrast on, z: tone-map LUT size
    if (asint(lut_params.y) != 0) {
      color = lut_params.x * exp2(params.Float4(1296).w * log2(color * (1.f / lut_params.x)));
    }

    // --- Per-channel curves, extended linearly past their range ---
    float4 curves = params.Float4(1280);  // x: on, y/z: input scale and offset
    if (asint(curves.x) != 0) {
      float4 ends = params.Float4(1328);  // x/y: range, z/w: values at the ends
      float2 slopes = params.Float2(1344);
      Texture1D<float4> curve_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 704u)];
      [unroll]
      for (uint i = 0; i < 3u; ++i) {
        if (color[i] < ends.x) {
          color[i] = mad(slopes.x, color[i] - ends.x, ends.z);
        } else if (color[i] > ends.y) {
          color[i] = mad(slopes.y, color[i] - ends.y, ends.w);
        } else {
          color[i] = curve_texture.SampleLevel(s1, mad(curves.y, color[i], curves.z), 0.f).x;
        }
      }
    }

    // --- Grading LUT, then LUTs blended in by depth and by a mask ---
    Texture3D<float4> grading_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 576u)];
    float3 code = grading_lut.SampleLevel(s1, mad(log2(color + GRADE_LUT_BLACK), GRADE_LUT_SCALE, GRADE_LUT_OFFSET), 0.f).rgb;

    SlotBuffer blends = LoadParamBuffer(slot + 96u);
    if (asint(blends.Uint(0)) >= 1) {
      Texture2D<float4> depth_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1024u)];
      float4 depth_params = params.Float4(0);
      float depth = depth_params.z * (1.f / (depth_params.w + 1.f - depth_texture.SampleLevel(s0, uv, 0.f).x));

      Texture3D<float4> depth_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 768u)];
      float3 depth_code = depth_lut.SampleLevel(s1, ComputeLutCoordinate(code, 33.f), 0.f).rgb;
      code = mad(depth_code - code, ComputeDepthWeight(blends, 16u, depth), code);

      Texture3D<float4> masked_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 192u)];
      Texture2D<float4> mask_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1120u)];
      float3 masked_code = masked_lut.SampleLevel(s1, ComputeLutCoordinate(code, 33.f), 0.f).rgb;
      float mask = ComputeBt709Luminance(mask_texture.Sample(s1, uv).rgb);
      code = mad((masked_code - code) * ComputeDepthWeight(blends, 36u, depth), mask, code);
    }

    // RenoDX's tone mappers blend the graded color toward the ungraded one in linear.
    if (RENODX_TONE_MAP_TYPE != renodx::draw::TONE_MAP_TYPE_VANILLA && RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_SDR) {
      code = quasilog::Encode(lerp(color, quasilog::Decode(code), RENODX_COLOR_GRADE_STRENGTH));
    }

    // --- Tone-map LUT ---
    // Same shaper; the game decodes the code and encodes it again, which only
    // floors codes far below black.
    Texture3D<float4> tonemap_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 992u)];
    float3 tonemap_code = mad(1.f / QUASI_LOG_STOPS, log2(mad(QUASI_LOG_GREY, exp2(QUASI_LOG_STOPS * (code - QUASI_LOG_GREY_CODE)), 1e-7f)),
                              QUASI_LOG_GREY_CODE - log2(QUASI_LOG_GREY) / QUASI_LOG_STOPS);
    color = tonemap_lut.SampleLevel(s1, ComputeLutCoordinate(tonemap_code, lut_params.z), 0.f).rgb;
  }

  bool use_sdr_effects = use_luts && RENODX_TONE_MAP_TYPE != renodx::draw::TONE_MAP_TYPE_VANILLA;
  if (use_sdr_effects) {
    color = renodx::color::gamma::EncodeSafe(mul(renodx::color::AP1_TO_BT709_MAT, color) / RENODX_DIFFUSE_WHITE_NITS, 2.4f);
  }

  // --- Vignette: an ellipse into a 1D ramp, blended toward a color ---
  // With a white above 1 the blend runs on x / (white + x).
  float4 vignette = params.Float4(544);  // xyz: color, w: strength
  if (asint(vignette.w) != 0) {
    Texture1D<float4> vignette_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 160u)];
    float amount = vignette.w * vignette_texture.Sample(s1, saturate(ComputeEllipseDistance(params, 528u, uv, 1.f))).w;
    float white = params.Float4(576).z;
    float compression_white = EncodeWhiteForEffects(white, use_sdr_effects);
    float3 target = vignette.rgb;
    if (white > 1.f) {
      color = ApplyReinhard(color, compression_white);
      target = clamp(target, 0.f, 0.5f);
    }
    color = mad(target - color, amount, color);
    if (white > 1.f) color = InvertReinhard(color, compression_white);
  }

  // --- Legacy sRGB encode ---
  SlotBuffer output_flags = LoadSlotBuffer(slot + 1280u);
  if (!use_luts) {
    float linear_scale = output_flags.Float(44);
    float3 curve = output_flags.Float3(48);  // gamma, scale, offset
    color = select(color < 0.0031308f, linear_scale * color, mad(exp2(curve.x * log2(color)), curve.y, -curve.z));
  }

#if COMPOSITE_NOISE
  // --- Procedural film grain ---
  // Eight sine hashes of the moving screen position, averaged, then blended
  // in additively, as soft light or as overlay, optionally on x / (white + x).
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
      bool use_compression = asint(film_blend.z) != 0;
      float compression_white = EncodeWhiteForEffects(film.y, use_sdr_effects);
      if (use_compression) color = ApplyReinhard(color, compression_white);
      if (asint(film_blend.y) != 0) {
        float bt709 = ComputeBt709Luminance(color);
        film_grain = mad(bt709 * bt709 * (-0.5f * film_grain), bt709, film_grain);
      }
      if (asint(film.z) != 0) {
        // Odd around 0, so channels outside BT.709 keep their sign.
        float3 dark = color * mad(1.f - 2.f * film_grain, abs(color), 2.f * film_grain);
        float3 light = mad(renodx::math::SignSqrt(color), 2.f * film_grain - 1.f, color * (2.f * (1.f - film_grain)));
        color = mad(film_blend.x, (film_grain < 0.5f ? dark : light) - color, color);
      } else if (asint(film.w) != 0) {
        float3 dark = color * (2.f * film_grain);
        float3 light = mad(-2.f * (1.f - color), 1.f - film_grain, 1.f);
        color = mad(film_blend.x, select(color < 0.5f, dark, light) - color, color);
      } else {
        color = max(0.025f * color, film_blend.x * (film_grain - 0.5f) + color);
      }
      if (use_compression) color = InvertReinhard(color, compression_white);
    }
  }
#endif

  // --- Night shift toward a rod tint in dark areas ---
  // A common scotopic luminance approximation,
  // V = Y (1.33 (1 + (Y + Z) / X) - 1.68), weighted by the scene's darkness.
  float4 night = params.Float4(1104);  // xyz: tint, w: strength
  float2 night_weights = params.Float2(1120);
  float3 xyz = float3(
      mad(0.1607f, color.b, mad(0.3244f, color.g, 0.5149f * color.r)),
      mad(0.0642f, color.b, mad(0.6704f, color.g, 0.2654f * color.r)),
      mad(0.8504f, color.b, mad(0.1248f, color.g, 0.0248f * color.r)));
  float y = max(0.f, xyz.y);
  float scotopic = mad(mad(max(0.f, xyz.z) + y, 1.f / max(0.01f, xyz.x), 1.f), 1.33f, -1.68f) * y;
  float darkness = saturate(mad(0.04f * (1.f / (0.04f + luminance)), night_weights.x, night_weights.y));
  color = mad(mad(night.w * scotopic, night.rgb, -color), darkness, color);

  // --- Screen overlay, with a perspective-like distortion ---
  float4 overlay = params.Float4(1152);  // xy: offset, z: scale, w: strength
  if (asint(overlay.w) != 0) {
    float4 frame = params.Float4(1168);
    float2 divisor = float2(mad(frame.y - frame.x, uv.x, frame.x), mad(frame.z - frame.w, uv.y, frame.w));
    float2 overlay_uv = mad(overlay.z * (uv - 0.5f), 1.f / divisor.yx, 0.5f - overlay.xy);
    Texture2D<float4> overlay_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1056u)];
    color = mad(overlay.w, overlay_texture.Sample(s1, overlay_uv).rgb - color, color);
  }

  if (use_sdr_effects) {
    if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_SDR) color = saturate(color);
    color = mul(renodx::color::BT709_TO_AP1_MAT, renodx::color::gamma::DecodeSafe(color, 2.4f) * RENODX_DIFFUSE_WHITE_NITS);
  }

  // --- Dither ---
  // With the flag: triangular noise and no clamp.
  float alpha = ComputeExposureLuminance(color);
  bool use_unclamped_dither = output_flags.Uint(12) != 0;
  color = mad(params.Float3(384), SampleBlueNoise(noise_texture, pixel, noise_slice, use_unclamped_dither), color);
  return use_unclamped_dither ? float4(color, alpha) : saturate(float4(color, alpha));
}

#endif  // SRC_GAMES_GTA6_COMPOSITE_COMPOSITE_HLSLI_
