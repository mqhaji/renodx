// The step from the values the game blends its UI on to the swap chain's, shared by the GammaControl
// port and the UI blend at Present (presentation/output/ui_compose.hpp), and
// its inverse.
#ifndef SRC_GAMES_MGSV_PRESENTATION_OUTPUT_SWAP_CHAIN_ENCODING_HLSLI_
#define SRC_GAMES_MGSV_PRESENTATION_OUTPUT_SWAP_CHAIN_ENCODING_HLSLI_

#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"

// m_localParam holds the constants of the game's gamma curve, set for the
// GammaControl draw. The blend at Present binds a copy taken where the draw runs.

// The game's gamma curve with the Vanilla tone mapper, then gamma 2.2 for SDR or BT.2020 PQ for HDR.
float3 EncodeForSwapChain(float3 color) {
#if FIX_UNORM_SRGB
  color = renodx::color::srgb::DecodeSafe(color);
#endif
  if (RENODX_TONE_MAP_TYPE == 0.f) {
    // offset + scale * color^exponent, from the game's constants.
    const float3 exponent = max(g_psObject.m_localParam[2].rgb, 1e-6f);
    const float3 base = max(color, 0.f);
    color = g_psObject.m_localParam[0].rgb + g_psObject.m_localParam[1].rgb * float3(
        renodx::math::SafePow(base.r, exponent.r),
        renodx::math::SafePow(base.g, exponent.g),
        renodx::math::SafePow(base.b, exponent.b));
  }
  if (RENODX_GAMMA_CORRECTION) {
    color = renodx::color::correct::GammaSafe(color);
  }
  if (RENODX_SWAP_CHAIN_OUTPUT_PRESET == renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_SDR) {
    return renodx::color::gamma::EncodeSafe(color, 2.2f);
  }
  return renodx::color::pq::EncodeSafe(renodx::color::bt2020::from::BT709(color), RENODX_GRAPHICS_WHITE_NITS);
}

float3 DecodeFromSwapChain(float3 color) {
  if (RENODX_SWAP_CHAIN_OUTPUT_PRESET == renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_SDR) {
    color = renodx::color::gamma::DecodeSafe(color, 2.2f);
  } else {
    color = renodx::color::bt709::from::BT2020(renodx::color::pq::DecodeSafe(color, RENODX_GRAPHICS_WHITE_NITS));
  }
  if (RENODX_GAMMA_CORRECTION) {
    color = renodx::color::correct::GammaSafe(color, true);
  }
  if (RENODX_TONE_MAP_TYPE == 0.f) {
    const float3 scale = max(abs(g_psObject.m_localParam[1].rgb), 1e-6f) * (g_psObject.m_localParam[1].rgb < 0.f ? -1.f : 1.f);
    const float3 exponent = max(g_psObject.m_localParam[2].rgb, 1e-6f);
    const float3 base = max((color - g_psObject.m_localParam[0].rgb) / scale, 0.f);
    const float3 inv_exponent = rcp(exponent);
    color = float3(
        renodx::math::SafePow(base.r, inv_exponent.r),
        renodx::math::SafePow(base.g, inv_exponent.g),
        renodx::math::SafePow(base.b, inv_exponent.b));
  }
#if FIX_UNORM_SRGB
  color = renodx::color::srgb::EncodeSafe(color);
#endif
  return color;
}

// 10-bit TPDF output dithering in encoded code-value space (ST.2084 PQ or
// gamma 2.2) using the shared 128x128x32 two-channel IS-FAST blue-noise array.
// Subtracting the two uncorrelated uniform channels (rg.x - rg.y) produces an
// exact [-1, +1] LSB triangular PDF while linearly preserving the full blue-noise
// spatial hole. Prime spatial/layer offsets decorrelate R, G, and B to break up
// chroma as well as luma bands, and the 2x endpoint guard keeps exact 0.0 blacks
// and 1.0 peak whites intact with zero bias at >= 0.5 LSB.
float3 DitherForSwapChain10Bit(float3 encoded, float2 pixel, Texture2DArray<float2> dither_noise, float3 strength = 1.f, uint layer_offset = 0u) {
  if (all(strength <= 0.f)) return encoded;
  uint noise_w = 0u;
  uint noise_h = 0u;
  uint noise_layers = 0u;
  dither_noise.GetDimensions(noise_w, noise_h, noise_layers);
  if (noise_w == 0u || noise_h == 0u || noise_layers == 0u) return encoded;

  const uint mask_x = noise_w - 1u;
  const uint mask_y = noise_h - 1u;
  const uint mask_z = noise_layers - 1u;
  const uint2 p = uint2(pixel);
  const uint layer = (uint(CUSTOM_SHADOW_NOISE_FRAME) + layer_offset) & mask_z;
  const float2 nr = dither_noise.Load(int4(int(p.x & mask_x), int(p.y & mask_y), int(layer), 0));
  const float2 ng = dither_noise.Load(int4(int((p.x + 43u) & mask_x), int((p.y + 83u) & mask_y), int((layer + 11u) & mask_z), 0));
  const float2 nb = dither_noise.Load(int4(int((p.x + 89u) & mask_x), int((p.y + 37u) & mask_y), int((layer + 23u) & mask_z), 0));
  const float3 tpdf = float3(nr.x - nr.y, ng.x - ng.y, nb.x - nb.y);

  const float3 clamped = saturate(encoded);
  const float3 endpoint_guard = saturate(2.f * min(clamped, 1.f - clamped) * 1023.f / max(strength, 1.f));
  return saturate(clamped + tpdf * (strength / 1023.f) * endpoint_guard);
}

#endif  // SRC_GAMES_MGSV_PRESENTATION_OUTPUT_SWAP_CHAIN_ENCODING_HLSLI_
