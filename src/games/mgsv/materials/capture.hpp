// Records for the materials that bake a cube map into albedo. Their ported
// shaders keep the native G-buffer outputs and also write two extra targets:
// the color without the cube (clean color) and an owner record (the values the
// draw wrote and its depth). Diffuse GI, source preparation, and reflections
// read them. The G-buffer itself is never changed, so native output remains
// the complete fallback.
#ifndef MGSV_MATERIALS_CAPTURE_HPP_
#define MGSV_MATERIALS_CAPTURE_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/data.hpp"
#include "../rendering/inputs.hpp"

namespace mgsv::materials::capture {

struct Target {
  // Guards the copies below, which are created the first time it rains.
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> color_before_rain;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> color_before_rain_srv;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> owner_before_rain;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> owner_before_rain_srv;

  uint64_t generation = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> color_rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> color_srv;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> owner;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> owner_rtv;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> owner_srv;
};

// Keyed by the native albedo texture. Target holds neither that texture nor its
// RTV, so destroying the texture releases its records (OnDestroyResource).
inline renodx::utils::data::ParallelFlatHashMap<ID3D11Resource*, std::shared_ptr<Target>, std::shared_mutex> targets;

struct Blend {
  Microsoft::WRL::ComPtr<ID3D11BlendState> original;
  Microsoft::WRL::ComPtr<ID3D11BlendState> capture;
  bool opaque = false;
  uint32_t native_count = 0u;
};

// Layout check results, stored as private data on the view itself. The view's
// lifetime protects the borrowed resource pointer and keeps a reused address
// from matching an old entry. DrawState holds the views while the pointers are
// in use.
struct __declspec(uuid("7A79EC50-FB6E-46C9-9DF5-71AEE74E86B2")) RenderTargetLayout {
  uint64_t generation = 0u;
  ID3D11Resource* resource = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  bool qualified = false;
};

struct __declspec(uuid("BA690226-89E3-47D9-BF21-7521D7558E67")) DepthTargetLayout {
  uint64_t generation = 0u;
  bool qualified = false;
};

struct __declspec(uuid("45157F10-3393-4BC7-ADB1-197E2C1781AF")) DeviceState {
  std::shared_mutex mutex;
  std::vector<Blend> blends;
  // The capture flag: a 1x1 texture bound at t20, 1 while Enhanced indirect
  // lighting is on (SetEnabled) and else 0. It lets a port record its clean
  // color, and makes surfaces wet by the mod's model.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> parameters;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> parameter_view;
  bool enabled = false;
};

struct __declspec(uuid("48FB7998-7A69-4399-98F5-429824095270")) DrawState {
  std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> shader;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> parameters;
  std::array<float, 4> blend_factor = {};
  UINT sample_mask = UINT32_MAX;
  bool active = false;
};

inline std::shared_ptr<Target> Read(reshade::api::device* device, ID3D11Resource* albedo) {
  const auto selected = rendering::inputs::ReadSelection(device);
  std::shared_ptr<Target> result;
  if (selected.device == nullptr || albedo == nullptr) return result;
  targets.if_contains(albedo, [&](const auto& entry) {
    const auto& [native_albedo, capture] = entry;
    if (capture != nullptr && capture->generation == selected.generation) {
      result = capture;
    }
  });
  return result;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* state = device->create_private_data<DeviceState>();
  const D3D11_TEXTURE2D_DESC description = {
      .Width = 1u,
      .Height = 1u,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R32_UINT,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE,
  };
  auto* native = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  const uint32_t value = 0u;
  const D3D11_SUBRESOURCE_DATA data = {.pSysMem = &value, .SysMemPitch = sizeof(value)};
  if (FAILED(native->CreateTexture2D(&description, &data, &state->parameters))
      || FAILED(native->CreateShaderResourceView(state->parameters.Get(), nullptr, &state->parameter_view))) {
    reshade::log::message(reshade::log::level::error, "MgsvMaterials: failed to create capture parameters; keeping native inputs");
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->destroy_private_data<DeviceState>();
  }
}

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->create_private_data<DrawState>();
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->destroy_private_data<DrawState>();
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  auto* state = cmd_list->get_private_data<DrawState>();
  if (state != nullptr) {
    *state = {};
  }
}

// Sets the capture flag at Present when the mode changes. The game replays its
// lists while the view holds still, so a list recorded before the change has to
// read the mode when it runs.
inline void SetEnabled(reshade::api::command_list* immediate, bool enabled) {
  auto* state = immediate->get_device()->get_private_data<DeviceState>();
  if (state == nullptr || state->parameter_view == nullptr || state->enabled == enabled) return;
  const uint32_t value = enabled ? 1u : 0u;
  reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native())  // NOLINT(performance-no-int-to-ptr)
      ->UpdateSubresource(state->parameters.Get(), 0u, nullptr, &value, sizeof(value), 0u);
  state->enabled = enabled;
}

// Draw callback of the cube-material ports and the two rain ports, called only
// where Enhanced indirect lighting reads the records.
inline bool BeginCapture(reshade::api::command_list* cmd_list, bool rain) {
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return true;
  const auto selected = rendering::inputs::ReadSelection(cmd_list->get_device());
  auto* saved = cmd_list->get_private_data<DrawState>();
  auto* device_state = cmd_list->get_device()->get_private_data<DeviceState>();
  if (selected.device == nullptr || saved == nullptr || saved->active || device_state == nullptr
      || device_state->parameter_view == nullptr) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());        // NOLINT(performance-no-int-to-ptr)
  auto* device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)

  // 1. Check the actual G-buffer layout. A shader hash alone does not show which
  // scene, dimensions, output formats, or depth target the draw writes to.
  const uint32_t native_count = (rain ? 2u : 3u);
  DrawState state;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> bound = {};
  context->OMGetRenderTargets(static_cast<UINT>(bound.size()), bound.data(), &state.depth);
  for (size_t index = 0u; index < bound.size(); ++index) {
    state.targets[index].Attach(bound[index]);
  }
  if ((!rain && state.depth == nullptr)
      || std::ranges::any_of(bound.begin(), bound.begin() + native_count, [](const auto* view) { return view == nullptr; })
      || std::ranges::any_of(bound.begin() + native_count, bound.end(), [](const auto* view) { return view != nullptr; })) return true;
  std::array<ID3D11Resource*, 3> resources = {};
  uint32_t width = 0u;
  uint32_t height = 0u;
  for (size_t index = 0u; index < native_count; ++index) {
    RenderTargetLayout layout;
    auto bytes = static_cast<UINT>(sizeof(layout));
    if (FAILED(bound[index]->GetPrivateData(__uuidof(RenderTargetLayout), &bytes, &layout))
        || bytes != sizeof(layout) || layout.generation != selected.generation) {
      layout = {.generation = selected.generation};
      D3D11_RENDER_TARGET_VIEW_DESC view = {};
      bound[index]->GetDesc(&view);
      if (view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && view.Texture2D.MipSlice == 0u
          && (view.Format == DXGI_FORMAT_B8G8R8A8_UNORM || view.Format == DXGI_FORMAT_R8G8B8A8_UNORM)) {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        bound[index]->GetResource(&resource);
        if (SUCCEEDED(resource.As(&texture))) {
          D3D11_TEXTURE2D_DESC description = {};
          texture->GetDesc(&description);
          layout.resource = resource.Get();
          layout.width = description.Width;
          layout.height = description.Height;
          layout.qualified = description.ArraySize == 1u && description.SampleDesc.Count == 1u
                             && description.MipLevels == 1u;
        }
      }
      bound[index]->SetPrivateData(__uuidof(RenderTargetLayout), sizeof(layout), &layout);
    }
    if (!layout.qualified) return true;
    resources[index] = layout.resource;
    if (index == 0u) {
      width = layout.width;
      height = layout.height;
    } else if (layout.width != width || layout.height != height) {
      return true;
    }
  }
  if (state.depth != nullptr) {
    DepthTargetLayout layout;
    auto bytes = static_cast<UINT>(sizeof(layout));
    if (FAILED(state.depth->GetPrivateData(__uuidof(DepthTargetLayout), &bytes, &layout))
        || bytes != sizeof(layout) || layout.generation != selected.generation) {
      D3D11_DEPTH_STENCIL_VIEW_DESC view = {};
      state.depth->GetDesc(&view);
      layout = {.generation = selected.generation,
                .qualified = view.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || view.Format == DXGI_FORMAT_D32_FLOAT};
      state.depth->SetPrivateData(__uuidof(DepthTargetLayout), sizeof(layout), &layout);
    }
    if (!layout.qualified) return true;
  }
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> native_uavs = {};
  context->OMGetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, static_cast<UINT>(native_uavs.size()), native_uavs.data());
  bool has_uav = false;
  for (auto* view : native_uavs) {
    if (view != nullptr) {
      has_uav = true;
      view->Release();
    }
  }
  if (has_uav) return true;
  UINT class_count = 0u;
  context->PSGetShader(&state.shader, nullptr, &class_count);
  if (state.shader == nullptr || class_count != 0u) return true;

  // 2. Keep native blending on the native targets; the record targets are
  // written without blending. Only a full opaque write can publish clean
  // material data; blended or partial writes leave their color unknown (step 4).
  context->OMGetBlendState(&state.blend, state.blend_factor.data(), &state.sample_mask);
  Blend blend;
  {
    const std::shared_lock lock(device_state->mutex);
    for (const auto& entry : device_state->blends) {
      if (entry.original == state.blend && entry.native_count == native_count) {
        blend = entry;
        break;
      }
    }
  }
  if (blend.capture == nullptr) {
    D3D11_BLEND_DESC description = {};
    if (state.blend != nullptr) {
      state.blend->GetDesc(&description);
    } else {
      description.RenderTarget[0] = {.BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
    }
    if (description.IndependentBlendEnable == FALSE) {
      std::fill(description.RenderTarget + 1, description.RenderTarget + D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
                description.RenderTarget[0]);
    }
    blend.original = state.blend;
    blend.native_count = native_count;
    blend.opaque = std::all_of(description.RenderTarget, description.RenderTarget + native_count, [](const auto& entry) {
      return entry.BlendEnable == FALSE && entry.RenderTargetWriteMask == D3D11_COLOR_WRITE_ENABLE_ALL;
    });
    description.IndependentBlendEnable = TRUE;
    for (size_t index = native_count; index < native_count + 2u; ++index) {
      description.RenderTarget[index] = {.BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
    }
    if (FAILED(device->CreateBlendState(&description, &blend.capture))) return true;
    const std::unique_lock lock(device_state->mutex);
    device_state->blends.push_back(blend);
  }

  const auto report_failure = [] {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::warning, "MgsvMaterials: capture attachment creation failed; keeping native reflections");
    }
  };

  // 3. Reuse two attachments per native albedo texture. Each record keeps
  // the albedo its cube material wrote and that draw's depth, so a consumer can
  // tell a changed or covered surface from the one the record describes.
  auto target = Read(cmd_list->get_device(), resources[0]);
  // The rain port also makes surfaces wet, so it runs without records too. It
  // then reads empty ones and its two extra outputs go nowhere.
  if (target == nullptr && !rain) {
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
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
    };
    if (FAILED(device->CreateTexture2D(&description, nullptr, &created->color))
        || FAILED(device->CreateRenderTargetView(created->color.Get(), nullptr, &created->color_rtv))
        || FAILED(device->CreateShaderResourceView(created->color.Get(), nullptr, &created->color_srv))) {
      report_failure();
      return true;
    }
    description.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &created->owner))
        || FAILED(device->CreateRenderTargetView(created->owner.Get(), nullptr, &created->owner_rtv))
        || FAILED(device->CreateShaderResourceView(created->owner.Get(), nullptr, &created->owner_srv))) {
      report_failure();
      return true;
    }
    const std::array<float, 4> invalid = {0.f, 0.f, 0.f, -1.f};
    const std::array<float, 4> empty = {};
    context->ClearRenderTargetView(created->color_rtv.Get(), invalid.data());
    context->ClearRenderTargetView(created->owner_rtv.Get(), empty.data());
    std::shared_ptr<Target> retired;
    targets.lazy_emplace_l(resources[0], [&](auto& entry) {
      auto& [native_albedo, capture] = entry;
      if (capture == nullptr || capture->generation != selected.generation) {
        retired = std::exchange(capture, created);
      }
      target = capture; }, [&](const auto& insert) { insert(resources[0], created); target = created; });
    static std::atomic_flag reported = {};
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::info, "MgsvMaterials: cube-material records created");
    }
  }
  if (target != nullptr && (target->width != width || target->height != height)) return true;

  // The wet-surface pass rewrites albedo in place over the whole view, and its
  // port rewrites every record with it. The game reads a copy of albedo for
  // the same reason; give the port the records as they were before this draw.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> color_before_rain;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> owner_before_rain;
  if (rain && target != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color_copy;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> owner_copy;
    {
      const std::unique_lock lock(target->mutex);
      if (target->color_before_rain == nullptr) {
        D3D11_TEXTURE2D_DESC description = {};
        target->color->GetDesc(&description);
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> created_color;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> created_color_srv;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> created_owner;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> created_owner_srv;
        if (FAILED(device->CreateTexture2D(&description, nullptr, &created_color))
            || FAILED(device->CreateShaderResourceView(created_color.Get(), nullptr, &created_color_srv))) {
          report_failure();
          return true;
        }
        description.Format = DXGI_FORMAT_R32G32B32A32_UINT;
        if (FAILED(device->CreateTexture2D(&description, nullptr, &created_owner))
            || FAILED(device->CreateShaderResourceView(created_owner.Get(), nullptr, &created_owner_srv))) {
          report_failure();
          return true;
        }
        target->color_before_rain = std::move(created_color);
        target->color_before_rain_srv = std::move(created_color_srv);
        target->owner_before_rain = std::move(created_owner);
        target->owner_before_rain_srv = std::move(created_owner_srv);
      }
      color_copy = target->color_before_rain;
      owner_copy = target->owner_before_rain;
      color_before_rain = target->color_before_rain_srv;
      owner_before_rain = target->owner_before_rain_srv;
    }
    context->CopyResource(color_copy.Get(), target->color.Get());
    context->CopyResource(owner_copy.Get(), target->owner.Get());
  }

  // 4. A blended draw's unblended color is not the final material. Bind a null
  // capture flag, which reads as zero, so the port records only its depth and
  // leaves the color unknown. Native blending stays intact.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> parameters = device_state->parameter_view;
  if (!blend.opaque) {
    parameters.Reset();
  }

  // 5. Bind the two record targets after the native targets, and the inputs at
  // t18-t20. Native outputs, blending, and depth are unchanged. EndCapture
  // restores the targets, blend state, inputs, and pixel shader after the draw.
  std::array<ID3D11ShaderResourceView*, 3> previous = {};
  context->PSGetShaderResources(18u, static_cast<UINT>(previous.size()), previous.data());
  for (size_t index = 0u; index < previous.size(); ++index) {
    state.parameters[index].Attach(previous[index]);
  }
  state.active = true;
  *saved = std::move(state);
  if (target != nullptr) {
    bound[native_count] = target->color_rtv.Get();
    bound[native_count + 1u] = target->owner_rtv.Get();
    context->OMSetRenderTargets(native_count + 2u, bound.data(), saved->depth.Get());
    context->OMSetBlendState(blend.capture.Get(), saved->blend_factor.data(), saved->sample_mask);
  }
  const std::array<ID3D11ShaderResourceView*, 3> inputs = {color_before_rain.Get(), owner_before_rain.Get(), parameters.Get()};
  context->PSSetShaderResources(18u, static_cast<UINT>(inputs.size()), inputs.data());
  return true;
}

inline bool IsCaptureActive(reshade::api::command_list* cmd_list) {
  const auto* state = cmd_list->get_private_data<DrawState>();
  return state != nullptr && state->active;
}

inline void EndCapture(reshade::api::command_list* cmd_list) {
  auto* saved = cmd_list->get_private_data<DrawState>();
  if (saved == nullptr || !saved->active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> bound = {};
  for (size_t index = 0u; index < bound.size(); ++index) {
    bound[index] = saved->targets[index].Get();
  }
  context->OMSetRenderTargets(static_cast<UINT>(bound.size()), bound.data(), saved->depth.Get());
  context->OMSetBlendState(saved->blend.Get(), saved->blend_factor.data(), saved->sample_mask);
  std::array<ID3D11ShaderResourceView*, 3> previous = {};
  for (size_t index = 0u; index < previous.size(); ++index) {
    previous[index] = saved->parameters[index].Get();
  }
  context->PSSetShaderResources(18u, static_cast<UINT>(previous.size()), previous.data());
  context->PSSetShader(saved->shader.Get(), nullptr, 0u);
  *saved = {};
}

inline bool OnClearRenderTarget(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv,
                                const float* color, uint32_t rect_count, const reshade::api::rect* rects) {
  if (rtv.handle == 0u || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return false;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  reinterpret_cast<ID3D11RenderTargetView*>(rtv.handle)->GetResource(&resource);  // NOLINT(performance-no-int-to-ptr)
  // When the game clears an albedo target, clear its records in the same
  // command stream.
  const auto target = Read(cmd_list->get_device(), resource.Get());
  if (target != nullptr) {
    const std::array<float, 4> invalid = {0.f, 0.f, 0.f, -1.f};
    const std::array<float, 4> empty = {};
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
    context->ClearRenderTargetView(target->color_rtv.Get(), invalid.data());
    context->ClearRenderTargetView(target->owner_rtv.Get(), empty.data());
  }
  return false;
}

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  std::shared_ptr<Target> retired;
  targets.erase_if(reinterpret_cast<ID3D11Resource*>(resource.handle), [&](auto& entry) {  // NOLINT(performance-no-int-to-ptr)
    auto& [native_albedo, target] = entry;
    retired = std::move(target);
    return true;
  });
}

inline void Reset() {
  std::vector<std::shared_ptr<Target>> retired;
  targets.for_each_m([&](auto& entry) {
    auto& [native_albedo, target] = entry;
    retired.push_back(std::move(target));
  });
  targets.clear();
}

}  // namespace mgsv::materials::capture

#endif  // MGSV_MATERIALS_CAPTURE_HPP_
