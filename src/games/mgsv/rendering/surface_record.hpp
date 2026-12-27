// SPDX-License-Identifier: MIT
#ifndef MGSV_WATER_SURFACE_RECORD_HPP_
#define MGSV_WATER_SURFACE_RECORD_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <shared_mutex>

// What water leaves for temporal reconstruction, which otherwise sees only the
// bed under it: an image at the scene's render size that the river draws write
// on Enhanced (water/river.hpp, river.hlsli) and input preparation reads
// (reconstruction/d3d12.hpp). Red and green hold how far the surface's pattern
// moved on screen over the frame, in render pixels (current minus previous, y
// down); blue the surface's raw depth; alpha is 1 where water drew. Present
// clears it.
namespace mgsv::rendering::surface_record {

struct State {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
  // Kept when creation fails, so the next attempt waits for another size.
  UINT width = 0u;
  UINT height = 0u;
};
inline State state;

}  // namespace mgsv::rendering::surface_record

#endif  // MGSV_WATER_SURFACE_RECORD_HPP_
