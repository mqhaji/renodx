/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DEPTH_OF_FIELD_HPP_
#define RENODX_GAMES_MGSV_POSTPROCESS_DEPTH_OF_FIELD_DEPTH_OF_FIELD_HPP_

#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <vector>

#include <include/reshade.hpp>

#include "../../../../utils/command_action.hpp"
#include "../../../../utils/settings.hpp"
#include "../../engine/frame_state.hpp"
#include "../../engine/shader_names.hpp"
#include "../../reconstruction/state.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../shared.h"
#include "enhanced.hpp"

// Steady far-blur edges under temporal reconstruction (see the reconstruction
// guide): DOF_ScatterCompositeFar draws into a private image, and the final
// composite port averages its coverage over time. With reconstruction Off the
// game's passes run unchanged.
namespace mgsv::postprocess::depth_of_field {

// Probe switch for side-by-side checks; not a setting.
inline std::atomic<bool> steady_far_edges = true;
// Set across DoF implementation transitions so stale far-coverage history is
// not blended back in when returning to Vanilla without a camera cut.
inline std::atomic<bool> history_invalidated = false;

inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* injection) {
  if (std::ranges::any_of(*registry, [](auto* setting) { return setting->key == "FxDepthOfFieldType"; })) return;
  const auto position = std::ranges::find_if(*registry, [](auto* setting) { return setting->key == "FxMotionBlurStrength"; });
  registry->insert(
      position,
      {
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::TEXT,
              .label = "Enhanced Depth of Field needs temporal reconstruction and D3D12 shaders.",
              .section = "Effects",
              .tint = 0xFF0000,
              .is_visible = [injection] { return injection->reconstruction_mode == 0.f || injection->d3d12_shaders_available < 0.5f; },
          },
          new renodx::utils::settings::Setting{
              .key = "FxDepthOfFieldType",
              .binding = &enhanced::mode,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 1.f,
              .label = "Depth of Field",
              .section = "Effects",
              .tooltip = "Vanilla preserves the game's native DoF passes. Enhanced always authors Vanilla Extra High scatter, even if Post Processing is lower: Limited Scatter in gameplay, Full Scatter when a cutscene or camera asks. The gather math can differ from the native sprite chain. Gameplay DoF Off is still respected. Enhanced Depth of Field needs temporal reconstruction.",
              .labels = {"Vanilla", "Enhanced"},
              .is_enabled = [injection] { return injection->reconstruction_mode != 0.f && injection->d3d12_shaders_available >= 0.5f; },
              .on_change_value = [](float, float current) { reshade::log::message(reshade::log::level::info, current >= 0.5f ? "Depth of Field: Enhanced" : "Depth of Field: Vanilla"); },
          },
      });
}

inline constexpr UINT HISTORY_CONSTANT_SLOT = 6u;  // The port's b6: .x = 1, .y = weight of this frame's coverage.
inline constexpr UINT FAR_LAYER_SLOT = 2u;         // t2 the far layer, t3 its coverage history.

struct Image {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
};

struct Resources {
  Microsoft::WRL::ComPtr<ID3D11Buffer> with_history;     // (1, 1/8)
  Microsoft::WRL::ComPtr<ID3D11Buffer> without_history;  // (1, 1): the game's coverage as drawn.
  Image far_layer;
  Image cover;  // This frame's coverage, copied into history after the draw.
  Image history;
  uint64_t last_cut_generation = 0u;
};

struct State {
  std::shared_mutex mutex;
  Resources resources;
};
inline State state;

// What one command list's far composite set up for its final composite, and the
// bindings each draw restores.
struct __declspec(uuid("3f6c2a51-8d0e-4b7a-9c41-6e2d5b8f0a17")) ListState {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> far_layer;  // Set when the far layer was drawn on its own.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
  rendering::d3d11_resources::DisplacedInputs<FAR_LAYER_SLOT, 2u> inputs;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
  UINT first_constant = 0u;
  UINT constant_count = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> cover;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> history;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->create_private_data<ListState>();
  }
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* list = cmd_list->get_private_data<ListState>(); list != nullptr) {
    *list = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->destroy_private_data<ListState>();
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(state.mutex);
  state.resources = {};
}

// The size of the texture behind a render target view; zero when it is not a 2D texture.
inline D3D11_TEXTURE2D_DESC TargetSize(ID3D11RenderTargetView* view) {
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  D3D11_TEXTURE2D_DESC description = {};
  if (SUCCEEDED(resource.As(&texture))) {
    texture->GetDesc(&description);
  }
  return description;
}

// Recreates image, filled with zeros, when its size differs. Call with state.mutex held.
inline bool EnsureImage(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& size, DXGI_FORMAT format, const char* name, Image* image) {
  if (image->texture != nullptr) {
    D3D11_TEXTURE2D_DESC existing;
    image->texture->GetDesc(&existing);
    if (existing.Width == size.Width && existing.Height == size.Height) return true;
  }
  *image = {};
  if (size.Width == 0u || size.Height == 0u) return false;
  const D3D11_TEXTURE2D_DESC description = {
      .Width = size.Width,
      .Height = size.Height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
  };
  // Two bytes per pixel matches DXGI_FORMAT_R16_FLOAT; eight covers larger formats if ever needed.
  const UINT bpp = (format == DXGI_FORMAT_R16_FLOAT ? 2u : 8u);
  const std::vector<uint8_t> zeros(static_cast<size_t>(size.Width) * size.Height * bpp);
  const D3D11_SUBRESOURCE_DATA initial = {.pSysMem = zeros.data(), .SysMemPitch = size.Width * bpp};
  if (FAILED(device->CreateTexture2D(&description, &initial, &image->texture))
      || FAILED(device->CreateRenderTargetView(image->texture.Get(), nullptr, &image->target))
      || FAILED(device->CreateShaderResourceView(image->texture.Get(), nullptr, &image->input))) {
    *image = {};
    return false;
  }
  reshade::log::message(reshade::log::level::info, ("depth of field: " + std::string(name) + " " + std::to_string(size.Width) + "x" + std::to_string(size.Height)).c_str());
  return true;
}

inline constexpr auto FAR_CALLBACK = [](auto& command) {
  using Context = std::remove_reference_t<decltype(command)>;
  auto* list = command.cmd_list->template get_private_data<ListState>();
  if (list == nullptr || !reconstruction::state::IsEnabled() || !steady_far_edges.load(std::memory_order_relaxed)) {
    return renodx::utils::command_action::CallbackResult<Context>{};
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
  context->OMGetRenderTargets(1u, &target, &depth_target);
  if (target == nullptr) return renodx::utils::command_action::CallbackResult<Context>{};
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> far_target;
  {
    const std::unique_lock lock(state.mutex);
    auto& resources = state.resources;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    // The final composite needs these to add the far layer back, so create
    // them before the layer leaves the game's target.
    if (resources.with_history == nullptr) {
      constexpr std::array<float, 8> weights = {1.f, 1.f / 8.f, 0.f, 0.f, 1.f, 1.f, 0.f, 0.f};
      const D3D11_BUFFER_DESC description = {.ByteWidth = 16u, .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_SUBRESOURCE_DATA with = {.pSysMem = weights.data()};
      const D3D11_SUBRESOURCE_DATA without = {.pSysMem = &weights[4]};
      if (FAILED(device->CreateBuffer(&description, &with, &resources.with_history))
          || FAILED(device->CreateBuffer(&description, &without, &resources.without_history))) {
        resources.with_history.Reset();
        resources.without_history.Reset();
        return renodx::utils::command_action::CallbackResult<Context>{};
      }
    }
    if (!EnsureImage(device.Get(), TargetSize(target.Get()), DXGI_FORMAT_R16G16B16A16_FLOAT, "far layer", &resources.far_layer)) {
      return renodx::utils::command_action::CallbackResult<Context>{};
    }
    far_target = resources.far_layer.target;
    list->far_layer = resources.far_layer.input;
  }
  // The game adds this layer to the near one with its color weighted by
  // 1 - destination alpha and the alphas summed, so drawn over zeros it is the
  // far layer alone.
  context->ClearRenderTargetView(far_target.Get(), std::array<float, 4>{}.data());
  context->OMSetRenderTargetsAndUnorderedAccessViews(1u, far_target.GetAddressOf(), depth_target.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
  list->target = std::move(target);
  list->depth_target = std::move(depth_target);
  return renodx::utils::command_action::CallbackResult<Context>{
      .finalize_callback = [](Context& finished, const void*) {
        auto* drawn = finished.cmd_list->template get_private_data<ListState>();
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(finished.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        native->OMSetRenderTargetsAndUnorderedAccessViews(1u, drawn->target.GetAddressOf(), drawn->depth_target.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
        drawn->target.Reset();
        drawn->depth_target.Reset();
      },
  };
};

// Binds the port's constants for every final composite, so a constant buffer
// the game left in the slot cannot switch the port's far-layer path on.
inline constexpr auto COMPOSITE_CALLBACK = [](auto& command) {
  using Context = std::remove_reference_t<decltype(command)>;
  auto* list = command.cmd_list->template get_private_data<ListState>();
  if (list == nullptr) return renodx::utils::command_action::CallbackResult<Context>{};
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context1)))) return renodx::utils::command_action::CallbackResult<Context>{};
  context1->PSGetConstantBuffers1(HISTORY_CONSTANT_SLOT, 1u, &list->constants, &list->first_constant, &list->constant_count);
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
  if (list->far_layer != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
    context->OMGetRenderTargets(1u, &target, &depth_target);
    const std::unique_lock lock(state.mutex);
    auto& resources = state.resources;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    // The far layer was drawn without the near one, so this path runs even
    // when the history images cannot be made; it then adds the layer as drawn.
    const auto size = (target != nullptr ? TargetSize(target.Get()) : D3D11_TEXTURE2D_DESC{});
    const bool history_ready = EnsureImage(device.Get(), size, DXGI_FORMAT_R16_FLOAT, "far coverage", &resources.cover)
                               && EnsureImage(device.Get(), size, DXGI_FORMAT_R16_FLOAT, "far coverage history", &resources.history);
    const uint64_t cut_generation = engine::frame_state::Get().cut_generation;
    const bool history_was_invalidated = history_invalidated.exchange(false, std::memory_order_acq_rel);
    const bool use_history = history_ready && !history_was_invalidated && (resources.last_cut_generation == cut_generation);
    resources.last_cut_generation = cut_generation;
    constants = (use_history ? resources.with_history : resources.without_history);
    list->inputs.Replace(context, {list->far_layer.Get(), (history_ready ? resources.history.input.Get() : nullptr)});
    if (history_ready) {
      const std::array<ID3D11RenderTargetView*, 2> targets = {target.Get(), resources.cover.target.Get()};
      context->OMSetRenderTargetsAndUnorderedAccessViews(2u, targets.data(), depth_target.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      list->target = std::move(target);
      list->depth_target = std::move(depth_target);
      list->cover = resources.cover.texture;
      list->history = resources.history.texture;
    }
  }
  context->PSSetConstantBuffers(HISTORY_CONSTANT_SLOT, 1u, constants.GetAddressOf());
  return renodx::utils::command_action::CallbackResult<Context>{
      .finalize_callback = [](Context& finished, const void*) {
        auto* drawn = finished.cmd_list->template get_private_data<ListState>();
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(finished.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        Microsoft::WRL::ComPtr<ID3D11DeviceContext1> native1;
        if (SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&native1)))) {
          native1->PSSetConstantBuffers1(HISTORY_CONSTANT_SLOT, 1u, drawn->constants.GetAddressOf(), &drawn->first_constant, &drawn->constant_count);
        }
        drawn->inputs.Restore(native);
        if (drawn->target != nullptr) {
          native->OMSetRenderTargetsAndUnorderedAccessViews(1u, drawn->target.GetAddressOf(), drawn->depth_target.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
          native->CopyResource(drawn->history.Get(), drawn->cover.Get());
        }
        *drawn = {};
      },
  };
};

// Register after the output-size routing, so these callbacks see the views it
// binds and restore their own changes before it restores the game's.
inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
    renodx::utils::command_action::Register(FAR_CALLBACK, {.shader_hash = engine::shaders::DOF_SCATTER_COMPOSITE_FAR_PS, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
    renodx::utils::command_action::Register(COMPOSITE_CALLBACK, {.shader_hash = engine::shaders::DOF_SCATTER_COMPOSITE_FINAL_PS, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
  } else if (reason == DLL_PROCESS_DETACH) {
    renodx::utils::command_action::Unregister(COMPOSITE_CALLBACK);
    renodx::utils::command_action::Unregister(FAR_CALLBACK);
    reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  }
}

}  // namespace mgsv::postprocess::depth_of_field

#endif
