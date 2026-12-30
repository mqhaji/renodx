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

#endif  // SRC_GAMES_MGSV_PRESENTATION_OUTPUT_SWAP_CHAIN_ENCODING_HLSLI_
