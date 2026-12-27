/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_PRESENTED_SCENE_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_PRESENTED_SCENE_HPP_

#include <cstdint>
#include <optional>
#include <shared_mutex>

#include <d3d12.h>
#include <wrl/client.h>

#include "../rendering/camera_state.hpp"

// The presented main view's scene as reconstruction prepared it, handed to
// frame generation at the Present that shows it.
namespace mgsv::reconstruction {

struct PresentedScene {
  // Device depth (reverse Z) and motion from each pixel to where it was in the
  // previous scene, in UV units without jitter, both at render size. They are
  // textures on the bridge's D3D12 device in the COMMON state, and the next
  // scene's preparation overwrites them.
  Microsoft::WRL::ComPtr<ID3D12Resource> depth;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion;
  uint32_t width = 0u;
  uint32_t height = 0u;
  rendering::camera_state::CameraFrame camera;
};

// Reconstruction publishes a scene when its D3D12 work is queued, while a swap
// chain wants them; Present takes it. A Present that finds none shows a frame
// without a new scene.
struct PresentedSceneState {
  std::shared_mutex mutex;
  bool wanted = false;
  std::optional<PresentedScene> scene;
};
inline PresentedSceneState presented_scene;

}  // namespace mgsv::reconstruction

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_PRESENTED_SCENE_HPP_
