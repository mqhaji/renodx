#ifndef SRC_GAMES_GTA6_COMPOSITE_COMPOSITE_HLSLI_
#define SRC_GAMES_GTA6_COMPOSITE_COMPOSITE_HLSLI_

// The post composite (PS_Composite*): turns the lit scene into the tone-mapped
// frame. Scene, postfx gradients and bloom, scene scale, then either
// the legacy path (per-pixel exposure and a filmic curve, encoded to sRGB) or
// the LUT path (local exposure, lens flares, contrast, curves, the grading LUT,
// depth and mask LUT blends, the tone-map LUT). Then vignette, scotopic shift,
// screen overlay and dither. Alpha is the frame's luminance.
//
// The SDR and RenoDX tone mappers run the effects after the tone-map LUT on
// SDR's values, BT.709 encoded at gamma 2.4 with 1 at Game Brightness, and
// write the frame back in linear AP1 nits, which the float targets hold more
// finely. The SDR tone mapper clamps to 0..1 first, as SDR's unorm target does.
//
// Each variant sets:
//   COMPOSITE_NMB: 1 composites the NMB layer (premultiplied) over the scene.
//   COMPOSITE_NOISE: 1 adds tiling noise (postfx_noise) and procedural film grain.
//   COMPOSITE_ROW_2: 1 reads the slots from root row 2; else word 10 picks
//     the row, counted from row 2.
//   COMPOSITE_MASKED_LUTS: 1 blends in six more LUTs before the depth LUT.
//
// Slots from the pass's first slot: 0 exposure weights, 32 filmic curve,
// 96 LUT blends, 128 exposure, 160 vignette, 192 masked LUT, 224 masked
// LUTs' luminance mask, 256 exposure image, 320 NMB layer, 352 and 416
// masked LUTs' masks, 384, 480, 512, 640, 864 and 1088 masked LUTs,
// 448 exposure curve, 576 grading LUT, 608 tiling noise, 704 curves, 768 depth LUT,
// 928 blurred luminance, 992 tone-map LUT, 1024 depth, 1056 overlay,
// 1120 LUT mask, 1152 bloom (BloomTexture), 1184 local exposure grid, 1216 scene,
// 1248 lens flares (LensFlareTexture), 1280 output flags, 1312 lens flare jitter,
// 1344 parameters. From the frame's slot: 128 scene scale, 192 frame index,
// 672 blue noise.

#include "../quasilog.hlsli"
#include "./effects.hlsli"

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

// Exposure in EV that brings a luminance to the target, then limited and
// compressed. The target is either a fit (P896, P912) or, with P1040
// (postfx_exposure_use_key_value_mode), key_value over luminance plus
// blend_curve_weight times a fixed value or the compensation EV curve.
float ComputeExposureFromLuminance(float luminance, bool use_key_value_mode, SlotBuffer params, Texture1D<float4> curve) {
  float ev;
  if (!use_key_value_mode) {
    float4 fit = params.Float4(896);
    ev = mad(fit.y, log(fit.w + luminance), fit.z + mad(params.Float(912), luminance, -10.f));
  } else {
    float4 key_value_params = params.Float4(1024);       // x: key_value, y: blend_curve_weight, z: compensation_ev, w: skip_curve
    float4 compensation_ev_range = params.Float4(1008);  // xy: input_ev_min/max, zw: ev_min/max
    ev = log2(key_value_params.x * (1.f / max(1e-6f, luminance)));
    float value = key_value_params.z;
    if (asint(key_value_params.w) == 0) {
      float input = (clamp(ev, compensation_ev_range.x, compensation_ev_range.y) - compensation_ev_range.x)
                    * (1.f / (compensation_ev_range.y - compensation_ev_range.x));
      value = clamp(curve.SampleLevel(s1, input, 0.f).x, compensation_ev_range.z, compensation_ev_range.w);
    }
    ev = mad(key_value_params.y, value, ev);
  }
  float4 exposure_limits = params.Float4(1056);  // xy: exposure_min/max, z: exposure_tweak, w: compression
  ev = clamp(ev, exposure_limits.x, exposure_limits.y);
  return clamp(exposure_limits.z + mad(exposure_limits.w * abs(ev), (float)sign(ev), ev), exposure_limits.x, exposure_limits.y);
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
  float3 gradient_vertical = ComputeVerticalGradient(params, 592u, exposure_texture.Load(int3(2, 0, 0)).rgb, uv.y, 1.f);
  float3 gradient_horizontal = ComputeHorizontalGradient(params, 592u, exposure_texture.Load(int3(3, 0, 0)).rgb, uv.x, 1.f);
  if (RENODX_DYNAMIC_GRADIENT_STRENGTH != 1.f) {
    color *= lerp(1.f, gradient_vertical * gradient_horizontal, RENODX_DYNAMIC_GRADIENT_STRENGTH);
  } else {
    color *= gradient_vertical;
    color *= gradient_horizontal;
  }

  // The pre-tonemap vignette (postfx_vignette_*) feeds vignette bloom and
  // vignette tint.
  float4 vignette_tint = params.Float4(608);  // xyz: tint, w: intensity
  float vignette_mask = asint(vignette_tint.w) != 0 ? ComputeVignetteMask(ComputeVignetteDistance(params, 592u, uv, 1.f)) * vignette_tint.w : 0.f;
  if (RENODX_VIGNETTE_STRENGTH != 1.f) vignette_mask *= RENODX_VIGNETTE_STRENGTH;

  // --- Bloom (BloomTexture) ---
  float4 bloom_weights = params.Float4(80);  // x: postfx_intensity_bloom, y: postfx_vignette_bloom_intensity
  if (asint(bloom_weights.x) != 0) {
    Texture2D<float4> bloom_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1152u)];
    float3 bloom = bloom_texture.Sample(s1, uv).rgb;
    float bloom_weight = saturate(mad(saturate(vignette_mask), bloom_weights.y, bloom_weights.x));
    if (RENODX_BLOOM_STRENGTH != 1.f) bloom_weight *= RENODX_BLOOM_STRENGTH;
    color = mad(bloom - color, bloom_weight, color);
  }

  color *= scale;
  float luminance = ComputeExposureLuminance(color);

#if COMPOSITE_NOISE
  // Noise from a tiling texture (postfx_noise), scaled by luminance.
  float4 tiling_noise = params.Float4(96);  // xy: offset, z: intensity, w: size
  Texture2D<float4> tiling_noise_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 608u)];
  float2 tiling_noise_uv = min(frac(mad(tiling_noise.w, float2(1.6f, 0.9f) * uv, tiling_noise.xy)), 0.99999994f);
  float tiling_noise_sample = (tiling_noise_texture.Sample(s1, tiling_noise_uv).w - 0.5f) * luminance;
  color = max(0.5f * color, mad(tiling_noise.z, tiling_noise_sample, color));
#endif

  if (asint(vignette_tint.w) != 0) {
    color = mad(mad(vignette_tint.rgb, color, -color), vignette_mask, color);
  }

  if (!use_luts) {
    // --- Legacy: per-pixel exposure and a filmic curve ---
    float exposure = TEXCOORD.z;
    bool use_key_value_mode = asint(params.Float(1040)) != 0;
    float2 weights = params.Float4(992).zw;
    if (use_key_value_mode) {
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
      float ev = mad(weights.x, ComputeExposureFromLuminance(image, use_key_value_mode, params, curve) - TEXCOORD1, TEXCOORD1);
      ev = mad(weights.y, ComputeExposureFromLuminance(luminance, use_key_value_mode, params, curve) - ev, ev);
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
    float4 local = params.Float4(960);  // x: postfx_local_exposure_enabled, y: sh_contrast, z: hl_contrast, w: dt_contrast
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
      float base = mad(params.Float(976), blurred - average, average + log_exposure);  // 976: postfx_local_exposure_blur_lum_amount
      float from_grey = base - log2(QUASI_LOG_GREY);
      float shadow_contrast = RENODX_LOCAL_EXPOSURE_SHADOW_CONTRAST != 1.f
                                  ? lerp(1.f, local.y, RENODX_LOCAL_EXPOSURE_SHADOW_CONTRAST)
                                  : local.y;
      float highlight_contrast = RENODX_LOCAL_EXPOSURE_HIGHLIGHT_CONTRAST != 1.f
                                     ? lerp(1.f, local.z, RENODX_LOCAL_EXPOSURE_HIGHLIGHT_CONTRAST)
                                     : local.z;
      float detail_contrast = RENODX_LOCAL_EXPOSURE_DETAIL_CONTRAST != 1.f
                                  ? lerp(1.f, local.w, RENODX_LOCAL_EXPOSURE_DETAIL_CONTRAST)
                                  : local.w;
      float contrast = from_grey > 0.f ? highlight_contrast : shadow_contrast;
      local_exposure = exp2(mad(contrast, from_grey, mad(detail_contrast, log_scene - base, log2(QUASI_LOG_GREY) - log_scene)));
    }

    // --- Lens flares (LensFlareTexture), jittered by blue noise ---
    float4 lens_flare_params = params.Float4(64);  // x: postfx_lens_flares_intensity, y: jitter
    float2 jitter = LoadSlotBuffer(slot + 1312u).Float2(64) * lens_flare_params.y;
    float2 noise = float2(SampleBlueNoise(noise_texture, pixel, noise_slice, false), SampleBlueNoise(noise_texture, pixel.yx, noise_slice, false));
    Texture2D<float4> lens_flare_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1248u)];
    float3 lens_flare = scale * lens_flare_texture.Sample(s2, mad(jitter, noise, uv)).rgb;
    float lens_flare_strength = RENODX_LENS_FLARE_STRENGTH != 1.f ? lens_flare_params.x * RENODX_LENS_FLARE_STRENGTH : lens_flare_params.x;
    color = max(0.f, mad(lens_flare_strength, lens_flare, local_exposure * color) * TEXCOORD.z);
    float3 ungraded = color;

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

      // The last masked LUT takes what the six masks leave.
      float mask_remaining = 1.f;
#if COMPOSITE_MASKED_LUTS
      // Each LUT is weighted by its mask channel times a luminance mask, and
      // by its own depth window.
      Texture2D<float4> luminance_mask_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 224u)];
      Texture2D<float4> masks_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 352u)];
      Texture2D<float4> more_masks_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 416u)];
      float strength = blends.Float(4);
      float luminance_mask = ComputeBt709Luminance(luminance_mask_texture.Sample(s1, uv).rgb);
      float4 masks = saturate(strength * masks_texture.Sample(s0, uv));
      float2 more_masks = saturate(strength * more_masks_texture.Sample(s0, uv).xy);
      float lut_masks[6] = { masks.x, masks.y, masks.z, masks.w, more_masks.x, more_masks.y };
      static const uint MASKED_LUT_SLOTS[6] = { 640u, 512u, 1088u, 384u, 864u, 480u };
      [unroll]
      for (uint i = 0; i < 6u; ++i) {
        float weight = luminance_mask * lut_masks[i];
        if (weight != 0.f) {
          Texture3D<float4> lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + MASKED_LUT_SLOTS[i])];
          float3 lut_code = lut.SampleLevel(s1, ComputeLutCoordinate(code, 33.f), 0.f).rgb;
          code = mad((lut_code - code) * weight, ComputeDepthWeight(blends, 56u + 20u * i, depth), code);
        }
      }
      mask_remaining = saturate(1.f - (masks.x + masks.y + masks.z + masks.w + more_masks.x + more_masks.y));
#endif

      Texture3D<float4> depth_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 768u)];
      float3 depth_code = depth_lut.SampleLevel(s1, ComputeLutCoordinate(code, 33.f), 0.f).rgb;
      code = mad(depth_code - code, ComputeDepthWeight(blends, 16u, depth), code);

      Texture3D<float4> masked_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 192u)];
      Texture2D<float4> mask_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1120u)];
      float3 masked_code = masked_lut.SampleLevel(s1, ComputeLutCoordinate(code, 33.f), 0.f).rgb;
      float mask = ComputeBt709Luminance(mask_texture.Sample(s1, uv).rgb);
      code = mad((masked_code - code) * ComputeDepthWeight(blends, 36u, depth), mask * mask_remaining, code);
    }

    // Blend the pre-tonemap grade (contrast, 1D curves, grading LUT, and depth
    // and masked LUT blends) toward the ungraded color in linear.
    if (RENODX_COLOR_GRADE_STRENGTH != 1.f) {
      code = quasilog::Encode(lerp(ungraded, quasilog::Decode(code), RENODX_COLOR_GRADE_STRENGTH));
    }

    // --- Tone-map LUT ---
    // Same shaper; the game decodes the code and encodes it again, which only
    // floors codes far below black.
    Texture3D<float4> tonemap_lut = ResourceDescriptorHeap[GetSlotDescriptor(slot + 992u)];
    float3 tonemap_code = mad(1.f / QUASI_LOG_STOPS, log2(mad(QUASI_LOG_GREY, exp2(QUASI_LOG_STOPS * (code - QUASI_LOG_GREY_CODE)), 1e-7f)),
                              QUASI_LOG_GREY_CODE - log2(QUASI_LOG_GREY) / QUASI_LOG_STOPS);
    color = tonemap_lut.SampleLevel(s1, ComputeLutCoordinate(tonemap_code, lut_params.z), 0.f).rgb;
  }

  bool use_sdr_effects = use_luts && RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA;
  if (use_sdr_effects) color = EncodeForSdrEffects(color);
  color = ApplyVignette(color, params, slot + 160u, s1, uv, use_sdr_effects);

  // --- Legacy sRGB encode ---
  SlotBuffer output_flags = LoadSlotBuffer(slot + 1280u);
  if (!use_luts) {
    float linear_scale = output_flags.Float(44);
    float3 curve = output_flags.Float3(48);  // gamma, scale, offset
    color = select(color < 0.0031308f, linear_scale * color, mad(exp2(curve.x * log2(color)), curve.y, -curve.z));
  }

#if COMPOSITE_NOISE
  color = ApplyFilmGrain(color, params, uv, use_sdr_effects);
#endif

  // --- Scotopic shift (postfx_scotopic_*) toward a rod tint in dark areas ---
  // A common scotopic luminance approximation,
  // V = Y (1.33 (1 + (Y + Z) / X) - 1.68), weighted by the scene's darkness.
  float4 scotopic_params = params.Float4(1104);   // xyz: col, w: blue_shift_intensity
  float2 scotopic_weights = params.Float2(1120);  // x: weight_scale, y: weight_bias
  float3 xyz = float3(
      mad(0.1607f, color.b, mad(0.3244f, color.g, 0.5149f * color.r)),
      mad(0.0642f, color.b, mad(0.6704f, color.g, 0.2654f * color.r)),
      mad(0.8504f, color.b, mad(0.1248f, color.g, 0.0248f * color.r)));
  float y = max(0.f, xyz.y);
  float scotopic = mad(mad(max(0.f, xyz.z) + y, 1.f / max(0.01f, xyz.x), 1.f), 1.33f, -1.68f) * y;
  float scotopic_weight = saturate(mad(0.04f * (1.f / (0.04f + luminance)), scotopic_weights.x, scotopic_weights.y));
  if (RENODX_SCOTOPIC_SHIFT_STRENGTH != 1.f) scotopic_weight *= RENODX_SCOTOPIC_SHIFT_STRENGTH;
  color = mad(mad(scotopic_params.w * scotopic, scotopic_params.rgb, -color), scotopic_weight, color);

  // --- Screen overlay, with a perspective-like distortion ---
  float4 overlay = params.Float4(1152);  // xy: offset, z: scale, w: strength
  if (asint(overlay.w) != 0) {
    float4 frame = params.Float4(1168);
    float2 divisor = float2(mad(frame.y - frame.x, uv.x, frame.x), mad(frame.z - frame.w, uv.y, frame.w));
    float2 overlay_uv = mad(overlay.z * (uv - 0.5f), 1.f / divisor.yx, 0.5f - overlay.xy);
    Texture2D<float4> overlay_texture = ResourceDescriptorHeap[GetSlotDescriptor(slot + 1056u)];
    color = mad(overlay.w, overlay_texture.Sample(s1, overlay_uv).rgb - color, color);
  }

  if (use_sdr_effects) color = DecodeFromSdrEffects(color);

  // --- Dither ---
  // With the flag: triangular noise and no clamp.
  float alpha = ComputeExposureLuminance(color);
  bool use_unclamped_dither = output_flags.Uint(12) != 0;
  color = mad(params.Float3(384), SampleBlueNoise(noise_texture, pixel, noise_slice, use_unclamped_dither), color);
  return use_unclamped_dither ? float4(color, alpha) : saturate(float4(color, alpha));
}

#endif  // SRC_GAMES_GTA6_COMPOSITE_COMPOSITE_HLSLI_
