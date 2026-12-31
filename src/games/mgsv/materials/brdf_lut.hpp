// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_MATERIALS_BRDF_LUT_HPP_
#define RENODX_GAMES_MGSV_MATERIALS_BRDF_LUT_HPP_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <mutex>
#include <numbers>
#include <shared_mutex>
#include <utility>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../rendering/d3d12_bridge.hpp"
#include "../rendering/d3d12_compute.hpp"

// Numerically integrated 64x64 R16G16_UNORM height-correlated Smith-GGX
// directional-albedo LUT indexed by (sqrt(NoV), roughness), shared between
// D3D11 (deferred composition) and D3D12 (sssr_trace, sssr_resolve).
//   R: W(NoV, r) = unit-Fresnel single-scattering directional albedo
//   G: G(NoV, r) = Schlick (1 - VoH)^5 grazing directional albedo
namespace mgsv::materials::brdf_lut {

inline constexpr uint32_t LUT_SIZE = 64u;
inline constexpr uint32_t SAMPLES = 512u;
inline constexpr uint32_t MAX_CREATE_ATTEMPTS = 3u;

struct State {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  rendering::d3d12_compute::SharedInput shared;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  uint32_t failures = 0u;
};

static State state;

// Must be called only while holding rendering::submission::ExecutionGuard,
// because it may initialize or access d3d12_bridge::backend.
inline bool EnsureCreated(ID3D11Device* device) {
  if (device == nullptr) return false;
  {
    const std::shared_lock lock(state.mutex);
    if (state.device.Get() == device) {
      if (state.srv != nullptr && state.shared.image.resource != nullptr) return true;
      if (state.failures >= MAX_CREATE_ATTEMPTS) return false;
    }
  }

  static std::once_flag once;
  static std::array<uint16_t, LUT_SIZE * LUT_SIZE * 2u> table = {};
  std::call_once(once, [] {
    constexpr double two_pi = 2.0 * std::numbers::pi_v<double>;
    constexpr double inv_samples = 1.0 / static_cast<double>(SAMPLES);
    constexpr double inv_max_index = 1.0 / static_cast<double>(LUT_SIZE - 1u);

    std::array<double, SAMPLES> t1_samples = {};
    std::array<double, SAMPLES> t2_base_samples = {};
    for (uint32_t i = 0u; i < SAMPLES; ++i) {
      const double u1 = (static_cast<double>(i) + 0.5) * inv_samples;
      uint32_t bits = i;
      bits = (bits << 16u) | (bits >> 16u);
      bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
      bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
      bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
      bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
      const double u2 = static_cast<double>(bits) * 2.3283064365386963e-10;
      const double r_disk = std::sqrt(u1);
      const double phi = two_pi * u2;
      t1_samples[i] = r_disk * std::cos(phi);
      t2_base_samples[i] = r_disk * std::sin(phi);
    }

    for (uint32_t ir = 0u; ir < LUT_SIZE; ++ir) {
      const double roughness = static_cast<double>(ir) * inv_max_index;
      const double alpha = std::max(roughness * roughness, 1e-4);
      const double a2 = alpha * alpha;
      for (uint32_t iv = 0u; iv < LUT_SIZE; ++iv) {
        const double sqrt_nov = static_cast<double>(iv) * inv_max_index;
        const double no_v = std::max(sqrt_nov * sqrt_nov, 1e-5);
        const double sin_v = std::sqrt(std::max(1.0 - (no_v * no_v), 0.0));
        const double vlen = std::sqrt((a2 * sin_v * sin_v) + (no_v * no_v));
        const double vhx = (alpha * sin_v) / vlen;
        const double vhz = no_v / vlen;
        const double s = 0.5 * (1.0 + vhz);
        const double sv = std::sqrt(a2 + ((1.0 - a2) * no_v * no_v));

        double sum_w = 0.0;
        double sum_g = 0.0;
        for (uint32_t i = 0u; i < SAMPLES; ++i) {
          const double t1 = t1_samples[i];
          const double t2 = ((1.0 - s) * std::sqrt(std::max(0.0, 1.0 - (t1 * t1)))) + (s * t2_base_samples[i]);
          const double nhz_proj = std::sqrt(std::max(0.0, 1.0 - (t1 * t1) - (t2 * t2)));
          const double nhx = (-t2 * vhz) + (nhz_proj * vhx);
          const double nhy = t1;
          const double nhz = (t2 * vhx) + (nhz_proj * vhz);

          const double hx = alpha * nhx;
          const double hy = alpha * nhy;
          const double hz = std::max(0.0, nhz);
          const double hlen = std::sqrt((hx * hx) + (hy * hy) + (hz * hz));
          const double hx_n = hx / hlen;
          const double hz_n = hz / hlen;

          const double voh = std::clamp((sin_v * hx_n) + (no_v * hz_n), 0.0, 1.0);
          const double no_l = (2.0 * voh * hz_n) - no_v;
          if (no_l <= 0.0) continue;

          const double sl = std::sqrt(a2 + ((1.0 - a2) * no_l * no_l));
          const double ratio = (no_v + sv) * no_l / ((no_l * sv) + (no_v * sl));
          const double om = 1.0 - voh;
          const double om2 = om * om;
          sum_w += ratio;
          sum_g += ratio * (om2 * om2 * om);
        }

        const size_t offset = ((static_cast<size_t>(ir) * LUT_SIZE) + iv) * 2u;
        table[offset] = static_cast<uint16_t>(std::lround(std::clamp(sum_w * inv_samples, 0.0, 1.0) * 65535.0));
        table[offset + 1u] = static_cast<uint16_t>(std::lround(std::clamp(sum_g * inv_samples, 0.0, 1.0) * 65535.0));
      }
    }
  });

  // Create and release COM objects outside state.mutex so callbacks cannot reenter it.
  Microsoft::WRL::ComPtr<ID3D11Device> retired_device;
  rendering::d3d12_compute::SharedInput retired_shared;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> retired_srv;
  {
    const std::unique_lock lock(state.mutex);
    if (state.device.Get() == device) {
      if (state.srv != nullptr && state.shared.image.resource != nullptr) return true;
      if (state.failures >= MAX_CREATE_ATTEMPTS) return false;
    } else {
      retired_device = std::move(state.device);
      retired_shared = std::move(state.shared);
      retired_srv = std::move(state.srv);
      state.device = device;
      state.failures = 0u;
    }
  }
  retired_device.Reset();
  retired_shared = {};
  retired_srv.Reset();

  rendering::d3d12_compute::SharedInput created_shared;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> created_srv;
  try {
    auto& bridge = rendering::d3d12_bridge::Get(device);
    const D3D11_SUBRESOURCE_DATA initial_data = {
        .pSysMem = table.data(),
        .SysMemPitch = LUT_SIZE * sizeof(uint16_t) * 2u,
    };
    created_shared = rendering::d3d12_compute::CreateSharedInput(
        &bridge, LUT_SIZE, LUT_SIZE, DXGI_FORMAT_R16G16_UNORM, 1u, &initial_data);
    rendering::d3d12_bridge::Check(
        device->CreateShaderResourceView(created_shared.texture.Get(), nullptr, &created_srv),
        "Create BRDF directional-albedo LUT view");
  } catch (const std::exception& error) {
    created_srv.Reset();
    created_shared = {};
    uint32_t failures = 0u;
    {
      const std::unique_lock lock(state.mutex);
      if (state.device.Get() == device) {
        failures = ++state.failures;
      }
    }
    if (failures == 1u) {
      reshade::log::message(
          reshade::log::level::error,
          std::format("MgsvMaterials: could not create the 64x64 BRDF LUT: {}", error.what()).c_str());
    }
    return false;
  }

  {
    const std::unique_lock lock(state.mutex);
    retired_device = std::move(state.device);
    retired_shared = std::move(state.shared);
    retired_srv = std::move(state.srv);
    state.device = device;
    state.shared = std::move(created_shared);
    state.srv = std::move(created_srv);
    state.failures = 0u;
  }
  return true;
}

inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetD3D11View(ID3D11Device* device) {
  const std::shared_lock lock(state.mutex);
  return (state.device.Get() == device ? state.srv : nullptr);
}

inline Microsoft::WRL::ComPtr<ID3D12Resource> GetD3D12Resource(ID3D11Device* device) {
  const std::shared_lock lock(state.mutex);
  return (state.device.Get() == device ? state.shared.image.resource : nullptr);
}

inline void Destroy() {
  Microsoft::WRL::ComPtr<ID3D11Device> retired_device;
  rendering::d3d12_compute::SharedInput retired_shared;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> retired_srv;
  {
    const std::unique_lock lock(state.mutex);
    retired_device = std::move(state.device);
    retired_shared = std::move(state.shared);
    retired_srv = std::move(state.srv);
    state.failures = 0u;
  }
}

}  // namespace mgsv::materials::brdf_lut

#endif  // RENODX_GAMES_MGSV_MATERIALS_BRDF_LUT_HPP_
