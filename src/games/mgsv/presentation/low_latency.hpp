/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_LOW_LATENCY_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_LOW_LATENCY_HPP_

#include <algorithm>
#include <atomic>
#include <cstdint>

#include <d3d11.h>

#include "../engine/game_frame.hpp"
#include "../reconstruction/provider_utils.hpp"
#include "antilag2.hpp"
#include "generation.hpp"
#include "reflex.hpp"
#include "xess.hpp"

// Unified Low Latency Mode dispatcher across NVIDIA Reflex, Intel XeLL, and
// AMD Radeon Anti-Lag 2. Selects the backend automatically from the active
// Frame Generation provider and detected GPU vendor.
namespace mgsv::presentation::low_latency {

enum class Backend : uint8_t {
  NONE,
  NVIDIA_REFLEX,
  INTEL_XELL,
  AMD_ANTILAG2,
};

inline Backend ActiveBackend() {
  using reconstruction::providers::GpuVendor;
  switch (startup_provider.load(std::memory_order_acquire)) {
    case Provider::NVIDIA_DLSS:
      return Backend::NVIDIA_REFLEX;
    case Provider::INTEL_XESS:
      return Backend::INTEL_XELL;
    case Provider::AMD_FSR:
      return (reconstruction::providers::GetVendor() == GpuVendor::AMD ? Backend::AMD_ANTILAG2 : Backend::NONE);
    case Provider::OFF:
    default:
      switch (reconstruction::providers::GetVendor()) {
        case GpuVendor::NVIDIA:
          return Backend::NVIDIA_REFLEX;
        case GpuVendor::AMD:
          return Backend::AMD_ANTILAG2;
        case GpuVendor::INTEL:
          return Backend::NONE;
        case GpuVendor::UNKNOWN:
        default:
          return (reflex::UnavailableReason() != reflex::NO_NVIDIA ? Backend::NVIDIA_REFLEX : Backend::NONE);
      }
  }
}

inline const char* BackendName(Backend backend) {
  switch (backend) {
    case Backend::NVIDIA_REFLEX: return "NVIDIA Reflex";
    case Backend::INTEL_XELL:    return "Intel XeLL";
    case Backend::AMD_ANTILAG2:  return "AMD Anti-Lag 2";
    case Backend::NONE:
    default:                     return nullptr;
  }
}

inline bool SupportsBoost() {
  return ActiveBackend() == Backend::NVIDIA_REFLEX;
}

inline bool KeptOn() {
  return reflex::KeptOn() || xess::KeptOn();
}

inline const char* UnavailableReason() {
  switch (ActiveBackend()) {
    case Backend::NVIDIA_REFLEX:
      return reflex::UnavailableReason();
    case Backend::INTEL_XELL:
      return xess::UnavailableReason();
    case Backend::AMD_ANTILAG2:
      return antilag2::UnavailableReason();
    case Backend::NONE:
    default:
      if (startup_provider.load(std::memory_order_acquire) == Provider::AMD_FSR) {
        return "Low Latency Mode with AMD FSR frame generation requires AMD Anti-Lag 2 (AMD Radeon RX 5000 series or newer).";
      }
      if (reconstruction::providers::GetVendor() == reconstruction::providers::GpuVendor::INTEL) {
        return "Intel XeLL requires DirectX 12 and activates automatically with Intel XeSS Frame Generation.";
      }
      return "No supported low-latency backend is available on this GPU.";
  }
}

inline void ApplySetting(uint32_t value) {
  const uint32_t clamped = std::min(value, 2u);
  reflex::wanted.store(clamped, std::memory_order_relaxed);
  xess::low_latency_wanted.store(clamped, std::memory_order_relaxed);
  antilag2::wanted.store(clamped, std::memory_order_relaxed);
}

inline void UseDevice(ID3D11Device* device) {
  if (startup_provider.load(std::memory_order_acquire) != Provider::OFF) return;
  if (reconstruction::providers::GetVendor() == reconstruction::providers::GpuVendor::AMD) {
    antilag2::UseDevice();
  } else if (reconstruction::providers::GetVendor() != reconstruction::providers::GpuVendor::INTEL) {
    reflex::UseDevice(device);
  }
}

inline void OnStage(engine::game_frame::Stage stage, uint32_t frame) {
  reflex::OnStage(stage, frame);
  xess::OnStage(stage, frame);
  antilag2::OnStage(stage);
}

}  // namespace mgsv::presentation::low_latency

#endif  // RENODX_GAMES_MGSV_PRESENTATION_LOW_LATENCY_HPP_
