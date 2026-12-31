/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_OUTPUT_UI_LAYER_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_OUTPUT_UI_LAYER_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/post_fullscreen.h>
#include <embed/ui_layer_flatten.h>
#include <include/reshade.hpp>

#include "../../../../utils/command_action.hpp"
#include "../../engine/shader_names.hpp"
#include "../../engine/views.hpp"
#include "../../lighting/shadows/noise.hpp"
#include "../../reconstruction/output_size/runtime.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "ui_compose.hpp"

// The game blends its UI into the finished image, the texture its last pass
// (GammaControl) reads. This file draws the UI into a layer instead, one for
// all images of a size, and the GammaControl port passes the layer on to the blend at
// Present (ui_compose.hpp), so the image itself stays free of UI. The layer
// holds the UI's color and, in alpha,
// the share of the image still visible under it: 1 where no UI drew. A second
// texture, the tint, holds per-channel factors that multiply the image: 1
// where no UI multiplied it. The game's result is color + share x tint x
// image. A UI draw keeps its color blend on the layer. A destination factor
// with one value for all channels goes into the share through the alpha
// blend, with the color blend's operation for its sign. A per-channel factor
// (the 2D renderer's multiply mode) cannot, because alpha blend factors cannot
// be per channel, so the same geometry is drawn into the tint first with that
// factor. Every blend the 2D renderer can select fits this form
// (Draw2DRenderer::SetAlpha). Before a 2D draw that is not UI, and before a
// copy or 2D draw that reads the image after UI in the same list, the layer
// is blended into the image and emptied, so the result stays the game's and
// only the separation is lost for the UI drawn until then.
//
// Not covered: a draw outside the 2D classes into the image after UI lands
// under the UI; a reader of the image in a list that drew no UI before it sees
// the image without UI; and blends that read the image's alpha find it without
// the UI's alpha writes.
//
// The game records the GammaControl draw before the frame's UI and replays
// finished command lists while nothing in them changes, so no state here
// follows the order of recording across lists. Each list knows only what it
// recorded itself, and a list that cannot know whether the layer holds UI
// blends it into the image, which changes nothing when the layer is empty.
namespace mgsv::presentation::output::ui_layer {

// Off draws the UI into the image as the game does. Layers that exist stay empty.
static std::atomic_bool enabled = true;

namespace internal {

// Private data on a finished image's texture: its layer's views.
inline constexpr GUID LAYER_TARGET_GUID = {.Data1 = 0x72368EC1u, .Data2 = 0xAF75u, .Data3 = 0x499Du, .Data4 = {0xAEu, 0xFCu, 0xE1u, 0xBAu, 0x46u, 0xB3u, 0xE6u, 0x2Cu}};
inline constexpr GUID LAYER_VIEW_GUID = {.Data1 = 0x15F8862Fu, .Data2 = 0x3489u, .Data3 = 0x479Bu, .Data4 = {0xADu, 0x2Bu, 0x33u, 0xCDu, 0xF5u, 0xC8u, 0x86u, 0x8Du}};
inline constexpr GUID TINT_TARGET_GUID = {.Data1 = 0xA49BA46Eu, .Data2 = 0x80D1u, .Data3 = 0x4072u, .Data4 = {0x96u, 0xA5u, 0xEEu, 0x37u, 0x01u, 0x4Du, 0x2Eu, 0xD4u}};
inline constexpr GUID TINT_VIEW_GUID = {.Data1 = 0x601248E8u, .Data2 = 0xA673u, .Data3 = 0x4369u, .Data4 = {0xB7u, 0xAAu, 0xC4u, 0x76u, 0x4Au, 0x52u, 0xD5u, 0x55u}};
// Private data on one of the game's blend states: whether the layer can hold
// its blend, and the states to draw into the layer and the tint with where
// they differ from the game's.
inline constexpr GUID LAYER_BLEND_GUID = {.Data1 = 0x1720633Au, .Data2 = 0x4AD4u, .Data3 = 0x4180u, .Data4 = {0xBCu, 0x42u, 0x84u, 0x49u, 0xFBu, 0xDFu, 0x4Fu, 0x18u}};
inline constexpr GUID LAYER_BLEND_STATE_GUID = {.Data1 = 0x1EFAD15Au, .Data2 = 0xC36Fu, .Data3 = 0x4083u, .Data4 = {0x96u, 0xA4u, 0xEFu, 0x8Fu, 0xB2u, 0xEFu, 0x4Bu, 0x88u}};
inline constexpr GUID TINT_BLEND_STATE_GUID = {.Data1 = 0xAA809A39u, .Data2 = 0xE888u, .Data3 = 0x4589u, .Data4 = {0x8Cu, 0xBCu, 0x58u, 0xD8u, 0x34u, 0xEAu, 0xC8u, 0x99u}};
// Private data on one of the game's depth-stencil states: the same tests
// without writes, for the tint's draw.
inline constexpr GUID TINT_DEPTH_STATE_GUID = {.Data1 = 0x47AA6DC8u, .Data2 = 0x806Eu, .Data3 = 0x4290u, .Data4 = {0xA8u, 0x3Du, 0xEAu, 0x9Fu, 0x83u, 0x16u, 0x5Fu, 0x0Du}};
inline constexpr uint8_t BLEND_UNSUPPORTED = 1u;
inline constexpr uint8_t BLEND_UNCHANGED = 2u;
inline constexpr uint8_t BLEND_REPLACED = 3u;
// Added to the kind of a blend whose destination factor is per channel.
inline constexpr uint8_t BLEND_TINTED = 4u;

// No UI color, the whole image visible.
inline constexpr std::array<float, 4> EMPTY_LAYER = {0.f, 0.f, 0.f, 1.f};
inline constexpr std::array<float, 4> EMPTY_TINT = {1.f, 1.f, 1.f, 1.f};
inline constexpr uint8_t COLOR_WRITES = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
// The pixel shader slots searched for the image when a 2D draw may read it.
inline constexpr UINT READ_SLOTS = 8u;

struct __declspec(uuid("060b5be3-0d4b-4dd6-ab9e-ffa3be7ef46c")) DeviceState {
  // Held while a layer is created, so two recordings do not make two.
  std::mutex mutex;
  // Set under the mutex when a layer could not be created; none is tried again.
  bool layer_failed = false;
  bool ready = false;
  // The layer and tint of the images of this size, set under the mutex.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> layer_view;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> layer_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tint_view;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> tint_target;
  UINT layer_width = 0u;
  UINT layer_height = 0u;
  // The draw that blends a layer into its image: color + share x tint x image.
  Microsoft::WRL::ComPtr<ID3D11VertexShader> flatten_vertex;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> flatten_pixel;
  Microsoft::WRL::ComPtr<ID3D11BlendState> flatten_blend;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> flatten_raster;
  // The layer form of a draw with no blend state: it replaces the image.
  Microsoft::WRL::ComPtr<ID3D11BlendState> opaque_blend;
  // The tint's form of a draw with no depth-stencil state: D3D11's default tests without writes.
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> default_tint_depth;
};

static std::atomic_flag redirect_reported;
static std::atomic_flag unknown_output_reported;

struct __declspec(uuid("3349adda-b3c3-48c7-9bdf-8a65e8adf75c")) ListState {
  // The image whose layer this list last drew UI into or emptied, and which of
  // the two. Without an image the list does not know what the layer holds.
  Microsoft::WRL::ComPtr<ID3D11Resource> layer_image;
  // The game's view of that image, set while its layer holds this list's UI.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> layer_image_target;
  bool layer_filled = false;
  // What one draw's callback changed, for the callback that runs after the draw.
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  std::array<float, 4> blend_factor = {};
  UINT sample_mask = 0u;
  bool blend_replaced = false;
  // The textures the composite displaced from the layer, tint, and dither noise slots (t1..t3).
  rendering::d3d11_resources::DisplacedInputs<1u, 3u> displaced_inputs;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> composed_layer;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> composed_tint;
  // The composite's own target, set while a second one is bound beside it.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> composed_output;
  // Where the composite's settings go for the blend at Present.
  Microsoft::WRL::ComPtr<ID3D11Buffer> composed_settings;
};

enum class FlattenCause : uint8_t {
  DRAW,
  READ,
};

inline void Log(reshade::log::level level, const std::string& message) {
  reshade::log::message(level, ("MgsvUi: " + message).c_str());
}

template <typename T>
inline Microsoft::WRL::ComPtr<T> ReadInterface(ID3D11DeviceChild* object, const GUID& key) {
  Microsoft::WRL::ComPtr<IUnknown> stored;
  Microsoft::WRL::ComPtr<T> result;
  UINT size = sizeof(IUnknown*);
  if (SUCCEEDED(object->GetPrivateData(key, &size, stored.GetAddressOf())) && stored != nullptr) {
    stored.As(&result);
  }
  return result;
}

// Blends an image's layer into the image through image_target and empties the
// layer, which the list then knows to be empty. Puts back the state it sets
// and the pixel shader's inputs; binding the image as a target would also
// unbind it as an input of another stage, which a 2D list does not have.
inline void Flatten(reshade::api::command_list* command_list, ListState* list, ID3D11Resource* image, ID3D11RenderTargetView* image_target, FlattenCause cause) {
  const auto* device_state = command_list->get_device()->get_private_data<DeviceState>();
  const auto layer_target = ReadInterface<ID3D11RenderTargetView>(image, LAYER_TARGET_GUID);
  const auto layer_view = ReadInterface<ID3D11ShaderResourceView>(image, LAYER_VIEW_GUID);
  const auto tint_target = ReadInterface<ID3D11RenderTargetView>(image, TINT_TARGET_GUID);
  const auto tint_view = ReadInterface<ID3D11ShaderResourceView>(image, TINT_VIEW_GUID);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (device_state == nullptr || !device_state->ready || layer_target == nullptr || layer_view == nullptr || tint_target == nullptr
      || tint_view == nullptr || image_target == nullptr || FAILED(image->QueryInterface(IID_PPV_ARGS(&texture)))) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  D3D11_TEXTURE2D_DESC description;
  texture->GetDesc(&description);

  Microsoft::WRL::ComPtr<ID3D11InputLayout> layout;
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex;
  Microsoft::WRL::ComPtr<ID3D11HullShader> hull;
  Microsoft::WRL::ComPtr<ID3D11DomainShader> domain;
  Microsoft::WRL::ComPtr<ID3D11GeometryShader> geometry;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel;
  // Every slot, because binding the image as a target unbinds it wherever it is an input.
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputs = {};
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  UINT viewport_count = static_cast<UINT>(viewports.size());
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  std::array<float, 4> blend_factor = {};
  UINT sample_mask = 0u;
  context->IAGetInputLayout(&layout);
  context->IAGetPrimitiveTopology(&topology);
  context->VSGetShader(&vertex, nullptr, nullptr);
  context->HSGetShader(&hull, nullptr, nullptr);
  context->DSGetShader(&domain, nullptr, nullptr);
  context->GSGetShader(&geometry, nullptr, nullptr);
  context->PSGetShader(&pixel, nullptr, nullptr);
  context->PSGetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  context->RSGetState(&raster);
  context->RSGetViewports(&viewport_count, viewports.data());
  context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), &depth);
  context->OMGetBlendState(&blend, blend_factor.data(), &sample_mask);
  // Slots past the last bound target can hold unordered-access views, which stay.
  UINT target_count = 0u;
  for (UINT index = 0u; index < targets.size(); ++index) {
    if (targets[index] != nullptr) {
      target_count = index + 1u;
    }
  }

  // With no depth-stencil view bound, the game's depth and stencil tests pass.
  const D3D11_VIEWPORT viewport = {.TopLeftX = 0.f, .TopLeftY = 0.f, .Width = static_cast<float>(description.Width), .Height = static_cast<float>(description.Height), .MinDepth = 0.f, .MaxDepth = 1.f};
  context->OMSetRenderTargetsAndUnorderedAccessViews(1u, &image_target, nullptr, 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
  context->OMSetBlendState(device_state->flatten_blend.Get(), nullptr, 0xFFFFFFFFu);
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(device_state->flatten_vertex.Get(), nullptr, 0u);
  context->HSSetShader(nullptr, nullptr, 0u);
  context->DSSetShader(nullptr, nullptr, 0u);
  context->GSSetShader(nullptr, nullptr, 0u);
  context->PSSetShader(device_state->flatten_pixel.Get(), nullptr, 0u);
  const std::array<ID3D11ShaderResourceView*, 2> layer_inputs = {layer_view.Get(), tint_view.Get()};
  context->PSSetShaderResources(0u, static_cast<UINT>(layer_inputs.size()), layer_inputs.data());
  context->RSSetState(device_state->flatten_raster.Get());
  context->RSSetViewports(1u, &viewport);
  context->Draw(3u, 0u);

  context->OMSetRenderTargetsAndUnorderedAccessViews(target_count, targets.data(), depth.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
  context->OMSetBlendState(blend.Get(), blend_factor.data(), sample_mask);
  context->IASetInputLayout(layout.Get());
  context->IASetPrimitiveTopology(topology);
  context->VSSetShader(vertex.Get(), nullptr, 0u);
  context->HSSetShader(hull.Get(), nullptr, 0u);
  context->DSSetShader(domain.Get(), nullptr, 0u);
  context->GSSetShader(geometry.Get(), nullptr, 0u);
  context->PSSetShader(pixel.Get(), nullptr, 0u);
  context->PSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  context->RSSetState(raster.Get());
  context->RSSetViewports(viewport_count, viewports.data());
  for (auto* input : inputs) {
    if (input != nullptr) {
      input->Release();
    }
  }
  for (auto* target : targets) {
    if (target != nullptr) {
      target->Release();
    }
  }
  context->ClearRenderTargetView(layer_target.Get(), EMPTY_LAYER.data());
  context->ClearRenderTargetView(tint_target.Get(), EMPTY_TINT.data());
  list->layer_image = image;
  list->layer_image_target.Reset();
  list->layer_filled = false;

  static std::array<std::atomic_flag, 2> reported;
  if (!reported[static_cast<size_t>(cause)].test_and_set(std::memory_order_relaxed)) {
    Log(reshade::log::level::info, cause == FlattenCause::DRAW
                                       ? "a draw the UI layer cannot hold drew into the image; the layer is blended into the image before such draws"
                                       : "the image was read after UI draws in the same list; the layer is blended into the image before such reads");
  }
}

// A copy from a render target that a list records after its UI may be a copy of
// the image, for UI that shows the screen behind it. With the output larger
// than the render size the game copies its scene texture and
// reconstruction/output_size repeats the copy from the image, so the source
// need not be the image itself.
inline void BeforeCopy(reshade::api::command_list* command_list, reshade::api::resource source) {
  auto* list = command_list->get_private_data<ListState>();
  if (list == nullptr || !list->layer_filled) return;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (FAILED(reinterpret_cast<ID3D11Resource*>(source.handle)->QueryInterface(IID_PPV_ARGS(&texture)))) return;  // NOLINT(performance-no-int-to-ptr)
  D3D11_TEXTURE2D_DESC description;
  texture->GetDesc(&description);
  if ((description.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u) {
    Flatten(command_list, list, list->layer_image.Get(), list->layer_image_target.Get(), FlattenCause::READ);
  }
}

// Runs for every direct draw, after reconstruction/output_size has put a routed
// draw on its output-size targets, so the target seen here is the one drawn to.
inline constexpr auto UI_DRAW_CALLBACK = [](auto& command) {
  using Context = std::remove_reference_t<decltype(command)>;
  using Result = renodx::utils::command_action::CallbackResult<Context>;
  const auto* draw = command.cmd_list->template get_private_data<reconstruction::output_size::DrawState>();
  if (draw == nullptr || !draw->draw_2d) return Result{};
  auto* list = command.cmd_list->template get_private_data<ListState>();
  const auto* device_state = command.cmd_list->get_device()->template get_private_data<DeviceState>();
  if (list == nullptr || device_state == nullptr || !device_state->ready) return Result{};
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> bound_targets = {};
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  context->OMGetRenderTargets(static_cast<UINT>(bound_targets.size()), bound_targets.data(), &depth);
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> image_target;
  image_target.Attach(bound_targets[0]);
  bool single_target = true;
  for (size_t index = 1u; index < bound_targets.size(); ++index) {
    if (bound_targets[index] != nullptr) {
      single_target = false;
      bound_targets[index]->Release();
    }
  }
  Microsoft::WRL::ComPtr<ID3D11Resource> image;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> layer_target;
  if (image_target != nullptr) {
    image_target->GetResource(&image);
    layer_target = ReadInterface<ID3D11RenderTargetView>(image.Get(), LAYER_TARGET_GUID);
  }
  if (layer_target == nullptr) {
    // A 2D draw into another texture can read the image, as a copy does.
    if (list->layer_filled) {
      std::array<ID3D11ShaderResourceView*, READ_SLOTS> inputs = {};
      context->PSGetShaderResources(0u, READ_SLOTS, inputs.data());
      bool reads_image = false;
      for (auto* input : inputs) {
        if (input != nullptr) {
          Microsoft::WRL::ComPtr<ID3D11Resource> resource;
          input->GetResource(&resource);
          reads_image = reads_image || resource == list->layer_image;
          input->Release();
        }
      }
      if (reads_image) {
        Flatten(command.cmd_list, list, list->layer_image.Get(), list->layer_image_target.Get(), FlattenCause::READ);
      }
    }
    return Result{};
  }

  // Another view can draw 2D work into a texture the finished image also uses,
  // so UI is what the main view or the display work after it draws, the rule
  // UI Visibility hides by.
  const auto owner = engine::views::GetScope().owner;
  bool into_layer = reconstruction::output_size::IsInterfaceDraw(*draw) && single_target && enabled.load(std::memory_order_relaxed)
                    && (owner.scene == 0u || owner.main_view);
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  std::array<float, 4> blend_factor = {};
  UINT sample_mask = 0u;
  Microsoft::WRL::ComPtr<ID3D11BlendState> layer_blend;
  Microsoft::WRL::ComPtr<ID3D11BlendState> tint_blend;
  if (into_layer) {
    context->OMGetBlendState(&blend, blend_factor.data(), &sample_mask);
    if (blend == nullptr) {
      layer_blend = device_state->opaque_blend;
    } else {
      uint8_t kind = 0u;
      UINT kind_size = sizeof(kind);
      if (FAILED(blend->GetPrivateData(LAYER_BLEND_GUID, &kind_size, &kind)) || kind == 0u) {
        // First draw with this state. With image' = source x S (op) image x D
        // and image = color + share x tint x target, the layer's color takes
        // the same blend. A D with one value for all channels makes the share
        // share x D with the operation's sign; a D per channel goes into the
        // tint, and the share keeps its value with that sign. S must come from
        // the source alone, and all color channels or none must be written.
        D3D11_BLEND_DESC description;
        blend->GetDesc(&description);
        auto& target = description.RenderTarget[0];
        D3D11_BLEND_DESC tint_description = {};
        bool per_channel = false;
        kind = BLEND_UNSUPPORTED;
        if (target.RenderTargetWriteMask == 0u) {
          // A stencil or depth writer.
          kind = BLEND_UNCHANGED;
        } else if ((target.RenderTargetWriteMask & COLOR_WRITES) != COLOR_WRITES) {
          // No-op: some channels only, or the image's alpha alone, which the layer does not hold.
        } else if (target.BlendEnable == FALSE) {
          target.BlendEnable = TRUE;
          target.SrcBlend = D3D11_BLEND_ONE;
          target.DestBlend = D3D11_BLEND_ZERO;
          target.BlendOp = D3D11_BLEND_OP_ADD;
          target.DestBlendAlpha = D3D11_BLEND_ZERO;
          kind = BLEND_REPLACED;
        } else if (target.BlendOp == D3D11_BLEND_OP_ADD || target.BlendOp == D3D11_BLEND_OP_SUBTRACT || target.BlendOp == D3D11_BLEND_OP_REV_SUBTRACT) {
          kind = BLEND_REPLACED;
          switch (target.DestBlend) {
            case D3D11_BLEND_ZERO:
            case D3D11_BLEND_ONE:
            case D3D11_BLEND_SRC_ALPHA:
            case D3D11_BLEND_INV_SRC_ALPHA:
              target.DestBlendAlpha = target.DestBlend;
              break;
            case D3D11_BLEND_SRC_COLOR:
            case D3D11_BLEND_INV_SRC_COLOR:
              tint_description.RenderTarget[0] = {
                  .BlendEnable = TRUE,
                  .SrcBlend = D3D11_BLEND_ZERO,
                  .DestBlend = target.DestBlend,
                  .BlendOp = D3D11_BLEND_OP_ADD,
                  .SrcBlendAlpha = D3D11_BLEND_ZERO,
                  .DestBlendAlpha = D3D11_BLEND_ONE,
                  .BlendOpAlpha = D3D11_BLEND_OP_ADD,
                  .RenderTargetWriteMask = COLOR_WRITES,
              };
              target.DestBlendAlpha = D3D11_BLEND_ONE;
              per_channel = true;
              break;
            default:
              kind = BLEND_UNSUPPORTED;
              break;
          }
          switch (target.SrcBlend) {
            case D3D11_BLEND_DEST_ALPHA:
            case D3D11_BLEND_INV_DEST_ALPHA:
            case D3D11_BLEND_DEST_COLOR:
            case D3D11_BLEND_INV_DEST_COLOR:
            case D3D11_BLEND_SRC_ALPHA_SAT:
              kind = BLEND_UNSUPPORTED;
              break;
            default:
              break;
          }
        }
        if (kind == BLEND_REPLACED) {
          target.SrcBlendAlpha = D3D11_BLEND_ZERO;
          target.BlendOpAlpha = target.BlendOp;
          target.RenderTargetWriteMask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
          Microsoft::WRL::ComPtr<ID3D11Device> device;
          context->GetDevice(&device);
          Microsoft::WRL::ComPtr<ID3D11BlendState> created;
          Microsoft::WRL::ComPtr<ID3D11BlendState> created_tint;
          if (FAILED(device->CreateBlendState(&description, &created))
              || (per_channel && FAILED(device->CreateBlendState(&tint_description, &created_tint)))) {
            kind = BLEND_UNSUPPORTED;
            Log(reshade::log::level::error, "a UI layer blend state could not be created; its draws go into the image");
          } else if (created_tint != nullptr && (created_tint == blend || FAILED(blend->SetPrivateDataInterface(TINT_BLEND_STATE_GUID, created_tint.Get())))) {
            // The game's own state cannot be stored on itself; the 2D renderer's states all write alpha, which the tint's does not.
            kind = BLEND_UNSUPPORTED;
          } else if (created == blend) {
            // The device returns the existing object for a description it already has.
            kind = BLEND_UNCHANGED;
          } else if (FAILED(blend->SetPrivateDataInterface(LAYER_BLEND_STATE_GUID, created.Get()))) {
            kind = BLEND_UNSUPPORTED;
          }
          if (per_channel && kind != BLEND_UNSUPPORTED) {
            kind = static_cast<uint8_t>(kind | BLEND_TINTED);
          }
        } else if (kind == BLEND_UNSUPPORTED) {
          Log(reshade::log::level::warning, "a UI draw's blend cannot go into the UI layer and draws into the image: source " + std::to_string(target.SrcBlend) + ", destination " + std::to_string(target.DestBlend) + ", operation " + std::to_string(target.BlendOp) + ", blend " + std::to_string(target.BlendEnable) + ", write mask " + std::to_string(target.RenderTargetWriteMask));
        }
        blend->SetPrivateData(LAYER_BLEND_GUID, sizeof(kind), &kind);
      }
      if ((kind & BLEND_TINTED) != 0u) {
        tint_blend = ReadInterface<ID3D11BlendState>(blend.Get(), TINT_BLEND_STATE_GUID);
        kind = static_cast<uint8_t>(kind & ~BLEND_TINTED);
      }
      if (kind == BLEND_REPLACED) {
        layer_blend = ReadInterface<ID3D11BlendState>(blend.Get(), LAYER_BLEND_STATE_GUID);
      }
      into_layer = kind == BLEND_UNCHANGED || layer_blend != nullptr;
    }
  }
  const auto tint_target = ReadInterface<ID3D11RenderTargetView>(image.Get(), TINT_TARGET_GUID);
  into_layer = into_layer && tint_target != nullptr;
  if (!into_layer) {
    // What this list recorded decides where it knows the layer's state. Where
    // it does not, a list that ran before it may have drawn UI. Target markers
    // have their own list, which the game runs before its 2D lists.
    if (list->layer_image == image ? list->layer_filled : !draw->target_marker) {
      Flatten(command.cmd_list, list, image.Get(), image_target.Get(), FlattenCause::DRAW);
    }
    return Result{};
  }

  if (tint_blend != nullptr) {
    // Drawn first, with the game's depth and stencil tests but no writes, so
    // the game's draw into the layer meets the depth and stencil it would have.
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_state;
    UINT stencil_reference = 0u;
    context->OMGetDepthStencilState(&depth_state, &stencil_reference);
    auto tint_depth = device_state->default_tint_depth;
    if (depth_state != nullptr) {
      tint_depth = ReadInterface<ID3D11DepthStencilState>(depth_state.Get(), TINT_DEPTH_STATE_GUID);
      if (tint_depth == nullptr) {
        D3D11_DEPTH_STENCIL_DESC depth_description;
        depth_state->GetDesc(&depth_description);
        depth_description.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        depth_description.StencilWriteMask = 0u;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        device->CreateDepthStencilState(&depth_description, &tint_depth);
        // A state that writes nothing is returned as itself, and cannot be stored on itself.
        if (tint_depth != nullptr && tint_depth != depth_state) {
          depth_state->SetPrivateDataInterface(TINT_DEPTH_STATE_GUID, tint_depth.Get());
        }
      }
    }
    context->OMSetRenderTargetsAndUnorderedAccessViews(1u, tint_target.GetAddressOf(), depth.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
    context->OMSetBlendState(tint_blend.Get(), blend_factor.data(), sample_mask);
    context->OMSetDepthStencilState(tint_depth.Get(), stencil_reference);
    if constexpr (std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawArguments>) {
      command.cmd_list->draw(command.arguments.vertex_count, command.arguments.instance_count, command.arguments.first_vertex, command.arguments.first_instance);
    } else if constexpr (std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawIndexedArguments>) {
      command.cmd_list->draw_indexed(command.arguments.index_count, command.arguments.instance_count, command.arguments.first_index, command.arguments.vertex_offset, command.arguments.first_instance);
    }
    context->OMSetDepthStencilState(depth_state.Get(), stencil_reference);
    if (layer_blend == nullptr) {
      context->OMSetBlendState(blend.Get(), blend_factor.data(), sample_mask);
    }
  }
  context->OMSetRenderTargetsAndUnorderedAccessViews(1u, layer_target.GetAddressOf(), depth.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
  if (layer_blend != nullptr) {
    context->OMSetBlendState(layer_blend.Get(), blend_factor.data(), sample_mask);
  }
  list->layer_image = std::move(image);
  list->layer_image_target = std::move(image_target);
  list->layer_filled = true;
  list->depth = std::move(depth);
  list->blend = std::move(blend);
  list->blend_factor = blend_factor;
  list->sample_mask = sample_mask;
  list->blend_replaced = layer_blend != nullptr;
  if (!redirect_reported.test_and_set(std::memory_order_relaxed)) {
    Log(reshade::log::level::info, "the game's UI draws into a layer that is blended over the image at Present");
  }
  return Result{
      .replay = true,
      .finalize_callback = [](Context& context, const void*) {
        auto* list = context.cmd_list->template get_private_data<ListState>();
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(context.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        native->OMSetRenderTargetsAndUnorderedAccessViews(1u, list->layer_image_target.GetAddressOf(), list->depth.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
        if (list->blend_replaced) {
          native->OMSetBlendState(list->blend.Get(), list->blend_factor.data(), list->sample_mask);
        }
        list->depth.Reset();
        list->blend.Reset();
      },
  };
};

// Runs for the GammaControl draw, after reconstruction/output_size has bound the
// image the draw reads. Gives the port that image's layer in t1 and tint in t2,
// or nothing, which the port reads as empty, and empties both after the draw,
// ready for the next frame's UI. The port's second and third targets are the
// UI textures of the back buffer it draws into (ui_compose.hpp), and copies of
// its constants and settings go with them for the blend at Present. A layer is used only
// for a back buffer with those textures.
inline constexpr auto COMPOSE_CALLBACK = [](auto& command) {
  using Context = std::remove_reference_t<decltype(command)>;
  using Result = renodx::utils::command_action::CallbackResult<Context>;
  auto* list = command.cmd_list->template get_private_data<ListState>();
  auto* device_state = command.cmd_list->get_device()->template get_private_data<DeviceState>();
  if (list == nullptr) return Result{};
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> image_view;
  Microsoft::WRL::ComPtr<ID3D11Resource> image;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  context->PSGetShaderResources(0u, 1u, &image_view);
  if (image_view != nullptr) {
    image_view->GetResource(&image);
    image.As(&texture);
  }
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output_target;
  context->OMGetRenderTargets(1u, &output_target, &list->depth);
  Microsoft::WRL::ComPtr<ui_compose::Outputs> outputs;
  if (output_target != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> output;
    output_target->GetResource(&output);
    outputs = ui_compose::Find(output.Get());
  }
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> layer_view;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> layer_target;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tint_view;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> tint_target;
  if (texture != nullptr && device_state != nullptr && device_state->ready) {
    layer_view = ReadInterface<ID3D11ShaderResourceView>(image.Get(), LAYER_VIEW_GUID);
    layer_target = ReadInterface<ID3D11RenderTargetView>(image.Get(), LAYER_TARGET_GUID);
    tint_view = ReadInterface<ID3D11ShaderResourceView>(image.Get(), TINT_VIEW_GUID);
    tint_target = ReadInterface<ID3D11RenderTargetView>(image.Get(), TINT_TARGET_GUID);
    D3D11_TEXTURE2D_DESC description;
    texture->GetDesc(&description);
    // The layer's target is stored last, so an image without one has no finished layer.
    if (layer_target == nullptr && description.SampleDesc.Count == 1u && outputs != nullptr && enabled.load(std::memory_order_relaxed)) {
      const std::scoped_lock lock(device_state->mutex);
      layer_view = ReadInterface<ID3D11ShaderResourceView>(image.Get(), LAYER_VIEW_GUID);
      layer_target = ReadInterface<ID3D11RenderTargetView>(image.Get(), LAYER_TARGET_GUID);
      tint_view = ReadInterface<ID3D11ShaderResourceView>(image.Get(), TINT_VIEW_GUID);
      tint_target = ReadInterface<ID3D11RenderTargetView>(image.Get(), TINT_TARGET_GUID);
      if (layer_target == nullptr && !device_state->layer_failed && device_state->layer_target != nullptr
          && device_state->layer_width == description.Width && device_state->layer_height == description.Height) {
        // The images this draw reads take turns, one per frame in flight, and
        // each frame's draw empties the layer before the next frame's UI, so
        // images of one size share a layer.
        layer_view = device_state->layer_view;
        layer_target = device_state->layer_target;
        tint_view = device_state->tint_view;
        tint_target = device_state->tint_target;
      } else if (layer_target == nullptr && !device_state->layer_failed) {
        // Created empty: a clear recorded here would run after the UI draws
        // that the frame's 2D list, recorded next, puts in the new layer.
        const size_t value_count = static_cast<size_t>(description.Width) * description.Height * 4u;
        std::vector<uint16_t> pixels(value_count);
        for (size_t alpha = 3u; alpha < value_count; alpha += 4u) {
          pixels[alpha] = ui_compose::HALF_FLOAT_ONE;
        }
        const D3D11_SUBRESOURCE_DATA contents = {.pSysMem = pixels.data(), .SysMemPitch = description.Width * 4u * static_cast<UINT>(sizeof(uint16_t))};
        const D3D11_TEXTURE2D_DESC layer_description = {
            .Width = description.Width,
            .Height = description.Height,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .SampleDesc = {.Count = 1u, .Quality = 0u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> layer;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tint;
        bool created = SUCCEEDED(device->CreateTexture2D(&layer_description, &contents, &layer));
        std::ranges::fill(pixels, ui_compose::HALF_FLOAT_ONE);
        created = created && SUCCEEDED(device->CreateTexture2D(&layer_description, &contents, &tint))
                  && SUCCEEDED(device->CreateRenderTargetView(tint.Get(), nullptr, &tint_target))
                  && SUCCEEDED(device->CreateShaderResourceView(tint.Get(), nullptr, &tint_view))
                  && SUCCEEDED(device->CreateRenderTargetView(layer.Get(), nullptr, &layer_target))
                  && SUCCEEDED(device->CreateShaderResourceView(layer.Get(), nullptr, &layer_view));
        if (created) {
          device_state->layer_view = layer_view;
          device_state->layer_target = layer_target;
          device_state->tint_view = tint_view;
          device_state->tint_target = tint_target;
          device_state->layer_width = description.Width;
          device_state->layer_height = description.Height;
          Log(reshade::log::level::info, "created a UI layer of " + std::to_string(description.Width) + " x " + std::to_string(description.Height));
        } else {
          layer_target.Reset();
          layer_view.Reset();
          tint_target.Reset();
          tint_view.Reset();
          device_state->layer_failed = true;
          Log(reshade::log::level::error, "a UI layer could not be created; the UI draws into the image");
        }
      }
      // A draw redirects once it finds the layer's target, and then needs the rest.
      if (layer_target != nullptr
          && (FAILED(image->SetPrivateDataInterface(TINT_VIEW_GUID, tint_view.Get()))
              || FAILED(image->SetPrivateDataInterface(TINT_TARGET_GUID, tint_target.Get()))
              || FAILED(image->SetPrivateDataInterface(LAYER_VIEW_GUID, layer_view.Get()))
              || FAILED(image->SetPrivateDataInterface(LAYER_TARGET_GUID, layer_target.Get())))) {
        image->SetPrivateDataInterface(TINT_VIEW_GUID, nullptr);
        image->SetPrivateDataInterface(TINT_TARGET_GUID, nullptr);
        image->SetPrivateDataInterface(LAYER_VIEW_GUID, nullptr);
        layer_target.Reset();
        layer_view.Reset();
        tint_target.Reset();
        tint_view.Reset();
      }
    }
  }
  bool flattened = false;
  if (outputs == nullptr && layer_target != nullptr && texture != nullptr && image_view != nullptr) {
    D3D11_TEXTURE2D_DESC image_description = {};
    texture->GetDesc(&image_description);
    if ((image_description.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u) {
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_description = {};
      image_view->GetDesc(&srv_description);
      const D3D11_RENDER_TARGET_VIEW_DESC rtv_description = {
          .Format = srv_description.Format,
          .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D,
          .Texture2D = {.MipSlice = 0u},
      };
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      Microsoft::WRL::ComPtr<ID3D11RenderTargetView> image_target;
      if (device != nullptr && SUCCEEDED(device->CreateRenderTargetView(image.Get(), &rtv_description, &image_target))) {
        Flatten(command.cmd_list, list, image.Get(), image_target.Get(), FlattenCause::DRAW);
        flattened = true;
      }
    }
    if (!flattened && !unknown_output_reported.test_and_set()) {
      Log(reshade::log::level::warning, "the last pass draws into a target without UI textures; the UI in its layer is not shown");
    }
  }
  const auto noise_view = lighting::shadows::GetNoiseView(command.cmd_list->get_device());
  list->displaced_inputs.Replace(context, {outputs != nullptr ? layer_view.Get() : nullptr, outputs != nullptr ? tint_view.Get() : nullptr, noise_view.Get()});
  if (!flattened) {
    if (layer_target != nullptr) {
      // Emptied after the draw, so from here on this list knows the layer is empty.
      list->layer_image = std::move(image);
      list->layer_image_target.Reset();
      list->layer_filled = false;
    }
    list->composed_layer = std::move(layer_target);
    list->composed_tint = std::move(tint_target);
  }
  if (outputs != nullptr) {
    const std::array<ID3D11RenderTargetView*, 3> targets = {output_target.Get(), outputs->color_target.Get(), outputs->share_target.Get()};
    context->OMSetRenderTargetsAndUnorderedAccessViews(static_cast<UINT>(targets.size()), targets.data(), list->depth.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
    list->composed_output = std::move(output_target);
    list->composed_settings = outputs->settings;
    // Recorded here, the copy runs with the draw whenever the game replays the list.
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
    UINT first_constant = 0u;
    UINT constant_count = 0u;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
      context1->PSGetConstantBuffers1(5u, 1u, &constants, &first_constant, &constant_count);
    }
    if (constants != nullptr) {
      D3D11_BUFFER_DESC description;
      constants->GetDesc(&description);
      const D3D11_BOX range = {.left = first_constant * 16u, .top = 0u, .front = 0u, .right = (first_constant * 16u) + ui_compose::CONSTANT_BYTES, .bottom = 1u, .back = 1u};
      if (range.right <= description.ByteWidth) {
        context->CopySubresourceRegion(outputs->constants.Get(), 0u, 0u, 0u, 0u, constants.Get(), 0u, &range);
      }
    }
  }
  return Result{
      .replay = true,
      .finalize_callback = [](Context& context, const void*) {
        auto* list = context.cmd_list->template get_private_data<ListState>();
        auto* native = reinterpret_cast<ID3D11DeviceContext*>(context.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        list->displaced_inputs.Restore(native);
        if (list->composed_layer != nullptr) {
          native->ClearRenderTargetView(list->composed_layer.Get(), EMPTY_LAYER.data());
        }
        if (list->composed_tint != nullptr) {
          native->ClearRenderTargetView(list->composed_tint.Get(), EMPTY_TINT.data());
        }
        if (list->composed_output != nullptr) {
          native->OMSetRenderTargetsAndUnorderedAccessViews(1u, list->composed_output.GetAddressOf(), list->depth.Get(), 0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
        }
        // Copied after the draw, which has the settings it ran with bound in b13 by then.
        Microsoft::WRL::ComPtr<ID3D11DeviceContext1> native1;
        Microsoft::WRL::ComPtr<ID3D11Buffer> settings;
        UINT first_constant = 0u;
        UINT constant_count = 0u;
        if (list->composed_settings != nullptr && SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&native1)))) {
          native1->PSGetConstantBuffers1(13u, 1u, &settings, &first_constant, &constant_count);
        }
        if (settings != nullptr) {
          D3D11_BUFFER_DESC description;
          settings->GetDesc(&description);
          // ReShade's buffer holds as many registers as the settings, or more.
          const UINT first_byte = first_constant * 16u;
          const D3D11_BOX range = {.left = first_byte, .top = 0u, .front = 0u, .right = std::min(first_byte + ui_compose::SETTINGS_BYTES, description.ByteWidth), .bottom = 1u, .back = 1u};
          if (range.left < range.right) {
            native->CopySubresourceRegion(list->composed_settings.Get(), 0u, 0u, 0u, 0u, settings.Get(), 0u, &range);
          }
        }
        list->composed_layer.Reset();
        list->composed_tint.Reset();
        list->composed_output.Reset();
        list->composed_settings.Reset();
        list->depth.Reset();
      },
  };
};

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* state = device->create_private_data<DeviceState>();
  auto* native = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  D3D11_BLEND_DESC flatten = {};
  flatten.RenderTarget[0] = {
      .BlendEnable = TRUE,
      .SrcBlend = D3D11_BLEND_ONE,
      // The flatten shader's second output, share x tint (dual-source blending, render target 0 only).
      .DestBlend = D3D11_BLEND_SRC1_COLOR,
      .BlendOp = D3D11_BLEND_OP_ADD,
      .SrcBlendAlpha = D3D11_BLEND_ZERO,
      .DestBlendAlpha = D3D11_BLEND_ONE,
      .BlendOpAlpha = D3D11_BLEND_OP_ADD,
      .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL,
  };
  D3D11_BLEND_DESC opaque = {};
  opaque.RenderTarget[0] = {
      .BlendEnable = TRUE,
      .SrcBlend = D3D11_BLEND_ONE,
      .DestBlend = D3D11_BLEND_ZERO,
      .BlendOp = D3D11_BLEND_OP_ADD,
      .SrcBlendAlpha = D3D11_BLEND_ZERO,
      .DestBlendAlpha = D3D11_BLEND_ZERO,
      .BlendOpAlpha = D3D11_BLEND_OP_ADD,
      .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL,
  };
  const D3D11_RASTERIZER_DESC raster = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
  // D3D11's default depth-stencil state (depth test Less, no stencil) without its depth writes.
  const D3D11_DEPTH_STENCIL_DESC tint_depth = {
      .DepthEnable = TRUE,
      .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
      .DepthFunc = D3D11_COMPARISON_LESS,
      .StencilEnable = FALSE,
      .StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK,
      .StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK,
      .FrontFace = {.StencilFailOp = D3D11_STENCIL_OP_KEEP, .StencilDepthFailOp = D3D11_STENCIL_OP_KEEP, .StencilPassOp = D3D11_STENCIL_OP_KEEP, .StencilFunc = D3D11_COMPARISON_ALWAYS},
      .BackFace = {.StencilFailOp = D3D11_STENCIL_OP_KEEP, .StencilDepthFailOp = D3D11_STENCIL_OP_KEEP, .StencilPassOp = D3D11_STENCIL_OP_KEEP, .StencilFunc = D3D11_COMPARISON_ALWAYS},
  };
  state->ready = SUCCEEDED(native->CreateVertexShader(__post_fullscreen.data(), __post_fullscreen.size(), nullptr, &state->flatten_vertex))
                 && SUCCEEDED(native->CreatePixelShader(__ui_layer_flatten.data(), __ui_layer_flatten.size(), nullptr, &state->flatten_pixel))
                 && SUCCEEDED(native->CreateBlendState(&flatten, &state->flatten_blend))
                 && SUCCEEDED(native->CreateBlendState(&opaque, &state->opaque_blend))
                 && SUCCEEDED(native->CreateRasterizerState(&raster, &state->flatten_raster))
                 && SUCCEEDED(native->CreateDepthStencilState(&tint_depth, &state->default_tint_depth));
  if (!state->ready) {
    Log(reshade::log::level::error, "the UI layer's shaders and states could not be created; the UI draws into the image");
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->destroy_private_data<DeviceState>();
  }
}

inline void OnInitCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->create_private_data<ListState>();
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->destroy_private_data<ListState>();
  }
}

// ReShade raises this when a context finishes a list (the context is the second
// argument) and when a context runs one (the first). Either way the context no
// longer knows what the layer holds.
inline void OnExecuteSecondaryCommandList(reshade::api::command_list* command_list, reshade::api::command_list* secondary_command_list) {
  for (auto* context : {command_list, secondary_command_list}) {
    if (auto* list = context->get_private_data<ListState>(); list != nullptr) {
      list->layer_image.Reset();
      list->layer_image_target.Reset();
      list->layer_filled = false;
    }
  }
}

}  // namespace internal

// Register these two before reconstruction::output_size::OnCopyResource, which
// repeats a copy on the output-size textures as soon as it sees one.
inline bool OnCopyResource(reshade::api::command_list* command_list, reshade::api::resource source, reshade::api::resource /*destination*/) {
  internal::BeforeCopy(command_list, source);
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* command_list, reshade::api::resource source, uint32_t /*source_subresource*/,
                                const reshade::api::subresource_box* /*source_box*/, reshade::api::resource /*destination*/,
                                uint32_t /*destination_subresource*/, const reshade::api::subresource_box* /*destination_box*/,
                                reshade::api::filter_mode /*filter*/) {
  internal::BeforeCopy(command_list, source);
  return false;
}

// Register after reconstruction::output_size::Use, whose draw callbacks must run first.
inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_device>(internal::OnInitDevice);
    reshade::register_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
    reshade::register_event<reshade::addon_event::init_command_list>(internal::OnInitCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(internal::OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::execute_secondary_command_list>(internal::OnExecuteSecondaryCommandList);
    renodx::utils::command_action::Register(internal::UI_DRAW_CALLBACK, {.command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
    renodx::utils::command_action::Register(internal::COMPOSE_CALLBACK, {.shader_hash = engine::shaders::GAMMA_CONTROL_PS, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
  } else if (reason == DLL_PROCESS_DETACH) {
    renodx::utils::command_action::Unregister(internal::COMPOSE_CALLBACK);
    renodx::utils::command_action::Unregister(internal::UI_DRAW_CALLBACK);
    reshade::unregister_event<reshade::addon_event::execute_secondary_command_list>(internal::OnExecuteSecondaryCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_command_list>(internal::OnDestroyCommandList);
    reshade::unregister_event<reshade::addon_event::init_command_list>(internal::OnInitCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_device>(internal::OnDestroyDevice);
    reshade::unregister_event<reshade::addon_event::init_device>(internal::OnInitDevice);
  }
}

}  // namespace mgsv::presentation::output::ui_layer

#endif  // RENODX_GAMES_MGSV_PRESENTATION_OUTPUT_UI_LAYER_HPP_
