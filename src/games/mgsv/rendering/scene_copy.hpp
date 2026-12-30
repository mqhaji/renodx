// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_SCENE_COPY_HPP_
#define RENODX_GAMES_MGSV_RENDERING_SCENE_COPY_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <mutex>

#include <include/reshade.hpp>

// A copy of the scene target for the ports that blend with it in linear light.
// The target holds sRGB-encoded values, which the blend unit mixes as they are.
namespace mgsv::rendering::scene_copy {

// Present stores here whether a feature uses the copy: Sky or Fire is Enhanced.
inline std::atomic<bool> wanted = false;

// A 2-slot cache serves the main view and a secondary/reflection view without
// reallocating when their sizes differ.
struct State {
  struct Slot {
    UINT width = 0u;
    UINT height = 0u;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  };
  std::mutex mutex;
  std::array<Slot, 2> slots;
  size_t next_slot = 0u;
};
inline State state;

inline void Destroy() {
  const std::scoped_lock lock(state.mutex);
  state.slots = {};
  state.next_slot = 0u;
}

// Copies what the context's first render target holds, and returns the copy, or
// null if there is none.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CopyTarget(ID3D11DeviceContext* context, bool warn_on_format = true) {
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_view;
  context->OMGetRenderTargets(1u, &target_view, nullptr);
  if (target_view == nullptr) return nullptr;
  Microsoft::WRL::ComPtr<ID3D11Resource> target;
  target_view->GetResource(&target);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> target_texture;
  if (FAILED(target.As(&target_texture))) return nullptr;
  D3D11_TEXTURE2D_DESC description;
  target_texture->GetDesc(&description);
  D3D11_RENDER_TARGET_VIEW_DESC view_description;
  target_view->GetDesc(&view_description);
  // The ports' output can be negative, which only a float target keeps.
  if (view_description.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || view_description.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || view_description.Texture2D.MipSlice != 0u) {
    if (warn_on_format) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::warning, "MgsvSceneCopy: the scene target is not a single-sample 16-bit float image; clouds, flames and glass blend encoded values.");
      }
    }
    return nullptr;
  }
  // Kept past the lock: turning the features off releases the state's.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  {
    const std::scoped_lock lock(state.mutex);
    if (!wanted.load(std::memory_order_acquire)) return nullptr;
    State::Slot* chosen = nullptr;
    for (auto& slot : state.slots) {
      if (slot.image != nullptr && slot.width == description.Width && slot.height == description.Height && slot.format == view_description.Format) {
        chosen = &slot;
        break;
      }
    }
    if (chosen == nullptr) {
      chosen = &state.slots[state.next_slot];
      state.next_slot = (state.next_slot + 1u) % state.slots.size();
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_TEXTURE2D_DESC copy = {
          .Width = description.Width,
          .Height = description.Height,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = view_description.Format,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE,
      };
      chosen->image.Reset();
      chosen->input.Reset();
      chosen->width = 0u;
      chosen->height = 0u;
      chosen->format = DXGI_FORMAT_UNKNOWN;
      if (FAILED(device->CreateTexture2D(&copy, nullptr, &chosen->image))
          || FAILED(device->CreateShaderResourceView(chosen->image.Get(), nullptr, chosen->input.ReleaseAndGetAddressOf()))) {
        chosen->image.Reset();
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvSceneCopy: could not create the copy of the scene; clouds, flames and glass blend encoded values.");
        }
        return nullptr;
      }
      chosen->width = description.Width;
      chosen->height = description.Height;
      chosen->format = view_description.Format;
    }
    image = chosen->image;
    input = chosen->input;
  }
  context->CopySubresourceRegion(image.Get(), 0u, 0u, 0u, 0u, target_texture.Get(), 0u, nullptr);
  return input;
}

// The copy that a list's flames and glass read: the scene before the first of them.
struct __declspec(uuid("8E2B6D41-07C9-4F53-9A1E-64D3B85F20C7")) ListCopy {
  bool copied = false;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->create_private_data<ListCopy>();
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* list = cmd_list->get_private_data<ListCopy>()) {
    *list = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->destroy_private_data<ListCopy>();
}

// CopyTarget at a list's first call, and that copy after.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CopyTargetOnce(reshade::api::command_list* cmd_list) {
  auto* list = cmd_list->get_private_data<ListCopy>();
  if (list == nullptr) return nullptr;
  if (!list->copied) {
    list->copied = true;
    list->scene = CopyTarget(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  }
  return list->scene;
}

}  // namespace mgsv::rendering::scene_copy

#endif  // RENODX_GAMES_MGSV_RENDERING_SCENE_COPY_HPP_
