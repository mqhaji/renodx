#ifndef SRC_GAMES_GTA6_TONEMAP_ACES_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_ACES_HLSLI_

#include "../common.hlsli"

static const float HALF_NORMAL_MIN = 6.103515625e-05f;  // 2^-14
static const float HALF_MAX = 65504.f;

// ACES clamps log10's input to a half-float minimum; the game only replaces
// values <= 0, so tiny positive values still take the low extension. Not
// renodx::math::FLT16_MIN, which is a float32 denormal in HLSL.
float AcesLog10(float x) {
  return log10(x > 0 ? x : HALF_NORMAL_MIN);
}

// ACES 1.0 cubic_basis_shaper: a B-spline bump of width `w` centered on 0 that
// peaks at 1. The RRT red modifier uses it as the hue weight.
float CubicBasisShaper(float x, float w) {
  if (!(x > -0.5f * w && x < 0.5f * w)) return 0.f;

  float knot_coord = (x + 0.5f * w) * 4.f / w;
  int j = int(knot_coord);
  float t = knot_coord - j;
  float t2 = t * t;
  float t3 = t2 * t;

  float y;
  if (j == 3) {
    y = -t3 / 6.f + t2 / 2.f - t / 2.f + 1.f / 6.f;
  } else if (j == 2) {
    y = t3 / 2.f - t2 + 2.f / 3.f;
  } else if (j == 1) {
    y = -t3 / 2.f + t2 / 2.f + t / 2.f + 1.f / 6.f;
  } else if (j == 0) {
    y = t3 / 6.f;
  } else {
    y = 0.f;
  }
  return y * 1.5f;
}

// ACES 1.3 reference gamut compression in AP1, with the game's limits,
// thresholds and exponent per channel (cyan, magenta, yellow).
float3 ApplyAcesGamutCompression(float3 rgb, float3 limits, float3 thresholds, float exponent) {
  float ach = max(max(rgb.r, rgb.g), rgb.b);
  float3 dist = ach != 0.f ? (ach - rgb) / abs(ach) : 0.f;

  float3 scale = (limits - thresholds) / pow(pow((1.f - thresholds) / (limits - thresholds), -exponent) - 1.f, 1.f / exponent);
  float3 normalized = (dist - thresholds) / scale;
  float3 compressed = thresholds + scale * normalized / pow(1.f + pow(normalized, exponent), 1.f / exponent);
  dist = select(dist < thresholds, dist, compressed);

  return ach - dist * abs(ach);
}

// ACES 1.0 RRT tone scale (segmented_spline_c5_fwd with the RRT parameters).
float SegmentedSplineC5Fwd(float x) {
  static const float COEFS_LOW[6] = { -4.0f, -4.0f, -3.1573765773f, -0.4852499958f, 1.8477324706f, 1.8477324706f };
  static const float COEFS_HIGH[6] = { -0.7185482425f, 2.0810307172f, 3.6681241237f, 4.0f, 4.0f, 4.0f };
  static const float LOG_MIN_X = log10(0.18f * exp2(-15.f));  // minPoint (0.18 * 2^-15, 0.0001)
  static const float LOG_MID_X = log10(0.18f);                // midPoint (0.18, 4.8)
  static const float LOG_MAX_X = log10(0.18f * exp2(18.f));   // maxPoint (0.18 * 2^18, 10000)

  float log_x = AcesLog10(x);
  float log_y;
  if (log_x <= LOG_MIN_X) {
    log_y = log10(0.0001f);
  } else if (log_x < LOG_MAX_X) {
    bool is_below_mid = log_x < LOG_MID_X;
    float knot_coord = is_below_mid ? 3.f * (log_x - LOG_MIN_X) / (LOG_MID_X - LOG_MIN_X)
                                    : 3.f * (log_x - LOG_MID_X) / (LOG_MAX_X - LOG_MID_X);
    int j = int(knot_coord);
    float t = knot_coord - j;
    float3 cf = is_below_mid ? float3(COEFS_LOW[j], COEFS_LOW[j + 1], COEFS_LOW[j + 2])
                             : float3(COEFS_HIGH[j], COEFS_HIGH[j + 1], COEFS_HIGH[j + 2]);
    log_y = dot(float3(t * t, t, 1.f), mul(renodx::tonemap::aces::M, cf));
  } else {
    log_y = log10(10000.f);
  }
  return pow(10.f, log_y);
}

// ACES 1.0 ODT tone scale for 48-nit cinema (segmented_spline_c9_fwd with
// ODT_48nits), the one every SDR preset uses. The end points are the RRT tone
// scale of 0.18 * 2^-6.5, 0.18 and 0.18 * 2^6.5.
static const float C9_48_NITS_COEFS_HIGH[10] = { 0.5154386965f, 0.8470437783f, 1.1358000000f, 1.3802000000f, 1.5197000000f,
                                                 1.5985000000f, 1.6467000000f, 1.6746091357f, 1.6878733390f, 1.6878733390f };
static const float C9_48_NITS_LOG_MAX_X = log10(SegmentedSplineC5Fwd(0.18f * exp2(6.5f)));
static const float C9_48_NITS_SLOPE_HIGH = 0.04f;  // the low slope is 0

// Vanilla+ passes its own high half; the max point's y is where the last knot lands.
float SegmentedSplineC9Fwd48Nits(float x, float coefs_high[10], float log_max_x, float slope_high) {
  static const float COEFS_LOW[10] = { -1.6989700043f, -1.6989700043f, -1.4779000000f, -1.2291000000f, -0.8648000000f,
                                       -0.4480000000f, 0.0051800000f, 0.4511080334f, 0.9113744414f, 0.9113744414f };
  float log_min_x = log10(SegmentedSplineC5Fwd(0.18f * exp2(-6.5f)));
  float log_mid_x = log10(SegmentedSplineC5Fwd(0.18f));

  float log_x = AcesLog10(x);
  float log_y;
  if (log_x <= log_min_x) {
    log_y = log10(0.02f);
  } else if (log_x < log_max_x) {
    bool is_below_mid = log_x < log_mid_x;
    float knot_coord = is_below_mid ? 7.f * (log_x - log_min_x) / (log_mid_x - log_min_x)
                                    : 7.f * (log_x - log_mid_x) / (log_max_x - log_mid_x);
    int j = int(knot_coord);
    float t = knot_coord - j;
    float3 cf = is_below_mid ? float3(COEFS_LOW[j], COEFS_LOW[j + 1], COEFS_LOW[j + 2])
                             : float3(coefs_high[j], coefs_high[j + 1], coefs_high[j + 2]);
    log_y = dot(float3(t * t, t, 1.f), mul(renodx::tonemap::aces::M, cf));
  } else {
    log_y = slope_high * (log_x - log_max_x) + 0.5f * (coefs_high[7] + coefs_high[8]);
  }
  return pow(10.f, log_y);
}

#endif  // SRC_GAMES_GTA6_TONEMAP_ACES_HLSLI_
