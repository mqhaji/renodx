#ifndef SRC_GAMES_GTA6_OUTPUT_OUTPUT_HLSLI_
#define SRC_GAMES_GTA6_OUTPUT_OUTPUT_HLSLI_

#include "../common.hlsli"

// Buffers the output pass shares with the UI blit, which pre-inverts its
// brightness mapping.

// Per-draw buffer of the UI blit and the output pass.
static const uint DRAW_DITHER = 32;  // uint4: enabled, temporal, shaped, float amplitude
static const uint DRAW_DITHER_FRAME = 92;

// HDR output buffer of the UI blit and the output pass, with what the game
// writes (SETTINGS.md). Both UI scales are paper white, so the UI's low/high
// blend never changes anything.
static const uint HDR_HIGH_LUMINANCE_SCALE = 80;     // paper white, nits
static const uint HDR_SHOULDER_PEAK = 84;            // peak brightness, nits
static const uint HDR_SHOULDER_START = 92;           // fraction of the peak; always 0.9
static const uint HDR_SHOULDER_STRENGTH = 96;        // always 0.5: levels off at 1.1 x peak
static const uint HDR_LOW_LUMINANCE_SCALE = 104;     // paper white, nits
static const uint HDR_TRANSITION_START = 108;        // always 0.6
static const uint HDR_CURVE_PIVOT = 120;             // black level, nits
static const uint HDR_INPUT_LUMINANCE_SCALE = 140;   // always 1
static const uint HDR_OUTPUT_LUMINANCE_SCALE = 148;  // paper-white ratio, 1 at paper white 50

// Blue-noise dither (64x64, 32 slices), optionally per frame and triangular.
float3 ApplyDither(float3 color, uint2 position, SlotBuffer draw, Texture2DArray<float4> noise_texture) {
  uint4 dither = draw.Uint4(DRAW_DITHER);
  if (dither.x == 0) return color;

  uint slice = dither.y != 0 ? (draw.Uint(DRAW_DITHER_FRAME) & 31u) : 31u;
  float noise = noise_texture.Load(int4(position & 63u, slice, 0)).x * 2.f - 1.f;
  if (dither.z != 0) {
    noise = sign(noise) * (1.f - sqrt(1.f - abs(noise)));
  }
  return color + asfloat(dither.w) * noise;
}

#endif  // SRC_GAMES_GTA6_OUTPUT_OUTPUT_HLSLI_
