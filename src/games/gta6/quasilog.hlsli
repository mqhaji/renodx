#ifndef SRC_GAMES_GTA6_QUASILOG_HLSLI_
#define SRC_GAMES_GTA6_QUASILOG_HLSLI_

#include "./common.hlsli"

// QuasiLog shaper of the grading and tone-map LUTs (the game's name): log2
// with mid gray at code 428 of 1023, 14 stops per unit, offset so that code 0
// is black.
static const float QUASI_LOG_STOPS = 14.f;
static const float QUASI_LOG_GRAY = 0.18f;
static const float QUASI_LOG_GRAY_CODE = 428.f / 1023.f;
static const float QUASI_LOG_BLACK = QUASI_LOG_GRAY * exp2(-QUASI_LOG_STOPS * QUASI_LOG_GRAY_CODE);

namespace quasilog {
#define QUASILOG_FUNCTION_GENERATOR(T)                                                                       \
  T Decode(T code) {                                                                                         \
    return mad(QUASI_LOG_GRAY, exp2(QUASI_LOG_STOPS * (code - QUASI_LOG_GRAY_CODE)), -QUASI_LOG_BLACK);      \
  }                                                                                                          \
  T Encode(T color) {                                                                                        \
    return log2((color + QUASI_LOG_BLACK + 1e-7f) / QUASI_LOG_GRAY) / QUASI_LOG_STOPS + QUASI_LOG_GRAY_CODE; \
  }
QUASILOG_FUNCTION_GENERATOR(float)
QUASILOG_FUNCTION_GENERATOR(float3)
#undef QUASILOG_FUNCTION_GENERATOR
}  // namespace quasilog

#endif  // SRC_GAMES_GTA6_QUASILOG_HLSLI_
