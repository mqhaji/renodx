/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_ANTILAG2_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_ANTILAG2_HPP_

#include <windows.h>

#include <stdlib.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <include/reshade.hpp>

#include "../engine/game_frame.hpp"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include "sdk/antilag2/ffx_antilag2_dx11.h"
#include "sdk/antilag2/ffx_antilag2_dx12.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

// AMD Radeon Anti-Lag 2 through AMD's driver exports (amdxx64.dll for DX11
// when Frame Generation is Off, amdxc64.dll for DX12 when FSR Frame Generation
// runs). Anti-Lag 2 supports Off/On only (no Boost mode).
namespace mgsv::presentation::antilag2 {

inline std::atomic<uint32_t> wanted = 1u;

namespace internal {

// Private swap chain data read by FSR 3.1.1+ Frame Generation to tag real vs
// interpolated frames automatically.
inline constexpr GUID IID_IFFX_ANTILAG2_DATA = {
    0x5083ae5b, 0x8070, 0x4fca, {0x8e, 0xe5, 0x35, 0x82, 0xdd, 0x36, 0x7d, 0x13}};

struct SwapChainData {
  AMD::AntiLag2DX12::Context* context = nullptr;
  bool enabled = false;
};

enum class Api : uint8_t {
  NONE,
  DX11,
  DX12,
};

struct State {
  std::shared_mutex mutex;
  Api api = Api::NONE;
  AMD::AntiLag2DX11::Context dx11 = {};
  AMD::AntiLag2DX12::Context dx12 = {};
  bool initialized = false;
};
inline State state;

}  // namespace internal

inline void UseDevice() {
  const std::unique_lock lock(internal::state.mutex);
  if (internal::state.initialized) return;
  if (AMD::AntiLag2DX11::Initialize(&internal::state.dx11) == S_OK) {
    internal::state.api = internal::Api::DX11;
    internal::state.initialized = true;
    reshade::log::message(reshade::log::level::info, "MgsvLowLatency: AMD Anti-Lag 2 (DX11) ready.");
  } else {
    reshade::log::message(reshade::log::level::info, "MgsvLowLatency: AMD Anti-Lag 2 (DX11) unavailable on this GPU or driver.");
  }
}

inline void UseD3D12(ID3D12Device* device) {
  if (device == nullptr) return;
  const std::unique_lock lock(internal::state.mutex);
  if (internal::state.initialized && internal::state.api == internal::Api::DX12) return;
  if (internal::state.initialized && internal::state.api == internal::Api::DX11) {
    static_cast<void>(AMD::AntiLag2DX11::DeInitialize(&internal::state.dx11));
    internal::state.api = internal::Api::NONE;
    internal::state.initialized = false;
  }
  if (AMD::AntiLag2DX12::Initialize(&internal::state.dx12, device) == S_OK) {
    internal::state.api = internal::Api::DX12;
    internal::state.initialized = true;
    reshade::log::message(reshade::log::level::info, "MgsvLowLatency: AMD Anti-Lag 2 (DX12) ready.");
  } else {
    reshade::log::message(reshade::log::level::info, "MgsvLowLatency: AMD Anti-Lag 2 (DX12) unavailable on this GPU or driver.");
  }
}

inline void OnStage(engine::game_frame::Stage stage) {
  if (stage != engine::game_frame::Stage::START) return;
  const std::shared_lock lock(internal::state.mutex);
  if (!internal::state.initialized) return;
  const bool enable = wanted.load(std::memory_order_relaxed) != 0u;
  if (internal::state.api == internal::Api::DX11) {
    static_cast<void>(AMD::AntiLag2DX11::Update(&internal::state.dx11, enable, 0u));
  } else if (internal::state.api == internal::Api::DX12) {
    static_cast<void>(AMD::AntiLag2DX12::Update(&internal::state.dx12, enable, 0u));
  }
}

inline void BeforePresent(IDXGISwapChain4* swap_chain) {
  const std::shared_lock lock(internal::state.mutex);
  if (!internal::state.initialized || internal::state.api != internal::Api::DX12) return;
  static_cast<void>(AMD::AntiLag2DX12::MarkEndOfFrameRendering(&internal::state.dx12));
  if (swap_chain != nullptr) {
    const internal::SwapChainData data = {
        .context = &internal::state.dx12,
        .enabled = wanted.load(std::memory_order_relaxed) != 0u,
    };
    static_cast<void>(swap_chain->SetPrivateData(internal::IID_IFFX_ANTILAG2_DATA, sizeof(data), &data));
  }
}

inline void Stop() {
  const std::unique_lock lock(internal::state.mutex);
  if (!internal::state.initialized) return;
  if (internal::state.api == internal::Api::DX11) {
    static_cast<void>(AMD::AntiLag2DX11::DeInitialize(&internal::state.dx11));
  } else if (internal::state.api == internal::Api::DX12) {
    static_cast<void>(AMD::AntiLag2DX12::DeInitialize(&internal::state.dx12));
  }
  internal::state.api = internal::Api::NONE;
  internal::state.initialized = false;
}

inline const char* UnavailableReason() {
  const std::shared_lock lock(internal::state.mutex);
  if (internal::state.initialized) return nullptr;
  return "AMD Anti-Lag 2 requires an AMD Radeon RX 5000 series or newer GPU with Adrenalin 24.7.1+ drivers.";
}

}  // namespace mgsv::presentation::antilag2

#endif  // RENODX_GAMES_MGSV_PRESENTATION_ANTILAG2_HPP_
