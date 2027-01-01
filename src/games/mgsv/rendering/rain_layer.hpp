// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_RAIN_LAYER_HPP_
#define RENODX_GAMES_MGSV_RENDERING_RAIN_LAYER_HPP_

#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>

#include <d3d11.h>
#include <wrl/client.h>

#include "shared_texture.hpp"

// Render-resolution exposed sRGB-encoded RGBA16F overlay written by near-camera
// rain draws (Primitive_TppFxRain_Boost) with hardware depth test and additive
// blending while temporal reconstruction (DLSS, FSR, XeSS, or Analytical TAA)
// is active, matching DrawParticle's additive blending. Exported directly to
// D3D12. Encode adds it in sRGB when bloom and Enhanced DoF are both off;
// otherwise the working image blends it in sRGB before bloom and DoF.
namespace mgsv::rendering::rain_layer {

struct State {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  std::shared_ptr<SharedTexture> allocation;
  // 1x1 marker SRV bound at t21 only when the draw outputs exposed sRGB-encoded additive rain into rtv.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> linear_marker;
  UINT width = 0u;
  UINT height = 0u;
  uint64_t active_scene = 0u;
};
inline State state;

inline void Destroy() {
  const std::unique_lock lock(state.mutex);
  state.texture.Reset();
  state.rtv.Reset();
  state.srv.Reset();
  state.allocation.reset();
  state.linear_marker.Reset();
  state.width = 0u;
  state.height = 0u;
  state.active_scene = 0u;
}

}  // namespace mgsv::rendering::rain_layer

#endif  // RENODX_GAMES_MGSV_RENDERING_RAIN_LAYER_HPP_
