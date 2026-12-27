// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_SKY_STATE_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_SKY_STATE_HPP_

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <shared_mutex>

#include <d3d11.h>
#include <wrl/client.h>

#include "../../rendering/d3d11_state.hpp"

// What the sky's parts share: the modes Present last read, the tables the sky
// draws read and the constants kept from those draws. runtime.hpp makes the
// tables and binds them, and environment.hpp fills the sky environment map.
namespace mgsv::atmosphere::sky {

// Set at Present: Sky is on Enhanced, D3D12 runs Shader Model 6.8 and the
// sky state hooks are installed.
inline std::atomic<bool> enhanced = false;
// Set at Present: Global Illumination runs, whose main block then refreshes
// the tables.
inline std::atomic<bool> main_block_enabled = false;

inline constexpr size_t BOUND_TABLES = 4u;
using BoundViews = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, BOUND_TABLES>;
// The sky draw's cPSMaterial, for the map's flat floor and far fog, then, for
// the game's sky in the sky change map, its cPSObject down to localParam[1]
// and its cPSScene down to the exposure.
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 3> SKY_DRAW_RANGES = {{{.slot = 4u, .bytes = 128u}, {.slot = 5u, .bytes = 176u}, {.slot = 2u, .bytes = 384u}}};

// What the sky draws read, published once tables were submitted.
struct Published {
  std::shared_mutex mutex;
  BoundViews views;
  std::chrono::steady_clock::time_point block_submission;
};
static Published published;

}  // namespace mgsv::atmosphere::sky

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_SKY_STATE_HPP_
