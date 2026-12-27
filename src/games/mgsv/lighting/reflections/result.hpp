// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_RESULT_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_RESULT_HPP_

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../../../utils/data.hpp"
#include "../../rendering/inputs.hpp"
#include "../../rendering/shared_texture.hpp"

namespace mgsv::lighting::reflections::result {

struct Image {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
  std::shared_ptr<rendering::SharedTexture> shared;
};

// The Enhanced reflection images for one G-buffer material texture. Each
// material texture has one result, even when the diffuse and specular lighting
// targets alternate between several textures. The reflection composite checks
// the GPU-written readiness image, so CPU recording order cannot expose an old
// reflection.
struct Target {
  uint64_t generation = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  // [0]: complete reflected light, alpha marks a valid receiver.
  // [1]: environment sampling weight, alpha is directional visibility.
  // Both come from the same GGX sample.
  std::array<Image, 2> images;
  Image ready;  // R8_UNORM: 0 is unavailable, 1 means the result is complete.
  // Deferred composition writes the exact environment term already in scene
  // RGB, including what wet surfaces mirror in rain. Alpha is receiver fog transmission;
  // -1 means unavailable. The reflection composite replaces this term without
  // changing direct light.
  Image environment;
};

inline renodx::utils::data::ParallelFlatHashMap<ID3D11Resource*, std::shared_ptr<Target>, std::shared_mutex> targets;

inline std::shared_ptr<Target> Read(reshade::api::device* device, ID3D11Resource* material) {
  const auto selected = rendering::inputs::ReadSelection(device);
  std::shared_ptr<Target> result;
  if (selected.device == nullptr || material == nullptr) return result;
  targets.if_contains(material, [&](const auto& entry) {
    const auto& [native_material, capture] = entry;
    if (capture != nullptr && capture->generation == selected.generation) {
      result = capture;
    }
  });
  return result;
}

// The result of this material texture at this size, created on first use. Null
// when it could not be created.
inline std::shared_ptr<Target> Ensure(ID3D11DeviceContext* context, const rendering::inputs::Selection& selected, ID3D11Resource* material, UINT width, UINT height) {
  auto result = Read(selected.device, material);
  if (result != nullptr) return result;
  auto* device = reinterpret_cast<ID3D11Device*>(selected.device->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto created = std::make_shared<Target>();
  created->generation = selected.generation;
  created->width = width;
  created->height = height;
  D3D11_TEXTURE2D_DESC description = {
      .Width = width,
      .Height = height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
      .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
  };
  bool complete = true;
  for (auto& image : created->images) {
    if (FAILED(device->CreateTexture2D(&description, nullptr, &image.texture))
        || FAILED(device->CreateShaderResourceView(image.texture.Get(), nullptr, &image.srv))
        || FAILED(device->CreateUnorderedAccessView(image.texture.Get(), nullptr, &image.uav))) {
      complete = false;
      break;
    }
    image.shared = rendering::ExportTexture(image.texture.Get());
    if (image.shared == nullptr) {
      complete = false;
      break;
    }
  }
  if (complete) {
    description.BindFlags |= D3D11_BIND_RENDER_TARGET;
    complete = SUCCEEDED(device->CreateTexture2D(&description, nullptr, &created->environment.texture))
               && SUCCEEDED(device->CreateRenderTargetView(created->environment.texture.Get(), nullptr, &created->environment.rtv))
               && SUCCEEDED(device->CreateShaderResourceView(created->environment.texture.Get(), nullptr, &created->environment.srv));
  }
  if (complete) {
    created->environment.shared = rendering::ExportTexture(created->environment.texture.Get());
    description.MiscFlags = 0u;
    description.Format = DXGI_FORMAT_R8_UNORM;
    complete = created->environment.shared != nullptr
               && SUCCEEDED(device->CreateTexture2D(&description, nullptr, &created->ready.texture))
               && SUCCEEDED(device->CreateRenderTargetView(created->ready.texture.Get(), nullptr, &created->ready.rtv))
               && SUCCEEDED(device->CreateShaderResourceView(created->ready.texture.Get(), nullptr, &created->ready.srv))
               && SUCCEEDED(device->CreateUnorderedAccessView(created->ready.texture.Get(), nullptr, &created->ready.uav));
  }
  if (!complete) {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::warning, "MgsvLighting: reflection result allocation failed; keeping native reflections");
    }
    return nullptr;
  }
  const std::array<float, 4> unavailable = {0.f, 0.f, 0.f, -1.f};
  const std::array<float, 4> not_ready = {};
  context->ClearRenderTargetView(created->environment.rtv.Get(), unavailable.data());
  context->ClearRenderTargetView(created->ready.rtv.Get(), not_ready.data());
  std::shared_ptr<Target> retired;
  targets.lazy_emplace_l(
      material,
      [&](auto& entry) {
        auto& [native_material, published] = entry;
        if (published == nullptr || published->generation != selected.generation) {
          // Release retired COM views after leaving the map's lock.
          retired = std::exchange(published, created);
        }
        result = published;
      },
      [&](const auto& insert) {
        insert(material, created);
        result = created;
      });
  return result;
}

// Clearing a G-buffer material target also resets its reflection readiness.
inline bool OnClearRenderTarget(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv,
                                const float* /*color*/, uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/) {
  if (rtv.handle == 0u || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return false;
  Microsoft::WRL::ComPtr<ID3D11Resource> material;
  reinterpret_cast<ID3D11RenderTargetView*>(rtv.handle)->GetResource(&material);  // NOLINT(performance-no-int-to-ptr)
  if (const auto result = Read(cmd_list->get_device(), material.Get())) {
    const std::array<float, 4> not_ready = {};
    reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->ClearRenderTargetView(result->ready.rtv.Get(), not_ready.data());  // NOLINT(performance-no-int-to-ptr)
  }
  return false;
}

// Moves the entry out, so its COM objects are released after the map's lock is
// dropped: a release can trigger callbacks that take the lock again.
inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  std::shared_ptr<Target> retired;
  targets.erase_if(reinterpret_cast<ID3D11Resource*>(resource.handle), [&](auto& entry) {  // NOLINT(performance-no-int-to-ptr)
    auto& [native_material, published] = entry;
    retired = std::move(published);
    return true;
  });
}

inline void Reset() {
  std::vector<std::shared_ptr<Target>> retired;
  targets.for_each_m([&](auto& entry) {
    auto& [native_material, published] = entry;
    retired.push_back(std::move(published));
  });
  targets.clear();
}

}  // namespace mgsv::lighting::reflections::result

#endif  // RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_RESULT_HPP_
