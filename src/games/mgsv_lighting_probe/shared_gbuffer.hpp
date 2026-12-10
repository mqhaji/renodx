// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_SHARED_GBUFFER_HPP_
#define MGSV_LIGHTING_PROBE_SHARED_GBUFFER_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

#include <include/reshade.hpp>

// Timing experiment: does the G-buffer pass slow down when its targets are
// created shareable with D3D12? With the marker file next to the game, every
// full-size 8-bit color target the engine creates (the G-buffer's albedo,
// normal and specular, and the full-size temporaries of the same format) gets
// SHARED | SHARED_NTHANDLE. Sharing only matters at creation, so compare two
// launches, with and without the marker.
namespace mgsv_probe::shared_gbuffer {

inline constexpr wchar_t MARKER[] = L"mgsv_probe_shared_gbuffer.flag";
inline bool enabled = false;
inline std::atomic<uint32_t> shared_targets = 0u;

inline bool OnCreateResource(reshade::api::device* device, reshade::api::resource_desc& desc,
                             reshade::api::subresource_data* /*initial_data*/, reshade::api::resource_usage /*initial_state*/) {
  using reshade::api::resource_flags;
  using reshade::api::resource_usage;
  if (!enabled || device->get_api() != reshade::api::device_api::d3d11) return false;
  if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.format != reshade::api::format::b8g8r8a8_typeless
      || desc.texture.levels != 1u || desc.texture.depth_or_layers != 1u || desc.texture.samples != 1u || desc.texture.width < 1280u) return false;
  if ((desc.usage & resource_usage::render_target) == resource_usage::undefined
      || (desc.usage & resource_usage::shader_resource) == resource_usage::undefined
      || (desc.flags & (resource_flags::shared | resource_flags::shared_nt_handle)) != resource_flags::none) return false;
  // Leave the target as it is if the driver refuses to share this format.
  auto* native = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  const D3D11_TEXTURE2D_DESC test = {
      .Width = 16u,
      .Height = 16u,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_B8G8R8A8_TYPELESS,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
      .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
  };
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (FAILED(native->CreateTexture2D(&test, nullptr, &texture))) {
    static std::atomic_flag reported;
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::warning, "MGSV probe: the driver refuses to share B8G8R8A8_TYPELESS; targets left unshared.");
    }
    return false;
  }
  desc.flags |= resource_flags::shared | resource_flags::shared_nt_handle;
  const auto count = shared_targets.fetch_add(1u) + 1u;
  reshade::log::message(reshade::log::level::info,
                        ("MGSV probe: creating a shareable " + std::to_string(desc.texture.width) + "x" + std::to_string(desc.texture.height)
                         + " B8G8R8A8_TYPELESS target (" + std::to_string(count) + " so far).")
                            .c_str());
  return true;
}

// Reads the marker once, before the device exists.
inline void Use() {
  wchar_t path[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0u) return;
  enabled = std::filesystem::exists(std::filesystem::path(path).parent_path() / MARKER);
  if (enabled) {
    reshade::log::message(reshade::log::level::info, "MGSV probe: shared G-buffer experiment on.");
    reshade::register_event<reshade::addon_event::create_resource>(OnCreateResource);
  }
}

inline void Release() {
  if (enabled) {
    reshade::unregister_event<reshade::addon_event::create_resource>(OnCreateResource);
  }
}

}  // namespace mgsv_probe::shared_gbuffer

#endif  // MGSV_LIGHTING_PROBE_SHARED_GBUFFER_HPP_
