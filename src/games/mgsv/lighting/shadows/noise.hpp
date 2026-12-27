// SPDX-License-Identifier: MIT
// Copyright and license notices: ../indirect/README.md#credits-and-license.

#ifndef RENODX_GAMES_MGSV_LIGHTING_SHADOWS_NOISE_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_SHADOWS_NOISE_HPP_

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../assets/noise/fast_noise_gr8.h"
#include "../../rendering/inputs.hpp"
#include "../logging.hpp"

// The IS-FAST noise texture that PCSS and the contact shadows' wide filter
// read, and the frame count that moves it and the diffuse trace's noise. The
// trace reads a copy that D3D12 shares (indirect/chain.hpp).
namespace mgsv::lighting::shadows {

inline reshade::api::resource noise_resource = {0};
inline reshade::api::resource_view noise_view = {0};
inline std::atomic<uint32_t> noise_frame = 0u;
inline bool noise_creation_failed = false;
inline std::shared_mutex noise_mutex;
inline reshade::api::device* noise_device = nullptr;

// Returns an owned reference, so destroying the device's lighting resources
// cannot invalidate a handle a caller still holds.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetNoiseView(reshade::api::device* device) {
  if (rendering::inputs::ReadSelection(device).device == nullptr) return {};
  {
    const std::shared_lock lock(noise_mutex);
    if (noise_device == device && noise_view.handle != 0) {
      return Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>(reinterpret_cast<ID3D11ShaderResourceView*>(noise_view.handle));  // NOLINT(performance-no-int-to-ptr)
    }
    if (noise_creation_failed || (noise_device != nullptr && noise_device != device)) return {};
  }
  const std::unique_lock lock(noise_mutex);
  if (noise_device != nullptr && noise_device != device) return {};
  noise_device = device;
  if (noise_view.handle == 0 && !noise_creation_failed) {
    static_assert(FAST_NOISE_RG8.size() == 128u * 128u * 32u * 2u);
    const reshade::api::resource_desc noise_desc(
        128u, 128u, 32u, 1u, reshade::api::format::r8g8_unorm, 1u,
        reshade::api::memory_heap::gpu_only, reshade::api::resource_usage::shader_resource);
    std::array<reshade::api::subresource_data, 32> initial_data = {};
    for (uint32_t slice = 0; slice < initial_data.size(); ++slice) {
      // ReShade's upload API takes a mutable pointer but does not modify input data.
      initial_data[slice] = {
          .data = const_cast<uint8_t*>(FAST_NOISE_RG8.data() + (slice * 128u * 128u * 2u)),
          .row_pitch = 256u,
          .slice_pitch = 128u * 128u * 2u,
      };
    }
    if (device->create_resource(noise_desc, initial_data.data(), noise_desc.usage, &noise_resource)
        && device->create_resource_view(noise_resource, reshade::api::resource_usage::shader_resource,
                                        reshade::api::resource_view_desc(reshade::api::resource_view_type::texture_2d_array,
                                                                         reshade::api::format::r8g8_unorm, 0u, 1u, 0u, 32u),
                                        &noise_view)) {
      LogLight(reshade::log::level::info, "IS-FAST noise created; 128x128x32 RG8_UNORM");
    } else {
      if (noise_resource.handle != 0) {
        device->destroy_resource(noise_resource);
        noise_resource = {0};
      }
      static std::atomic_flag failed = {};
      noise_creation_failed = true;
      LogLightOnce(&failed, reshade::log::level::warning, "IS-FAST noise unavailable until device recreation; PCSS uses a fixed disk");
    }
  }
  if (noise_view.handle == 0) return {};
  return Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>(reinterpret_cast<ID3D11ShaderResourceView*>(noise_view.handle));  // NOLINT(performance-no-int-to-ptr)
}

inline void DestroyNoise(reshade::api::device* device) {
  const std::unique_lock lock(noise_mutex);
  if (noise_device != nullptr && noise_device != device) return;
  noise_device = nullptr;
  if (noise_view.handle != 0) {
    device->destroy_resource_view(noise_view);
    noise_view = {0};
  }
  if (noise_resource.handle != 0) {
    device->destroy_resource(noise_resource);
    noise_resource = {0};
  }
  noise_frame.store(0u, std::memory_order_relaxed);
  noise_creation_failed = false;
}

}  // namespace mgsv::lighting::shadows

#endif  // RENODX_GAMES_MGSV_LIGHTING_SHADOWS_NOISE_HPP_
