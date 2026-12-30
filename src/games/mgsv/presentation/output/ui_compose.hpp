/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_OUTPUT_UI_COMPOSE_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_OUTPUT_UI_COMPOSE_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/post_fullscreen.h>
#include <embed/ui_compose.h>
#include <embed/ui_generation_image.h>
#include <include/reshade.hpp>

#include "../../lighting/shadows/noise.hpp"
#include "../../shared.h"

// The GammaControl port writes the scene to the back buffer and the UI layer
// (ui_layer.hpp) to two textures: the UI's color and the share of the scene it
// leaves. At Present, before ReShade draws, this file runs ReShade's effects on
// the scene, copies the result as the frame without the UI, and blends the UI
// over it as the game did (ui_compose.ps_5_0.hlsl), so the effects count as
// scene and the UI stays as the game drew it. For DLSS Frame Generation it
// then makes the UI image after ReShade's overlay, which counts as UI. The game
// replays recorded lists with the GammaControl draw, so the effects cannot run
// beside the draw; the two textures carry the frame's UI to Present, which
// empties them for a frame without the draw.
namespace mgsv::presentation::output::ui_compose {

// The bytes of the GammaControl draw's constants (b5) the encode reads.
inline constexpr UINT CONSTANT_BYTES = 208u;
// The bytes of the settings (b13), in whole registers.
inline constexpr UINT SETTINGS_BYTES = (sizeof(ShaderInjectData) + 15u) & ~15u;
inline constexpr uint16_t HALF_FLOAT_ONE = 0x3C00u;

// What a back buffer carries for the blend, as private data on its texture.
// It holds no reference to the back buffer, so a resize can release that.
class __declspec(uuid("449dfd55-75f1-404d-a465-70a9859ff3ba")) Outputs final : public IUnknown {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) return E_POINTER;
    if (riid != __uuidof(IUnknown) && riid != __uuidof(Outputs)) {
      *object = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    *object = this;
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return references.fetch_add(1u, std::memory_order_relaxed) + 1u; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = references.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (left == 0u) delete this;
    return left;
  }

  // The GammaControl port's second and third outputs.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> color_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> color_view;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> share_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> share_view;
  // The scene with ReShade's effects: the frame without the UI.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scene;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_view;
  // The GammaControl draw's constants and settings, copied where the draw
  // runs, so the blend decodes with what the draw encoded with also when the
  // game replays a list recorded before a settings change.
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
  Microsoft::WRL::ComPtr<ID3D11Buffer> settings;
  // DLSS Frame Generation's UI image, when the swap chain presents through it.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> ui_image;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> ui_image_target;

 private:
  std::atomic<ULONG> references = 1u;
};

// Creates the textures for back buffers described by `frame`. `scene` and
// `ui_image` are given by the stand-in, which shares them with D3D12; without
// them the scene's copy is made here and there is no UI image. Throws when a
// texture or view cannot be created.
inline Microsoft::WRL::ComPtr<Outputs> CreateOutputs(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& frame, ID3D11Texture2D* scene, ID3D11Texture2D* ui_image) {
  const auto check = [](HRESULT result, const char* operation) {
    if (FAILED(result)) throw std::runtime_error(operation);
  };
  Microsoft::WRL::ComPtr<Outputs> outputs;
  outputs.Attach(new Outputs());
  const D3D11_TEXTURE2D_DESC ui_description = {
      .Width = frame.Width,
      .Height = frame.Height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
  };
  // Created empty, as the GammaControl port writes where no UI drew: color 0 with alpha 1, and share 1.
  const size_t value_count = static_cast<size_t>(frame.Width) * frame.Height * 4u;
  std::vector<uint16_t> pixels(value_count);
  for (size_t alpha = 3u; alpha < value_count; alpha += 4u) {
    pixels[alpha] = HALF_FLOAT_ONE;
  }
  const D3D11_SUBRESOURCE_DATA contents = {.pSysMem = pixels.data(), .SysMemPitch = frame.Width * 4u * static_cast<UINT>(sizeof(uint16_t))};
  Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
  check(device->CreateTexture2D(&ui_description, &contents, &color), "create the UI color texture");
  std::ranges::fill(pixels, HALF_FLOAT_ONE);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> share;
  check(device->CreateTexture2D(&ui_description, &contents, &share), "create the UI share texture");
  check(device->CreateRenderTargetView(color.Get(), nullptr, &outputs->color_target), "create the UI color target");
  check(device->CreateShaderResourceView(color.Get(), nullptr, &outputs->color_view), "create the UI color view");
  check(device->CreateRenderTargetView(share.Get(), nullptr, &outputs->share_target), "create the UI share target");
  check(device->CreateShaderResourceView(share.Get(), nullptr, &outputs->share_view), "create the UI share view");
  outputs->scene = scene;
  if (outputs->scene == nullptr) {
    D3D11_TEXTURE2D_DESC scene_description = frame;
    scene_description.Usage = D3D11_USAGE_DEFAULT;
    scene_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    scene_description.CPUAccessFlags = 0u;
    scene_description.MiscFlags = 0u;
    check(device->CreateTexture2D(&scene_description, nullptr, &outputs->scene), "create the frame without the UI");
  }
  check(device->CreateShaderResourceView(outputs->scene.Get(), nullptr, &outputs->scene_view), "create the view of the frame without the UI");
  // Read only where the draw wrote UI, which it does after copying both. The
  // constants start as the Vanilla curve's identity, so a decode without a
  // copy stays finite: offset 0, and scale and exponent 1 (m_localParam[1]
  // and [2], registers 10 and 11).
  std::array<float, CONSTANT_BYTES / sizeof(float)> identity = {};
  std::fill_n(identity.begin() + (10 * 4), 8, 1.f);
  const D3D11_SUBRESOURCE_DATA identity_contents = {.pSysMem = identity.data()};
  const D3D11_BUFFER_DESC constants = {.ByteWidth = CONSTANT_BYTES, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  check(device->CreateBuffer(&constants, &identity_contents, &outputs->constants), "create the copy of the GammaControl constants");
  const D3D11_BUFFER_DESC settings = {.ByteWidth = SETTINGS_BYTES, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  check(device->CreateBuffer(&settings, nullptr, &outputs->settings), "create the copy of the GammaControl settings");
  if (ui_image != nullptr) {
    outputs->ui_image = ui_image;
    check(device->CreateRenderTargetView(ui_image, nullptr, &outputs->ui_image_target), "create the UI image target");
  }
  return outputs;
}

inline constexpr GUID SCENE_WITHOUT_UI_GUID = {0x7e4d1f2a, 0x9c3b, 0x4a5e, {0x8b, 0x1d, 0x6f, 0x2c, 0x4a, 0x9e, 0x3b, 0x11}};
inline constexpr GUID UI_IMAGE_GUID = {0x9d12e4b7, 0x5c38, 0x4b1a, {0x92, 0x4f, 0x6a, 0x8d, 0x3e, 0x1b, 0x7c, 0x22}};

inline void Attach(ID3D11Resource* back_buffer, Outputs* outputs) {
  if (FAILED(back_buffer->SetPrivateDataInterface(__uuidof(Outputs), outputs))) throw std::runtime_error("attach the UI outputs to the back buffer");
  if (outputs != nullptr && outputs->scene != nullptr) {
    back_buffer->SetPrivateDataInterface(SCENE_WITHOUT_UI_GUID, outputs->scene.Get());
  }
  if (outputs != nullptr && outputs->ui_image != nullptr) {
    back_buffer->SetPrivateDataInterface(UI_IMAGE_GUID, outputs->ui_image.Get());
  }
}

inline Microsoft::WRL::ComPtr<Outputs> Find(ID3D11Resource* back_buffer) {
  Microsoft::WRL::ComPtr<IUnknown> stored;
  Microsoft::WRL::ComPtr<Outputs> outputs;
  UINT size = sizeof(IUnknown*);
  if (SUCCEEDED(back_buffer->GetPrivateData(__uuidof(Outputs), &size, stored.GetAddressOf())) && stored != nullptr) {
    stored.As(&outputs);
  }
  return outputs;
}

namespace internal {

// Per swap chain, on ReShade's swap chain object: the passes and the views of
// its back buffers, released when ReShade destroys the swap chain, before a
// resize.
struct __declspec(uuid("5927c0ad-6b1a-4b03-8a79-11de532cd745")) SwapchainState {
  bool ready = false;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context;
  // The passes run in a state of their own, so the game's state stays as it was.
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> isolated;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> compose;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> generation_image;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster;
  D3D11_VIEWPORT viewport = {};
  struct BackBuffer {
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    Microsoft::WRL::ComPtr<Outputs> outputs;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    // The sRGB view ReShade's effects write through when they ask for sRGB writes; the
    // plain view for formats without one.
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> srgb_target;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
  };
  std::vector<BackBuffer> back_buffers;
};

inline void Log(reshade::log::level level, const std::string& message) {
  reshade::log::message(level, ("MgsvUi: " + message).c_str());
}

inline std::mutex runtimes_mutex;
inline std::vector<reshade::api::effect_runtime*> runtimes;

// The UI image waits for ReShade's overlay: set at Present when ReShade will
// draw, taken by reshade_present on the same thread in the same Present.
// ReShade skips reshade_present only before its runtime is initialized; the
// UI textures then keep that frame's UI until the next GammaControl draw
// writes them again.
struct Pending {
  reshade::api::effect_runtime* runtime = nullptr;
  reshade::api::swapchain* swapchain = nullptr;
  uint32_t index = 0u;
};
inline thread_local Pending pending;

inline DXGI_FORMAT SrgbFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case DXGI_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    default:                         return format;
  }
}

// Draws with the GammaControl draw's constants and settings.
inline void DrawFullscreen(SwapchainState* state, const Outputs& outputs, ID3D11RenderTargetView* target, ID3D11PixelShader* shader,
                           const std::array<ID3D11ShaderResourceView*, 4>& inputs) {
  auto* context = state->context.Get();
  context->OMSetRenderTargets(1u, &target, nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(state->vertex.Get(), nullptr, 0u);
  context->PSSetShader(shader, nullptr, 0u);
  context->PSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  context->PSSetConstantBuffers(5u, 1u, outputs.constants.GetAddressOf());
  context->PSSetConstantBuffers(13u, 1u, outputs.settings.GetAddressOf());
  context->RSSetState(state->raster.Get());
  context->RSSetViewports(1u, &state->viewport);
  context->Draw(3u, 0u);
}

// Makes DLSS's UI image from the presented frame and empties the UI textures.
// Runs in the isolated state.
inline void Finish(SwapchainState* state, const SwapchainState::BackBuffer& back_buffer) {
  const auto& outputs = *back_buffer.outputs.Get();
  if (outputs.ui_image_target != nullptr) {
    DrawFullscreen(state, outputs, outputs.ui_image_target.Get(), state->generation_image.Get(),
                   {back_buffer.view.Get(), outputs.scene_view.Get(), outputs.color_view.Get(), outputs.share_view.Get()});
  }
  constexpr std::array<float, 4> no_color = {0.f, 0.f, 0.f, 1.f};
  constexpr std::array<float, 4> full_share = {1.f, 1.f, 1.f, 1.f};
  state->context->ClearRenderTargetView(outputs.color_target.Get(), no_color.data());
  state->context->ClearRenderTargetView(outputs.share_target.Get(), full_share.data());
}

inline void OnInitSwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  if (swapchain->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  auto* native_device = reinterpret_cast<ID3D11Device*>(swapchain->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* state = swapchain->create_private_data<SwapchainState>();
  try {
    const auto check = [](HRESULT result, const char* operation) {
      if (FAILED(result)) throw std::runtime_error(operation);
    };
    Microsoft::WRL::ComPtr<ID3D11Device1> device;
    check(native_device->QueryInterface(IID_PPV_ARGS(&device)), "query ID3D11Device1");
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context;
    device->GetImmediateContext1(&context);
    state->context = context;
    const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
    check(device->CreateDeviceContextState(0u, &level, 1u, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &state->isolated), "create a device context state");
    check(device->CreateVertexShader(__post_fullscreen.data(), __post_fullscreen.size(), nullptr, &state->vertex), "create the fullscreen vertex shader");
    check(device->CreatePixelShader(__ui_compose.data(), __ui_compose.size(), nullptr, &state->compose), "create the UI blend shader");
    check(device->CreatePixelShader(__ui_generation_image.data(), __ui_generation_image.size(), nullptr, &state->generation_image), "create the UI image shader");
    const D3D11_RASTERIZER_DESC raster = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
    check(device->CreateRasterizerState(&raster, &state->raster), "create the rasterizer state");

    Microsoft::WRL::ComPtr<Outputs> created;
    for (uint32_t index = 0u; index < swapchain->get_back_buffer_count(); ++index) {
      auto* resource = reinterpret_cast<ID3D11Resource*>(swapchain->get_back_buffer(index).handle);  // NOLINT(performance-no-int-to-ptr)
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      check(resource->QueryInterface(IID_PPV_ARGS(&texture)), "query the back buffer's texture");
      D3D11_TEXTURE2D_DESC description;
      texture->GetDesc(&description);
      state->viewport = {.Width = static_cast<float>(description.Width), .Height = static_cast<float>(description.Height), .MaxDepth = 1.f};
      // The stand-in attaches its own, shared with D3D12; one set serves all of a swap chain's buffers.
      auto outputs = Find(resource);
      if (outputs == nullptr) {
        if (created == nullptr) created = CreateOutputs(native_device, description, nullptr, nullptr);
        Attach(resource, created.Get());
        outputs = created;
      }
      auto& back_buffer = state->back_buffers.emplace_back();
      back_buffer.resource = resource;
      back_buffer.outputs = outputs;
      check(native_device->CreateRenderTargetView(resource, nullptr, &back_buffer.target), "create the back buffer's target");
      const D3D11_RENDER_TARGET_VIEW_DESC srgb = {.Format = SrgbFormat(description.Format), .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
      if (srgb.Format == description.Format || FAILED(native_device->CreateRenderTargetView(resource, &srgb, &back_buffer.srgb_target))) {
        back_buffer.srgb_target = back_buffer.target;
      }
      if (outputs->ui_image_target != nullptr) {
        check(native_device->CreateShaderResourceView(resource, nullptr, &back_buffer.view), "create the back buffer's view");
      }
    }
    state->ready = true;
  } catch (const std::exception& error) {
    // Without the textures the UI layer is not used, and the UI draws into the image.
    for (uint32_t index = 0u; index < swapchain->get_back_buffer_count(); ++index) {
      auto* resource = reinterpret_cast<ID3D11Resource*>(swapchain->get_back_buffer(index).handle);  // NOLINT(performance-no-int-to-ptr)
      resource->SetPrivateDataInterface(__uuidof(Outputs), nullptr);
      resource->SetPrivateDataInterface(SCENE_WITHOUT_UI_GUID, nullptr);
      resource->SetPrivateDataInterface(UI_IMAGE_GUID, nullptr);
    }
    state->back_buffers.clear();
    Log(reshade::log::level::error, std::string("the UI cannot be blended at Present, so it draws into the image and ReShade's effects apply over it: ") + error.what());
  }
}

inline void OnDestroySwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  if (swapchain->get_device()->get_api() == reshade::api::device_api::d3d11) {
    for (uint32_t index = 0u; index < swapchain->get_back_buffer_count(); ++index) {
      auto* resource = reinterpret_cast<ID3D11Resource*>(swapchain->get_back_buffer(index).handle);  // NOLINT(performance-no-int-to-ptr)
      if (resource != nullptr) {
        resource->SetPrivateDataInterface(SCENE_WITHOUT_UI_GUID, nullptr);
        resource->SetPrivateDataInterface(UI_IMAGE_GUID, nullptr);
      }
    }
    swapchain->destroy_private_data<SwapchainState>();
  }
}

inline void OnInitEffectRuntime(reshade::api::effect_runtime* runtime) {
  const std::scoped_lock lock(runtimes_mutex);
  runtimes.push_back(runtime);
}

inline void OnDestroyEffectRuntime(reshade::api::effect_runtime* runtime) {
  const std::scoped_lock lock(runtimes_mutex);
  std::erase(runtimes, runtime);
}

// After ReShade's overlay, in the same Present.
inline void OnReShadePresent(reshade::api::effect_runtime* runtime) {
  if (pending.runtime != runtime) return;
  const Pending taken = std::exchange(pending, {});
  auto* state = taken.swapchain->get_private_data<SwapchainState>();
  if (state == nullptr || !state->ready || taken.index >= state->back_buffers.size()) return;
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> game_state;
  state->context->SwapDeviceContextState(state->isolated.Get(), &game_state);
  Finish(state, state->back_buffers[taken.index]);
  state->context->ClearState();
  state->context->SwapDeviceContextState(game_state.Get(), nullptr);
}

}  // namespace internal

// Runs from the add-on's present event, before ReShade's effects and overlay.
inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (internal::pending.runtime != nullptr && internal::pending.swapchain != nullptr) {
    const internal::Pending stale = std::exchange(internal::pending, {});
    if (auto* stale_state = stale.swapchain->get_private_data<internal::SwapchainState>();
        stale_state != nullptr && stale_state->ready && stale.index < stale_state->back_buffers.size()) {
      Microsoft::WRL::ComPtr<ID3DDeviceContextState> game_state;
      stale_state->context->SwapDeviceContextState(stale_state->isolated.Get(), &game_state);
      internal::Finish(stale_state, stale_state->back_buffers[stale.index]);
      stale_state->context->ClearState();
      stale_state->context->SwapDeviceContextState(game_state.Get(), nullptr);
    }
  }
  internal::pending = {};
  auto* state = swapchain->get_private_data<internal::SwapchainState>();
  if (state == nullptr || !state->ready) return;
  const uint32_t index = swapchain->get_current_back_buffer_index();
  if (index >= state->back_buffers.size()) return;
  const auto& back_buffer = state->back_buffers[index];
  const auto& outputs = *back_buffer.outputs.Get();
  reshade::api::effect_runtime* runtime = nullptr;
  {
    const std::scoped_lock lock(internal::runtimes_mutex);
    for (auto* candidate : internal::runtimes) {
      if (candidate->get_device() == swapchain->get_device() && candidate->get_back_buffer(0u) == swapchain->get_back_buffer(0u)) {
        runtime = candidate;
        break;
      }
    }
  }
  auto* context = state->context.Get();
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> game_state;
  context->SwapDeviceContextState(state->isolated.Get(), &game_state);
  // ReShade then skips its own run of the effects at this Present.
  if (runtime != nullptr) {
    runtime->render_effects(queue->get_immediate_command_list(), {reinterpret_cast<uint64_t>(back_buffer.target.Get())},
                            {reinterpret_cast<uint64_t>(back_buffer.srgb_target.Get())});
    context->ClearState();
  }
  context->CopyResource(outputs.scene.Get(), back_buffer.resource.Get());
  const auto noise_view = lighting::shadows::GetNoiseView(swapchain->get_device());
  internal::DrawFullscreen(state, outputs, back_buffer.target.Get(), state->compose.Get(),
                           {outputs.scene_view.Get(), outputs.color_view.Get(), outputs.share_view.Get(), noise_view.Get()});
  // The UI image waits for ReShade's overlay; without a runtime or a UI image there is nothing to wait for.
  if (runtime == nullptr || outputs.ui_image_target == nullptr) {
    internal::Finish(state, back_buffer);
  } else {
    internal::pending = {.runtime = runtime, .swapchain = swapchain, .index = index};
  }
  context->ClearState();
  context->SwapDeviceContextState(game_state.Get(), nullptr);
}

inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_swapchain>(internal::OnInitSwapchain);
    reshade::register_event<reshade::addon_event::destroy_swapchain>(internal::OnDestroySwapchain);
    reshade::register_event<reshade::addon_event::init_effect_runtime>(internal::OnInitEffectRuntime);
    reshade::register_event<reshade::addon_event::destroy_effect_runtime>(internal::OnDestroyEffectRuntime);
    reshade::register_event<reshade::addon_event::reshade_present>(internal::OnReShadePresent);
  } else if (reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<reshade::addon_event::reshade_present>(internal::OnReShadePresent);
    reshade::unregister_event<reshade::addon_event::destroy_effect_runtime>(internal::OnDestroyEffectRuntime);
    reshade::unregister_event<reshade::addon_event::init_effect_runtime>(internal::OnInitEffectRuntime);
    reshade::unregister_event<reshade::addon_event::destroy_swapchain>(internal::OnDestroySwapchain);
    reshade::unregister_event<reshade::addon_event::init_swapchain>(internal::OnInitSwapchain);
  }
}

}  // namespace mgsv::presentation::output::ui_compose

#endif  // RENODX_GAMES_MGSV_PRESENTATION_OUTPUT_UI_COMPOSE_HPP_
