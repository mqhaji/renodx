#ifndef SRC_GAMES_GTA6_TONEMAP_VANILLA_PLUS_HLSLI_
#define SRC_GAMES_GTA6_TONEMAP_VANILLA_PLUS_HLSLI_

#include "../quasilog.hlsli"
#include "./aces.hlsli"

// Vanilla+: SDR's tone scale (c5 + 48-nit c9 - black) with a toe instead of
// the black crush and the top at Peak Brightness. It takes the RRT's input and
// returns the 48-nit ODT's units, where 48 shows at Game Brightness.
namespace vanilla_plus {
static const float SDR_BLACK = 0.02f;
static const float SDR_MID = 4.8f;  // also the RRT tone scale of 0.18
static const float SDR_WHITE = 48.f;
static const float SDR_MAX_STOP = 6.5f;

// Mid gray: SDR's value with its black removed, and the log-log slope there.
static const float MID_Y = (SDR_MID - SDR_BLACK) * SDR_WHITE / (SDR_WHITE - SDR_BLACK);
static const float MID_SLOPE = 1.5565f;

// Toe: SDR's log-log slope at -4.5 stops, easing onto 0.0001 nits.
static const float TOE_X = 0.18f * exp2(-4.5f);
static const float TOE_Y = 0.02813794f;  // SDR at TOE_X
static const float TOE_SLOPE = 1.726351f;
static const float BLACK_NITS = 0.0001f;

// Top: stock ACES 1.1's stop for the peak, capped at the LUT input's top.
static const float ACES_MAX_Y = 10000.f;
static const float ACES_MAX_STOP = 18.f;
static const float LUT_TOP_STOP = log2(quasilog::Decode(1.f).x / QUASI_LOG_GRAY);

static const float KNOTS = 7.f;  // c9 segments per half
// SDR's slope at mid gray, per knot
static const float SDR_SLOPE = KNOTS * (C9_48_NITS_COEFS_HIGH[1] - C9_48_NITS_COEFS_HIGH[0]);

struct Curve {
  float coefs_high[10];
  float log_max_x;
  float toe_black;
  float toe_power;
};

// High coefficients as fractions of mid gray to the top, built as ACES 1.0
// builds them: end pairs from the slopes at mid gray and at the top (per unit
// of that range), SDR's shape between. If SDR's shape can't keep the mid
// slope, it blends toward a straight ramp, and past it at extremes.
void ComputeHighCoefs(float mid_slope, float top_slope, out float coefs[10]) {
  float ramp_slope = max((KNOTS - 0.5f * top_slope) / 6.5f, top_slope);  // shallowest ramp that eases to top_slope
  float shape = min((mid_slope - ramp_slope) / (SDR_SLOPE - ramp_slope), 1.f);
  [unroll]
  for (int i = 0; i < KNOTS; ++i) {
    // SDR's mid gray to white is 1
    coefs[i] = lerp(ramp_slope * (i - 0.5f) / KNOTS, C9_48_NITS_COEFS_HIGH[i] - log10(SDR_MID), shape);
  }
  coefs[7] = 1.f - 0.5f * top_slope / KNOTS;
  coefs[8] = coefs[9] = 1.f + 0.5f * top_slope / KNOTS;
}

// Nits in these units, with the surround power that follows the tone scale
// undone.
float ConvertNitsToCurveY(float nits, float diffuse_white_nits, float surround_gamma) {
  return SDR_WHITE * pow(nits / diffuse_white_nits, 1.f / surround_gamma);
}

// Builds the curve once per tone map. Past the LUT top, the curve ends at the
// slope the uncapped curve has there, so upper midtones rise as in ACES.
Curve CreateCurve(float peak_nits, float diffuse_white_nits, float surround_gamma) {
  Curve curve;
  curve.toe_black = ConvertNitsToCurveY(BLACK_NITS, diffuse_white_nits, surround_gamma);
  curve.toe_power = TOE_SLOPE * TOE_Y / (TOE_Y - curve.toe_black);

  float peak_y = ConvertNitsToCurveY(peak_nits, diffuse_white_nits, surround_gamma);
  float aces_stop = SDR_MAX_STOP + (ACES_MAX_STOP - SDR_MAX_STOP) * log10(peak_y / SDR_WHITE) / log10(ACES_MAX_Y / SDR_WHITE);
  float range = log10(lerp(SDR_BLACK, SDR_WHITE, peak_y / SDR_WHITE) / SDR_MID);  // top before the black subtraction
  float aces_span = log10(SegmentedSplineC5Fwd(0.18f * exp2(aces_stop)) / SDR_MID);
  float span = log10(SegmentedSplineC5Fwd(0.18f * exp2(min(aces_stop, LUT_TOP_STOP))) / SDR_MID);

  float top_slope = 0.f;
  if (span < aces_span) {
    float aces_coefs[10];
    ComputeHighCoefs(aces_span / range, 0.f, aces_coefs);
    float knot = KNOTS * span / aces_span;
    int j = int(knot);
    float3 m = mul(renodx::tonemap::aces::M, float3(aces_coefs[j], aces_coefs[j + 1], aces_coefs[j + 2]));
    top_slope = (2.f * m.x * (knot - j) + m.y) * knot;  // per knot, rescaled to this curve's range
  }

  ComputeHighCoefs(span / range, top_slope, curve.coefs_high);
  [unroll]
  for (int i = 0; i < 10; ++i) curve.coefs_high[i] = log10(SDR_MID) + range * curve.coefs_high[i];
  curve.log_max_x = log10(SDR_MID) + span;
  return curve;
}

float ApplyToneScale(float x, Curve curve) {
  if (x < TOE_X) return lerp(curve.toe_black, TOE_Y, pow(x / TOE_X, curve.toe_power));
  float y = SegmentedSplineC9Fwd48Nits(SegmentedSplineC5Fwd(x), curve.coefs_high, curve.log_max_x, 0.f);
  return (y - SDR_BLACK) * (SDR_WHITE / (SDR_WHITE - SDR_BLACK));
}
}  // namespace vanilla_plus

#endif  // SRC_GAMES_GTA6_TONEMAP_VANILLA_PLUS_HLSLI_
