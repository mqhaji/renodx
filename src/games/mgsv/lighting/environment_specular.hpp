// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_LIGHTING_ENVIRONMENT_SPECULAR_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_ENVIRONMENT_SPECULAR_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/data.hpp"
#include "../materials/capture.hpp"
#include "../rendering/inputs.hpp"
#include "../rendering/producer_records.hpp"
#include "indirect_lighting_mode.hpp"
#include "reflections/result.hpp"

// Environment specular capture and export for Enhanced reflections.
// During the sun light draws, extra render targets collect the environment
// (image-based) specular light the game adds and reset reflection readiness.
// During deferred composition, the composite shader reads that capture and
// writes the exact environment term and receiver fog to the reflection result,
// so the later reflection pass can replace that term with GGX reflections.
namespace mgsv::lighting::environment_specular {

struct MaterialPaletteCopy {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
  D3D11_TEXTURE2D_DESC description = {};
  D3D11_SHADER_RESOURCE_VIEW_DESC view_description = {};
};

// Stored as private data on the game's palette view, so the palette's texture
// and view descriptions are read once per device generation. Descriptions
// cannot change, but a mutable palette's pixels can, so those still need a
// snapshot taken in GPU order.
struct __declspec(uuid("F0CF4550-49D1-447D-BC41-51D410CCF54E")) MaterialPaletteLayout {
  uint64_t generation = 0u;
  ID3D11Resource* resource = nullptr;
  D3D11_TEXTURE2D_DESC description = {};
  D3D11_SHADER_RESOURCE_VIEW_DESC view_description = {};
  bool qualified = false;
};

// The environment light captured for one native specular target, paired with
// the G-buffer views the same light draw read. Deferred composition looks it up
// by that specular target, so it uses the pair the light pass wrote rather than
// whichever camera was recorded most recently on the CPU.
struct Target {
  std::shared_mutex material_mutex;
  uint64_t generation = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  // The texture's export for D3D12, where the reflection rays read it.
  std::shared_ptr<rendering::SharedTexture> shared;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> material;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> normal;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth_view;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth;
  // Snapshot of a mutable palette. Immutable palettes are kept directly in the
  // producer record, so they never allocate or update this copy.
  MaterialPaletteCopy material_palette_copy;
};

// Keyed by the native specular accumulation texture, not by a frame or context
// ID. When the game clears that texture, its capture is cleared in the same GPU
// command stream (see OnClearRenderTarget).
inline renodx::utils::data::ParallelFlatHashMap<ID3D11Resource*, std::shared_ptr<Target>, std::shared_mutex> targets;

// Per-command-list state saved by a Begin callback and restored by the matching
// End callback: the light-draw capture (BeginCapture/EndCapture) and the
// deferred composition inputs (BeginComposite/EndComposite).
struct __declspec(uuid("E86B6354-AF43-4D25-9CDE-C72A331B8D91")) DrawState {
  std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> original_shader;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> capture_shader;
  std::array<float, 4> blend_factor = {};
  UINT sample_mask = UINT32_MAX;
  bool active = false;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 5> composite_inputs;
  bool composite_active = false;
  bool composite_replacement_safe = false;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> composite_readiness_input;
  uint64_t capture_generation = 0u;
  temporal_inputs::MaterialPaletteBinding material_palette;
  bool composite_output_active = false;
};

struct CaptureBlend {
  Microsoft::WRL::ComPtr<ID3D11BlendState> original;
  Microsoft::WRL::ComPtr<ID3D11BlendState> capture;
};

// Per-device cache of the derived blend states, keyed by the game's blend
// state, and of the sun capture pixel shader.
struct __declspec(uuid("A71B9530-42A6-4E39-8635-19ECA852BD70")) DeviceState {
  std::shared_mutex mutex;
  std::vector<CaptureBlend> blends;
  std::vector<CaptureBlend> composite_blends;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> capture_shader;
};

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->create_private_data<DeviceState>();
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->destroy_private_data<DeviceState>();
  }
}

inline std::shared_ptr<Target> Read(reshade::api::device* device, ID3D11Resource* specular) {
  const auto selected = inputs::ReadSelection(device);
  if (selected.device == nullptr || specular == nullptr) return {};
  std::shared_ptr<Target> result;
  targets.if_contains(specular, [&](const auto& entry) {
    const auto& [native_specular, capture] = entry;
    if (capture != nullptr && capture->generation == selected.generation) {
      result = capture;
    }
  });
  return result;
}

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->create_private_data<DrawState>();
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->destroy_private_data<DrawState>();
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved != nullptr) {
    *saved = {};
  }
}

inline void BeginCapture(reshade::api::command_list* cmd_list, bool lighting_enabled) {
  // 1. Accept only the expected sun light draw: diffuse at target 0 and specular
  // at target 1, both additive, with no other targets or UAVs. The added
  // attachments must leave those native outputs and their blend unchanged.
  if (!lighting_enabled) return;
  const auto selected = inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* device_state = selected.device->get_private_data<DeviceState>();
  if (device_state == nullptr) return;
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved == nullptr || saved->active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* device = reinterpret_cast<ID3D11Device*>(selected.device->get_native());   // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  DrawState state;
  UINT class_instance_count = 0u;
  context->PSGetShader(&state.original_shader, nullptr, &class_instance_count);
  if (state.original_shader == nullptr || class_instance_count != 0u) return;
  context->OMGetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), &state.depth);
  for (uint32_t index = 0u; index < render_targets.size(); ++index) {
    state.render_targets[index].Attach(render_targets[index]);
  }
  if (render_targets[0] == nullptr || render_targets[1] == nullptr
      || std::ranges::any_of(render_targets.begin() + 2, render_targets.end(), [](const auto* view) { return view != nullptr; })) return;
  std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, D3D11_PS_CS_UAV_REGISTER_COUNT> output_uavs;
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> native_uavs = {};
  context->OMGetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, static_cast<UINT>(native_uavs.size()), native_uavs.data());
  for (uint32_t index = 0u; index < native_uavs.size(); ++index) {
    output_uavs[index].Attach(native_uavs[index]);
  }
  if (std::ranges::any_of(native_uavs, [](const auto* view) { return view != nullptr; })) return;

  context->OMGetBlendState(&state.blend, state.blend_factor.data(), &state.sample_mask);
  if (state.blend == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11BlendState> capture_blend;
  {
    const std::shared_lock lock(device_state->mutex);
    for (const auto& blend : device_state->blends) {
      if (blend.original == state.blend) {
        capture_blend = blend.capture;
        break;
      }
    }
  }
  D3D11_BLEND_DESC blend_description = {};
  if (capture_blend == nullptr) {
    state.blend->GetDesc(&blend_description);
    for (uint32_t index = 0u; index < 2u; ++index) {
      const auto& blend = blend_description.RenderTarget[blend_description.IndependentBlendEnable != FALSE ? index : 0u];
      if (blend.BlendEnable == FALSE || blend.SrcBlend != D3D11_BLEND_ONE
          || blend.DestBlend != D3D11_BLEND_ONE || blend.BlendOp != D3D11_BLEND_OP_ADD
          || blend.RenderTargetWriteMask != D3D11_COLOR_WRITE_ENABLE_ALL) return;
    }
  }
  Microsoft::WRL::ComPtr<ID3D11Resource> specular;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> specular_texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> material;
  render_targets[1]->GetResource(&specular);
  if (FAILED(specular.As(&specular_texture))) return;
  D3D11_TEXTURE2D_DESC description = {};
  D3D11_RENDER_TARGET_VIEW_DESC specular_view = {};
  specular_texture->GetDesc(&description);
  render_targets[1]->GetDesc(&specular_view);
  // MGSV uses typeless storage with typed floating-point lighting views.
  if ((description.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && description.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS)
      || specular_view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT
      || specular_view.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || specular_view.Texture2D.MipSlice != 0u
      || description.ArraySize != 1u
      || description.MipLevels != 1u || description.SampleDesc.Count != 1u) return;
  std::array<ID3D11ShaderResourceView*, 3> native_inputs = {};
  context->PSGetShaderResources(0u, static_cast<UINT>(native_inputs.size()), native_inputs.data());
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> normal;
  normal.Attach(native_inputs[0]);
  material.Attach(native_inputs[1]);
  depth.Attach(native_inputs[2]);
  if (material == nullptr || depth == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
  depth->GetResource(&depth_resource);
  // 2. Reuse or create the full-size capture tied to this native specular
  // texture. Its RGB is linear, pre-exposed environment light; alpha marks valid
  // pixels.
  auto target = Read(selected.device, specular.Get());
  if (target == nullptr) {
    auto created = std::make_shared<Target>();
    created->generation = selected.generation;
    created->material = material;
    created->normal = normal;
    created->depth_view = depth;
    created->depth = depth_resource;
    description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    description.CPUAccessFlags = 0u;
    description.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &created->texture))
        || FAILED(device->CreateRenderTargetView(created->texture.Get(), nullptr, &created->rtv))
        || FAILED(device->CreateShaderResourceView(created->texture.Get(), nullptr, &created->srv))
        || (created->shared = rendering::ExportTexture(created->texture.Get())) == nullptr) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::warning, "MgsvLighting: environment specular capture allocation failed; keeping native lighting");
      }
      return;
    }
    const std::array<float, 4> empty = {};
    context->ClearRenderTargetView(created->rtv.Get(), empty.data());
    std::shared_ptr<Target> retired;
    targets.lazy_emplace_l(
        specular.Get(),
        [&](auto& entry) {
          auto& [native_specular, capture] = entry;
          if (capture == nullptr || capture->generation != selected.generation) {
            // Release retired COM views after leaving the map's lock.
            retired = std::exchange(capture, created);
          }
          target = capture;
        },
        [&](const auto& insert) {
          insert(specular.Get(), created);
          target = created;
        });
  }
  if (target->generation != selected.generation || target->depth.Get() != depth_resource.Get()
      || target->material.Get() != material.Get()) return;

  // Record the native material palette bound at t10 for the reflection pass's
  // GGX response. The original light shaders also read a Fresnel lookup; the
  // custom path does not use it, so it is neither kept nor copied.
  state.capture_generation = selected.generation;
  state.material_palette.specular = std::move(specular);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> palette;
  context->PSGetShaderResources(10u, 1u, &palette);
  bool immutable = false;
  if (![&]() {
        auto* source = palette.Get();
        if (source == nullptr) return false;
        MaterialPaletteLayout layout;
        auto bytes = static_cast<UINT>(sizeof(layout));
        if (FAILED(source->GetPrivateData(__uuidof(MaterialPaletteLayout), &bytes, &layout))
            || bytes != sizeof(layout) || layout.generation != selected.generation) {
          layout = {.generation = selected.generation};
          Microsoft::WRL::ComPtr<ID3D11Resource> resource;
          Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
          source->GetResource(&resource);
          if (SUCCEEDED(resource.As(&texture))) {
            layout.resource = resource.Get();
            texture->GetDesc(&layout.description);
            source->GetDesc(&layout.view_description);
            layout.qualified = layout.description.ArraySize == 1u && layout.description.SampleDesc.Count == 1u
                               && layout.view_description.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D
                               && layout.view_description.Texture2D.MostDetailedMip == 0u;
          }
          source->SetPrivateData(__uuidof(MaterialPaletteLayout), sizeof(layout), &layout);
        }
        const auto& description = layout.description;
        const auto& view_description = layout.view_description;
        if (!layout.qualified || description.Width != 256u || description.Height != 2u) return false;
        immutable = description.Usage == D3D11_USAGE_IMMUTABLE;
        if (immutable) {
          state.material_palette.view = std::move(palette);
          return true;
        }

        MaterialPaletteCopy copy;
        {
          const std::shared_lock lock(target->material_mutex);
          copy = target->material_palette_copy;
        }
        const auto compatible = [&](const MaterialPaletteCopy& candidate) {
          return candidate.texture != nullptr && candidate.texture.Get() != layout.resource
                 && candidate.description.Width == description.Width && candidate.description.Height == description.Height
                 && candidate.description.MipLevels == description.MipLevels && candidate.description.Format == description.Format
                 && candidate.view_description.Format == view_description.Format
                 && candidate.view_description.Texture2D.MipLevels == view_description.Texture2D.MipLevels;
        };
        if (!compatible(copy)) {
          MaterialPaletteCopy created = {.description = description, .view_description = view_description};
          created.description.Usage = D3D11_USAGE_DEFAULT;
          created.description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
          created.description.CPUAccessFlags = 0u;
          created.description.MiscFlags = 0u;
          if (FAILED(device->CreateTexture2D(&created.description, nullptr, &created.texture))
              || FAILED(device->CreateShaderResourceView(created.texture.Get(), &created.view_description, &created.view))) return false;
          MaterialPaletteCopy retired;
          MaterialPaletteCopy reused;
          {
            const std::unique_lock lock(target->material_mutex);
            if (compatible(target->material_palette_copy)) {
              reused = target->material_palette_copy;
            } else {
              retired = std::exchange(target->material_palette_copy, created);
              reused = std::move(created);
            }
          }
          copy = std::move(reused);
        }
        // Record the copy in every command list, so a replayed list also
        // snapshots the palette as it is at this draw. A copy recorded earlier
        // on the CPU says nothing about the palette's contents now.
        context->CopyResource(copy.texture.Get(), layout.resource);
        state.material_palette.view = std::move(copy.view);
        return true;
      }()) {
    state.material_palette.view.Reset();
    static std::atomic_flag reported = {};
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::warning, "MgsvLighting: reflection material palette unavailable; retaining environment lighting");
    }
  } else {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      const std::string message = std::string("MgsvLighting: material palette=") + (immutable ? "immutable" : "snapshot");
      reshade::log::message(reshade::log::level::info, message.c_str());
    }
  }

  // 3. Bind the capture at target 2, adding environment RGB and replacing the
  // validity alpha, and the reflection readiness at target 3, written without
  // blending. Targets 0 and 1 keep their native blend. EndCapture restores the
  // render targets, depth view, blend state, and pixel shader after this draw.
  if (capture_blend == nullptr) {
    if (blend_description.IndependentBlendEnable == FALSE) {
      for (auto& blend : blend_description.RenderTarget) {
        blend = blend_description.RenderTarget[0];
      }
    }
    blend_description.IndependentBlendEnable = TRUE;
    blend_description.RenderTarget[2] = {
        .BlendEnable = TRUE,
        .SrcBlend = D3D11_BLEND_ONE,
        .DestBlend = D3D11_BLEND_ONE,
        .BlendOp = D3D11_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D11_BLEND_ONE,
        .DestBlendAlpha = D3D11_BLEND_ZERO,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD,
        .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL,
    };
    blend_description.RenderTarget[3] = {.BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
    if (FAILED(device->CreateBlendState(&blend_description, &capture_blend))) return;
    Microsoft::WRL::ComPtr<ID3D11BlendState> existing;
    {
      const std::unique_lock lock(device_state->mutex);
      for (const auto& blend : device_state->blends) {
        if (blend.original == state.blend) {
          existing = blend.capture;
          break;
        }
      }
      if (existing == nullptr) {
        device_state->blends.push_back({.original = state.blend, .capture = capture_blend});
      }
    }
    if (existing != nullptr) {
      capture_blend = std::move(existing);
    }
  }
  render_targets[2] = target->rtv.Get();
  Microsoft::WRL::ComPtr<ID3D11Resource> material_resource;
  material->GetResource(&material_resource);
  auto result = specular_result::Read(selected.device, material_resource.Get());
  if (result == nullptr) {
    // The reflection result is keyed by the G-buffer material target. This
    // light draw is the first pass that binds it, so creating the result here
    // means reflections do not depend on capturing any particular material draw.
    auto created = std::make_shared<specular_result::Target>();
    created->generation = selected.generation;
    created->width = description.Width;
    created->height = description.Height;
    D3D11_TEXTURE2D_DESC result_description = {
        .Width = description.Width,
        .Height = description.Height,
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
      if (FAILED(device->CreateTexture2D(&result_description, nullptr, &image.texture))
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
      result_description.BindFlags |= D3D11_BIND_RENDER_TARGET;
      complete = SUCCEEDED(device->CreateTexture2D(&result_description, nullptr, &created->environment.texture))
                 && SUCCEEDED(device->CreateRenderTargetView(created->environment.texture.Get(), nullptr, &created->environment.rtv))
                 && SUCCEEDED(device->CreateShaderResourceView(created->environment.texture.Get(), nullptr, &created->environment.srv));
    }
    if (complete) {
      created->environment.shared = rendering::ExportTexture(created->environment.texture.Get());
      result_description.MiscFlags = 0u;
      result_description.Format = DXGI_FORMAT_R8_UNORM;
      complete = created->environment.shared != nullptr
                 && SUCCEEDED(device->CreateTexture2D(&result_description, nullptr, &created->ready.texture))
                 && SUCCEEDED(device->CreateRenderTargetView(created->ready.texture.Get(), nullptr, &created->ready.rtv))
                 && SUCCEEDED(device->CreateShaderResourceView(created->ready.texture.Get(), nullptr, &created->ready.srv))
                 && SUCCEEDED(device->CreateUnorderedAccessView(created->ready.texture.Get(), nullptr, &created->ready.uav));
    }
    if (complete) {
      const std::array<float, 4> unavailable = {0.f, 0.f, 0.f, -1.f};
      const std::array<float, 4> not_ready = {};
      context->ClearRenderTargetView(created->environment.rtv.Get(), unavailable.data());
      context->ClearRenderTargetView(created->ready.rtv.Get(), not_ready.data());
      std::shared_ptr<specular_result::Target> retired;
      specular_result::targets.lazy_emplace_l(
          material_resource.Get(),
          [&](auto& entry) {
            auto& [native_material, published] = entry;
            if (published == nullptr || published->generation != selected.generation) {
              // Release retired COM views after leaving the map's lock.
              retired = std::exchange(published, created);
            }
            result = published;
          },
          [&](const auto& insert) {
            insert(material_resource.Get(), created);
            result = created;
          });
    } else {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::warning, "MgsvLighting: reflection result allocation failed; keeping native reflections");
      }
    }
  }
  if (result != nullptr) {
    render_targets[3] = result->ready.rtv.Get();
  }
  state.active = true;
  *saved = std::move(state);
  context->OMSetRenderTargets(4u, render_targets.data(), saved->depth.Get());
  context->OMSetBlendState(capture_blend.Get(), saved->blend_factor.data(), saved->sample_mask);
  static std::atomic_flag reported = {};
  if (!reported.test_and_set(std::memory_order_relaxed)) {
    reshade::log::message(reshade::log::level::info, "MgsvLighting: environment specular capture commands recorded");
  }
}

inline void EndCapture(reshade::api::command_list* cmd_list) {
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved == nullptr || !saved->active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  for (uint32_t index = 0u; index < render_targets.size(); ++index) {
    render_targets[index] = saved->render_targets[index].Get();
  }
  context->OMSetRenderTargets(static_cast<UINT>(render_targets.size()), render_targets.data(), saved->depth.Get());
  context->OMSetBlendState(saved->blend.Get(), saved->blend_factor.data(), saved->sample_mask);
  // The capture shader replaced the game's pixel shader for this draw. Restore
  // it, because the next draw may skip capture and reuse the bound shader.
  context->PSSetShader(saved->original_shader.Get(), nullptr, 0u);
  if (saved->material_palette.specular != nullptr) {
    // Publish this draw's palette in the command list, so consumers see it in
    // submission order.
    temporal_inputs::Record(cmd_list, {
                                          .device = cmd_list->get_device(),
                                          .generation = saved->capture_generation,
                                          .kind = temporal_inputs::ProducerKind::MATERIAL_PALETTE,
                                          .material_palette = std::move(saved->material_palette),
                                      });
  }
  *saved = {};
}

// Returns the sun capture pixel shader to replace an accepted sun draw's shader,
// creating it once per device. If it cannot be created, the capture ends and
// the native shader runs.
inline reshade::api::pipeline GetShadowedCapturePipeline(reshade::api::command_list* cmd_list, std::span<const uint8_t> bytecode) {
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved == nullptr || !saved->active) return {0u};
  auto* device_state = cmd_list->get_device()->get_private_data<DeviceState>();
  if (device_state == nullptr) {
    saved->material_palette.specular.Reset();
    EndCapture(cmd_list);
    return {0u};
  }
  {
    const std::shared_lock lock(device_state->mutex);
    saved->capture_shader = device_state->capture_shader;
  }
  if (saved->capture_shader == nullptr) {
    auto* device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
    Microsoft::WRL::ComPtr<ID3D11PixelShader> created;
    if (FAILED(device->CreatePixelShader(bytecode.data(), bytecode.size(), nullptr, &created))) {
      saved->material_palette.specular.Reset();
      EndCapture(cmd_list);
      return {0u};
    }
    {
      const std::unique_lock lock(device_state->mutex);
      if (device_state->capture_shader == nullptr) {
        device_state->capture_shader = created;
      }
      saved->capture_shader = device_state->capture_shader;
    }
  }
  return {reinterpret_cast<uintptr_t>(saved->capture_shader.Get())};
}

inline void BeginComposite(reshade::api::command_list* cmd_list) {
  // 4. Deferred composition. Find the capture that matches the specular (t10)
  // and depth (t11) inputs, bind it with the material inputs at t16-t20, and add
  // the reflection result's environment image as target 1. The composite shader
  // writes its environment term there so the later GGX reflections can replace
  // it. EndComposite restores the render targets, blend state, and inputs.
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved == nullptr || saved->composite_active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  UINT class_count = 0u;
  context->PSGetShader(&saved->original_shader, nullptr, &class_count);
  saved->composite_replacement_safe = saved->original_shader != nullptr && class_count == 0u;
  std::array<ID3D11ShaderResourceView*, 6> previous = {};
  context->PSGetShaderResources(16u, static_cast<UINT>(previous.size()), previous.data());
  for (size_t index = 0u; index < saved->composite_inputs.size(); ++index) {
    saved->composite_inputs[index].Attach(previous[index]);
  }
  saved->composite_readiness_input.Attach(previous.back());
  previous.fill(nullptr);
  context->PSSetShaderResources(16u, static_cast<UINT>(previous.size()), previous.data());
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> specular;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
  Microsoft::WRL::ComPtr<ID3D11Resource> specular_resource;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
  std::array<ID3D11ShaderResourceView*, 2> native_inputs = {};
  context->PSGetShaderResources(10u, static_cast<UINT>(native_inputs.size()), native_inputs.data());
  specular.Attach(native_inputs[0]);
  depth.Attach(native_inputs[1]);
  if (specular != nullptr) {
    specular->GetResource(&specular_resource);
  }
  if (depth != nullptr) {
    depth->GetResource(&depth_resource);
  }
  const auto target = Read(cmd_list->get_device(), specular_resource.Get());
  std::array<ID3D11ShaderResourceView*, 6> inputs = {};
  if (UsesEnhancedIndirectLighting() && target != nullptr && target->depth.Get() == depth_resource.Get()) {
    inputs[0] = target->srv.Get();
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> albedo;
    Microsoft::WRL::ComPtr<ID3D11Resource> albedo_resource;
    Microsoft::WRL::ComPtr<ID3D11Resource> material_resource;
    context->PSGetShaderResources(8u, 1u, &albedo);
    if (albedo != nullptr) {
      albedo->GetResource(&albedo_resource);
    }
    if (target->material != nullptr) {
      target->material->GetResource(&material_resource);
    }
    const auto material = material_inputs::Read(cmd_list->get_device(), albedo_resource.Get());
    const auto result = specular_result::Read(cmd_list->get_device(), material_resource.Get());
    if (result != nullptr) {
      // Material records exist only where a material that bakes a cube map into
      // albedo drew into this G-buffer. Without them, the shader treats every
      // surface as having no baked cube map.
      if (material != nullptr) {
        inputs[1] = material->owner_srv.Get();
        inputs[2] = target->normal.Get();
        inputs[3] = target->material.Get();
        inputs[4] = material->color_srv.Get();
      }
      // The composite shader writes the replaceable environment term and the
      // receiver fog transmission to this extra target for the reflection pass.
      std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
      context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), &saved->depth);
      for (size_t index = 0u; index < targets.size(); ++index) {
        saved->render_targets[index].Attach(targets[index]);
      }
      Microsoft::WRL::ComPtr<ID3D11Resource> scene_resource;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> scene_texture;
      D3D11_TEXTURE2D_DESC scene_description = {};
      D3D11_RENDER_TARGET_VIEW_DESC scene_view = {};
      if (targets[0] != nullptr) {
        targets[0]->GetResource(&scene_resource);
        targets[0]->GetDesc(&scene_view);
        if (SUCCEEDED(scene_resource.As(&scene_texture))) scene_texture->GetDesc(&scene_description);
      }
      // Do not change a draw with another attachment or pixel UAV. Its output
      // contract has not been verified for this extra environment attachment.
      std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> uavs = {};
      context->OMGetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, static_cast<UINT>(uavs.size()), uavs.data());
      bool has_uav = false;
      for (auto* uav : uavs) {
        if (uav != nullptr) {
          has_uav = true;
          uav->Release();
        }
      }
      if (!has_uav && scene_view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D
          && scene_view.Texture2D.MipSlice == 0u && scene_description.ArraySize == 1u
          && scene_description.SampleDesc.Count == 1u && scene_description.Width == result->width
          && scene_description.Height == result->height
          && std::ranges::all_of(targets.begin() + 1, targets.end(), [](auto* view) { return view == nullptr; })) {
        context->OMGetBlendState(&saved->blend, saved->blend_factor.data(), &saved->sample_mask);
        auto* device_state = cmd_list->get_device()->get_private_data<DeviceState>();
        Microsoft::WRL::ComPtr<ID3D11BlendState> capture_blend;
        if (device_state != nullptr) {
          const std::unique_lock lock(device_state->mutex);
          for (const auto& blend : device_state->composite_blends) {
            if (blend.original == saved->blend) {
              capture_blend = blend.capture;
              break;
            }
          }
          if (capture_blend == nullptr) {
            D3D11_BLEND_DESC description = {};
            if (saved->blend != nullptr) {
              saved->blend->GetDesc(&description);
            } else {
              description.RenderTarget[0] = {
                  .BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
            }
            description.IndependentBlendEnable = TRUE;
            description.RenderTarget[1] = {
                .BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
            auto* device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
            if (SUCCEEDED(device->CreateBlendState(&description, &capture_blend))) {
              device_state->composite_blends.push_back({.original = saved->blend, .capture = capture_blend});
            }
          }
        }
        if (capture_blend != nullptr) {
          targets[1] = result->environment.rtv.Get();
          context->OMSetRenderTargets(2u, targets.data(), saved->depth.Get());
          context->OMSetBlendState(capture_blend.Get(), saved->blend_factor.data(), saved->sample_mask);
          saved->composite_output_active = true;
        }
      }
    }
    static std::atomic_flag reported = {};
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::info, "MgsvLighting: deferred environment inputs matched for late reflections");
    }
  }
  // Without a matching capture, t16-t21 are bound as null rather than left
  // holding whatever game textures were there.
  context->PSSetShaderResources(16u, static_cast<UINT>(inputs.size()), inputs.data());
  saved->composite_active = true;
}

inline void EndComposite(reshade::api::command_list* cmd_list) {
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved == nullptr || !saved->composite_active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11ShaderResourceView*, 6> previous = {};
  for (size_t index = 0u; index < saved->composite_inputs.size(); ++index) {
    previous[index] = saved->composite_inputs[index].Get();
  }
  previous.back() = saved->composite_readiness_input.Get();
  if (saved->composite_output_active) {
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
    for (size_t index = 0u; index < targets.size(); ++index) targets[index] = saved->render_targets[index].Get();
    context->OMSetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), saved->depth.Get());
    context->OMSetBlendState(saved->blend.Get(), saved->blend_factor.data(), saved->sample_mask);
  }
  // Remove the extra render target before restoring any SRV that reads it.
  context->PSSetShaderResources(16u, static_cast<UINT>(previous.size()), previous.data());
  if (saved->composite_replacement_safe) {
    // Restore the game's shader; the next draw may reuse it without rebinding.
    context->PSSetShader(saved->original_shader.Get(), nullptr, 0u);
  }
  *saved = {};
}

inline bool OnClearRenderTarget(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv,
                                const float* color, uint32_t rect_count, const reshade::api::rect* rects) {
  (void)color;
  (void)rects;
  (void)rect_count;
  if (rtv.handle == 0u || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return false;
  auto* view = reinterpret_cast<ID3D11RenderTargetView*>(rtv.handle);  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::array<float, 4> empty = {};
  const auto target = Read(cmd_list->get_device(), resource.Get());
  if (target != nullptr) {
    // Clear the capture next to the game's clear, in GPU order, so an old
    // capture never survives into a new lighting accumulation or a replay.
    context->ClearRenderTargetView(target->rtv.Get(), empty.data());
  }
  // Clearing a G-buffer material target also resets its reflection readiness.
  if (const auto result = specular_result::Read(cmd_list->get_device(), resource.Get())) {
    context->ClearRenderTargetView(result->ready.rtv.Get(), empty.data());
  }
  return false;
}

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  (void)device;
  // Move entries out so their COM objects are released after the map locks are
  // dropped; a release can trigger callbacks that take those locks again.
  std::shared_ptr<Target> retired;
  targets.erase_if(reinterpret_cast<ID3D11Resource*>(resource.handle), [&](auto& entry) {  // NOLINT(performance-no-int-to-ptr)
    auto& [native_specular, capture] = entry;
    retired = std::move(capture);
    return true;
  });
  std::shared_ptr<specular_result::Target> retired_result;
  specular_result::targets.erase_if(reinterpret_cast<ID3D11Resource*>(resource.handle), [&](auto& entry) {  // NOLINT(performance-no-int-to-ptr)
    auto& [native_material, published] = entry;
    retired_result = std::move(published);
    return true;
  });
}

inline void Reset() {
  std::vector<std::shared_ptr<Target>> retired;
  targets.for_each_m([&](auto& entry) {
    auto& [native_specular, capture] = entry;
    retired.push_back(std::move(capture));
  });
  targets.clear();
  std::vector<std::shared_ptr<specular_result::Target>> retired_results;
  specular_result::targets.for_each_m([&](auto& entry) {
    auto& [native_material, published] = entry;
    retired_results.push_back(std::move(published));
  });
  specular_result::targets.clear();
}

}  // namespace mgsv::lighting::environment_specular

#endif  // RENODX_GAMES_MGSV_LIGHTING_ENVIRONMENT_SPECULAR_HPP_
