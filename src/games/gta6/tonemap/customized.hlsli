#ifndef SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_

#include "./vanilla_plus.hlsli"

#ifndef CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH
#define CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH 1.f
#endif

// RenoDX (Customized): Oklab L^3 tonal grading, C-infinity shoulder in custom
// primaries, anchored saturation, and unified constant-hue Oklab BT.2020 gamut
// compression. Takes BT.709 without the RRT and returns BT.2020 relative to
// Game Brightness (mid grey and contrast carry surround).
namespace customized {
// Custom highlight shoulder primaries -> XYZ (D65 white; R 1.4727/0.0705,
// G 0.0488/4.5459, B 0.0517/-0.2095). Tuned on 400/100 for Abney-straight
// G/B/Y/C/M highlights and gentle warm red roll-off.
static const float3x3 CUSTOM_PRIMARIES_TO_XYZ_MAT = float3x3(
    0.823039922f, 0.015196485f, 0.112219521f,
    0.039388301f, 1.415019569f, -0.454407869f,
    -0.303545391f, -1.118939506f, 2.511542647f);

static const float3x3 XYZ_TO_CUSTOM_PRIMARIES_MAT = renodx::math::Invert3x3(CUSTOM_PRIMARIES_TO_XYZ_MAT);

static const float3x3 BT709_TO_CUSTOM_PRIMARIES_MAT = mul(XYZ_TO_CUSTOM_PRIMARIES_MAT, renodx::color::BT709_TO_XYZ_MAT);
static const float3x3 CUSTOM_PRIMARIES_TO_BT709_MAT = mul(renodx::color::XYZ_TO_BT709_MAT, CUSTOM_PRIMARIES_TO_XYZ_MAT);
static const float3x3 CUSTOM_PRIMARIES_TO_BT2020_MAT = mul(renodx::color::XYZ_TO_BT2020_MAT, CUSTOM_PRIMARIES_TO_XYZ_MAT);

static const float3x3 OKLAB_TO_LMS_MAT = float3x3(
    1.f, 0.3963377774f, 0.2158037573f,
    1.f, -0.1055613458f, -0.0638541728f,
    1.f, -0.0894841775f, -1.2914855480f);

static const float3x3 OKLAB_LMS_TO_BT2020_MAT = mul(
    renodx::color::BT709_TO_BT2020_MAT,
    float3x3(
        4.0767416621f, -3.3077115913f, 0.2309699292f,
        -1.2684380046f, 2.6097574011f, -0.3413193965f,
        -0.0041960863f, -0.7034186147f, 1.7076147010f));

// Defaults fitted to Vanilla+
static const float CONTRAST = vanilla_plus::MID_SLOPE * 0.94f;
static const float SHADOW_BRIGHTNESS = 0.53f;
static const float SHADOW_SOFTNESS = 0.9f;
static const float HIGHLIGHT_DEFINITION = 0.9f;
static const float SHOULDER_STRENGTH = 1.5f;
static const float RRT_SATURATION = 0.96f;  // ACES RRT_SAT_FACTOR
static const float HIGHLIGHT_INTENSITY = 0.52f;

struct Config {
  float peak;
  float anchor_in;
  float anchor_out;
  float contrast;
  float flare;
  float highlight_contrast;
  float shadow_contrast;
  float highlights;
  float shadows;
  float saturation;
  float highlight_saturation;
  float dechroma;
  float shoulder_strength;
  float white_clip;
};

float CInfinityTransition(float x) {
  if (x <= 0.f) return 0.f;
  if (x >= 1.f) return 1.f;
  return rcp(1.f + exp2((1.f - 2.f * x) / (x * (1.f - x))));
}

float3 CInfinityTransition(float3 x) {
  return float3(CInfinityTransition(x.x), CInfinityTransition(x.y), CInfinityTransition(x.z));
}

#define APPLY_ANCHORED_TONAL_GRADING_GENERATOR(T)                                                                           \
  T ApplyAnchoredTonalGrading(                                                                                              \
      T color,                                                                                                              \
      T anchor_in, T anchor_out,                                                                                            \
      float contrast, float flare,                                                                                          \
      float highlight_contrast, float shadow_contrast,                                                                      \
      float highlights, float shadows) {                                                                                    \
    [branch]                                                                                                                \
    if (contrast == 1.f && flare == 0.f                                                                                     \
        && highlight_contrast == 1.f && shadow_contrast == 1.f                                                              \
        && highlights == 1.f && shadows == 1.f                                                                              \
        && all(anchor_in == anchor_out)) {                                                                                  \
      return max(color, (T)0.f);                                                                                            \
    }                                                                                                                       \
                                                                                                                            \
    const T normalized = max(color, (T)0.f) / anchor_in;                                                                    \
    T graded_normalized = normalized;                                                                                       \
                                                                                                                            \
    [branch]                                                                                                                \
    if (contrast != 1.f || flare > 0.f) {                                                                                   \
      T exponent = (T)contrast;                                                                                             \
                                                                                                                            \
      [branch]                                                                                                              \
      if (flare > 0.f) {                                                                                                    \
        const T shadow_distance = saturate((T)1.f - normalized);                                                            \
        const T flat_shadow_weight = exp2(-normalized / shadow_distance);                                                   \
                                                                                                                            \
        exponent *= mad(flat_shadow_weight, flare / (normalized + flare), (T)1.f);                                          \
      }                                                                                                                     \
                                                                                                                            \
      const T input_stops = log2(normalized);                                                                               \
      const T highlight_stops = max(input_stops, (T)0.f);                                                                   \
      T output_highlight_stops = highlight_stops;                                                                           \
                                                                                                                            \
      [branch]                                                                                                              \
      if (contrast != 1.f) {                                                                                                \
        const T displacement = (contrast - 1.f) * highlight_stops;                                                          \
        const T displacement_magnitude = abs(displacement);                                                                 \
                                                                                                                            \
        output_highlight_stops += displacement / mad(displacement_magnitude, exp2(-1.f / displacement_magnitude), (T)1.f);  \
      }                                                                                                                     \
                                                                                                                            \
      graded_normalized = exp2(mad(exponent, min(input_stops, (T)0.f), output_highlight_stops));                            \
    }                                                                                                                       \
                                                                                                                            \
    [branch]                                                                                                                \
    if (highlight_contrast != 1.f) {                                                                                        \
      const T distance = max(graded_normalized - (T)1.f, (T)0.f);                                                           \
      const T distance_squared = distance * distance;                                                                       \
      const T flat_distance = ((T)1.f + distance_squared) * exp2(-1.f / distance_squared);                                  \
                                                                                                                            \
      graded_normalized += distance * (pow((T)1.f + flat_distance, 0.5f * (highlight_contrast - 1.f)) - (T)1.f);            \
    }                                                                                                                       \
                                                                                                                            \
    [branch]                                                                                                                \
    if (shadow_contrast != 1.f) {                                                                                           \
      const T distance = saturate((T)1.f - graded_normalized);                                                              \
      const T distance_squared = distance * distance;                                                                       \
      const T flat_distance = distance_squared * distance * exp2(1.f - 1.f / distance_squared);                             \
                                                                                                                            \
      graded_normalized *= pow((T)1.f + flat_distance, 1.f - shadow_contrast);                                              \
    }                                                                                                                       \
                                                                                                                            \
    [branch]                                                                                                                \
    if (highlights != 1.f || shadows != 1.f) {                                                                              \
      static const float TONAL_OFFSET_START_STOPS = 1.f;                                                                    \
      static const float TONAL_OFFSET_END_STOPS = 8.f;                                                                      \
      static const float TONAL_OFFSET_INVERSE_RANGE_STOPS = 1.f / (TONAL_OFFSET_END_STOPS - TONAL_OFFSET_START_STOPS);      \
                                                                                                                            \
      const T tonal_stops = log2(graded_normalized);                                                                        \
      T tonal_displacement = (T)0.f;                                                                                        \
                                                                                                                            \
      [branch]                                                                                                              \
      if (highlights != 1.f) {                                                                                              \
        const float adjustment = highlights - 1.f;                                                                          \
        const float displacement = adjustment * mad(1.5f, abs(adjustment), 0.5f);                                           \
        const T weight = CInfinityTransition((tonal_stops - TONAL_OFFSET_START_STOPS) * TONAL_OFFSET_INVERSE_RANGE_STOPS);  \
                                                                                                                            \
        tonal_displacement = mad(displacement, weight, tonal_displacement);                                                 \
      }                                                                                                                     \
                                                                                                                            \
      [branch]                                                                                                              \
      if (shadows != 1.f) {                                                                                                 \
        const float adjustment = shadows - 1.f;                                                                             \
        const float displacement = adjustment * mad(1.5f, abs(adjustment), 0.5f);                                           \
        const T weight = CInfinityTransition((-TONAL_OFFSET_START_STOPS - tonal_stops) * TONAL_OFFSET_INVERSE_RANGE_STOPS); \
                                                                                                                            \
        tonal_displacement = mad(displacement, weight, tonal_displacement);                                                 \
      }                                                                                                                     \
                                                                                                                            \
      graded_normalized *= exp2(tonal_displacement);                                                                        \
    }                                                                                                                       \
                                                                                                                            \
    return graded_normalized * anchor_out;                                                                                  \
  }

APPLY_ANCHORED_TONAL_GRADING_GENERATOR(float)
APPLY_ANCHORED_TONAL_GRADING_GENERATOR(float3)

#undef APPLY_ANCHORED_TONAL_GRADING_GENERATOR

// Linear BT.2020 saturation grading; source_y and anchor_y drive highlight detection.
float3 ApplyAnchoredSaturationGrading(
    float3 color, float source_y,
    float anchor_y,
    float saturation, float highlight_saturation, float dechroma) {
  [branch]
  if (saturation == 1.f && highlight_saturation == 1.f && dechroma == 0.f) {
    return color;
  }

  float effective_saturation = saturation;

  [branch]
  if (dechroma != 0.f || highlight_saturation != 1.f) {
    static const float INVERSE_HIGHLIGHT_RANGE_STOPS = 1.f / (2.75f * log2(10.f));
    static const float HIGHLIGHT_ROLLOFF_CUBIC_BLEND = 0.5f;
    static const float HIGHLIGHT_PURITY_STRENGTH = 2.f / 3.f;

    float source_relative_y = max(source_y / anchor_y, 0.f);
    float rolloff_position = saturate(log2(max(source_relative_y, 1.f)) * INVERSE_HIGHLIGHT_RANGE_STOPS);
    float rolloff_position_squared = rolloff_position * rolloff_position;

    float rolloff = rolloff_position_squared * rolloff_position
                    * mad(rolloff_position, mad(6.f, rolloff_position, -15.f), 10.f);

    [branch]
    if (dechroma != 0.f) {
      effective_saturation *= mad(-dechroma, rolloff, 1.f);
    }

    [branch]
    if (highlight_saturation != 1.f) {
      float highlight_rolloff = rolloff * rolloff
                                * mad(HIGHLIGHT_ROLLOFF_CUBIC_BLEND, rolloff, 1.f - HIGHLIGHT_ROLLOFF_CUBIC_BLEND);

      effective_saturation *= mad(highlight_saturation - 1.f, highlight_rolloff * HIGHLIGHT_PURITY_STRENGTH, 1.f);
    }
  }

  [branch]
  if (effective_saturation == 1.f) return color;

  float y = renodx::color::y::from::BT2020(color);
  return lerp(y.xxx, color, effective_saturation);
}

// Surround gamma and ODT saturation replace the skipped dark -> dim steps.
Config CreateConfig(float peak_nits, float diffuse_white_nits, float surround_gamma, float odt_saturation) {
  Config config;
  config.anchor_in = 0.18f;
  config.anchor_out = pow(vanilla_plus::MID_Y / vanilla_plus::SDR_WHITE, surround_gamma);
  config.peak = max(peak_nits / diffuse_white_nits, config.anchor_out + 1e-6f);
  config.contrast = CONTRAST * surround_gamma * RENODX_TONE_MAP_CONTRAST;
  config.flare = pow(RENODX_TONE_MAP_DEEP_SHADOW, 5.f);
  config.highlight_contrast = HIGHLIGHT_DEFINITION * RENODX_TONE_MAP_HIGHLIGHT_DEFINITION;
  config.shadow_contrast = 2.f - (SHADOW_SOFTNESS + RENODX_TONE_MAP_SHADOW_SOFTNESS - 1.f);
  config.highlights = HIGHLIGHT_INTENSITY + RENODX_TONE_MAP_HIGHLIGHT_INTENSITY - 1.f;
  config.shadows = SHADOW_BRIGHTNESS + RENODX_TONE_MAP_SHADOW_BRIGHTNESS - 1.f;
  config.saturation = odt_saturation * RENODX_TONE_MAP_SATURATION;
  config.highlight_saturation = RENODX_TONE_MAP_HIGHLIGHT_SATURATION;
  config.dechroma = RENODX_TONE_MAP_BLOWOUT;
  config.shoulder_strength = SHOULDER_STRENGTH;
  // Map the LUT's top input to peak after grading.
  config.white_clip = max(
      ApplyAnchoredTonalGrading(
          0.18f * exp2(vanilla_plus::LUT_TOP_STOP),
          config.anchor_in, config.anchor_out,
          config.contrast, config.flare,
          config.highlight_contrast, config.shadow_contrast,
          config.highlights, config.shadows),
      config.anchor_out + 1e-6f);
  return config;
}

float3 ApplyToneMap(float3 bt709, Config config) {
  // 1. Pre-grade RRT desaturation and Oklab L^3 tonal grading (keeping ungraded a, b).
  float3 graded = 0.f;
  float y_in = renodx::color::y::from::BT709(bt709);
  if (y_in > 0.f) {
    float3 rrt_bt709 = lerp(y_in.xxx, bt709, RRT_SATURATION);
    float3 ok_in = renodx::color::oklab::from::BT709(rrt_bt709);
    float l_in = max(ok_in.x, 0.f);
    float graded_y = ApplyAnchoredTonalGrading(
        l_in * l_in * l_in,
        config.anchor_in, config.anchor_out,
        config.contrast, config.flare,
        config.highlight_contrast, config.shadow_contrast,
        config.highlights, config.shadows);
    if (graded_y > 0.f) {
      float l_graded = renodx::math::Cbrt(graded_y);
      graded = renodx::color::bt709::from::OkLab(float3(l_graded, ok_in.yz));
    }
  }

  // 2. Highlight shoulder in custom primaries, converted to BT.2020.
  float3 custom_graded = mul(BT709_TO_CUSTOM_PRIMARIES_MAT, graded);
  float3 custom_shouldered = renodx::tonemap::CInfinityRollOff(
      custom_graded, config.peak.xxx, config.anchor_out.xxx, config.shoulder_strength, config.white_clip.xxx);
  float3 shouldered_bt2020 = mul(CUSTOM_PRIMARIES_TO_BT2020_MAT, custom_shouldered);

  // 3. Anchored ODT and user saturation grading.
  float3 bt2020 = ApplyAnchoredSaturationGrading(
      shouldered_bt2020, y_in, config.anchor_in,
      config.saturation, config.highlight_saturation, config.dechroma);

  // 4. Unified constant-hue Oklab gamut compression into BT.2020 [0, peak]^3.
  if (CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH > 0.f) {
    float3 normalized_bt2020 = bt2020 / config.peak;
    float3 ok = renodx::color::oklab::from::BT709(renodx::color::bt709::from::BT2020(normalized_bt2020));
    if (ok.x <= 1e-5f) {
      // Extreme high-peak shoulder expansion can push blue to negative L; clamp negatives and retry.
      normalized_bt2020 = max(normalized_bt2020, 0.f);
      ok = renodx::color::oklab::from::BT709(renodx::color::bt709::from::BT2020(normalized_bt2020));
    }

    float lightness = ok.x;
    float chroma = length(ok.yz);
    if (chroma > 1e-7f && lightness > 1e-5f) {
      // Constant-hue ray from neutral anchor_l (constant-L in shadows, diagonal near peak white so L > 1 fits).
      float anchor_l = clamp(lightness - 0.5f * lightness * lightness * chroma, 1e-5f, 1.f - 1e-6f);
      float anchor_y = anchor_l * anchor_l * anchor_l;
      float inv_upper_room = rcp(1.f - anchor_y);
      float inv_lower_room = rcp(anchor_y);
      float3 ray_lms = mul(OKLAB_TO_LMS_MAT, float3(lightness - anchor_l, ok.yz));

      // Expand rgb(t) - anchor_y = t * (c1 + t * (c2 + t * c3)) once; c3 follows from t = 1.
      float3 cubic_c1 = (3.f * anchor_l * anchor_l) * mul(OKLAB_LMS_TO_BT2020_MAT, ray_lms);
      float3 cubic_c2 = (3.f * anchor_l) * mul(OKLAB_LMS_TO_BT2020_MAT, ray_lms * ray_lms);
      float3 cubic_c3 = (normalized_bt2020 - anchor_y) - cubic_c1 - cubic_c2;

      // Quadratic-Taylor seed at t = 0: c1*t + c2*t^2 = face room.
      float3 init_face_scale = select(cubic_c1 >= 0.f, inv_upper_room, -inv_lower_room);
      float3 quad_a = cubic_c2 * init_face_scale;
      float3 quad_b = cubic_c1 * init_face_scale;
      float3 quad_den = quad_b + sqrt(max(quad_b * quad_b + 4.f * quad_a, 0.f));
      float3 face_t = select(quad_den > 1e-12f, 2.f / max(quad_den, 1e-12f), 100.f);
      float boundary_t = clamp(renodx::math::Min(face_t), 1e-4f, 100.f);

      // Refine boundary_t with 3 Newton steps on the smooth 6-face norm ||face_distance||_8 == 1.
      [unroll]
      for (int i = 0; i < 3; ++i) {
        float3 delta_bt2020 = boundary_t * (cubic_c1 + boundary_t * (cubic_c2 + boundary_t * cubic_c3));
        float3 d_bt2020_dt = cubic_c1 + boundary_t * (2.f * cubic_c2 + 3.f * boundary_t * cubic_c3);

        float3 face_scale = select(delta_bt2020 >= 0.f, inv_upper_room, -inv_lower_room);
        float3 face_distance = max(delta_bt2020 * face_scale, 0.f);
        float max_distance = max(renodx::math::Max(face_distance), 1e-12f);
        float3 unit_distance = face_distance / max_distance;
        float3 d2 = unit_distance * unit_distance;
        float3 d4 = d2 * d2;
        float sum_p8 = dot(d4, d4);
        float norm_p8 = sqrt(sqrt(sqrt(sum_p8)));
        float distance_norm = max_distance * norm_p8;
        float d_distance_dt = dot(d4 * d2 * unit_distance, d_bt2020_dt * face_scale) / max(sum_p8 / norm_p8, 1e-12f);
        if (d_distance_dt > 1e-12f) {
          boundary_t = max(boundary_t - (distance_norm - 1.f) / d_distance_dt, 1e-5f);
        }
      }

      // Thresholdless p = 8 roll-off along the ray: t / (t^8 + 1)^(1/8).
      float inv_scale = rcp(max(boundary_t, 1.f));
      float2 terms = float2(inv_scale, boundary_t * inv_scale);
      float2 terms2 = terms * terms;
      float2 terms4 = terms2 * terms2;
      float compressed_t = terms.y * rsqrt(sqrt(sqrt(dot(terms4, terms4))));
      float final_t = lerp(1.f, compressed_t, (float)(CUSTOMIZED_GAMUT_COMPRESSION_STRENGTH));

      float3 final_delta = final_t * (cubic_c1 + final_t * (cubic_c2 + final_t * cubic_c3));
      bt2020 = (anchor_y + final_delta) * config.peak;
    }
  }

  return clamp(bt2020, 0.f, config.peak);
}
}  // namespace customized

#endif  // SRC_GAMES_GTA6_TONEMAP_CUSTOMIZED_HLSLI_
