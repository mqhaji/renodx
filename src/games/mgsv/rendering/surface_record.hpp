// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_SURFACE_RECORD_HPP_
#define RENODX_GAMES_MGSV_RENDERING_SURFACE_RECORD_HPP_

#include <d3d11.h>

#include <shared_mutex>

#include "d3d11_resources.hpp"

// What water leaves for temporal reconstruction, which otherwise sees only the
// bed or sky plane behind it: an FP32 image at the scene's render size that
// river draws (water/river.hpp, river.hlsli, on Enhanced) and Fourier ocean
// draws (water/ocean.hpp, ocean.hlsli, whenever reconstruction is on) write,
// and input preparation reads (reconstruction/d3d12.hpp). Red and green hold
// how far the surface's pattern moved on screen over the frame, in render
// pixels (current minus previous, y down); blue the surface's raw depth in full
// float precision; alpha is 1 where water drew. Present clears it.
namespace mgsv::rendering::surface_record {

struct State {
  std::shared_mutex mutex;
  d3d11_resources::Image image;
  // Kept when creation fails, so the next attempt waits for another size.
  UINT width = 0u;
  UINT height = 0u;
};
inline State state;

}  // namespace mgsv::rendering::surface_record

#endif  // RENODX_GAMES_MGSV_RENDERING_SURFACE_RECORD_HPP_
