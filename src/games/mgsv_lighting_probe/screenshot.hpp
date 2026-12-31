#pragma once

#include <d3d11.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <atomic>
#include <climits>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include <nlohmann/json.hpp>

#include "command_lists.hpp"
#include "lighting_controls.hpp"

// On D3D11, captures `GammaControl`'s `SV_Target0` at `reshade_begin_effects`
// before ReShade FX effects, UI composition, and ReShade's overlay, writing
// the staged copy during `present` once the swapchain color space is known.
// Falls back to the UI-free scene published by `ui_compose` when ReShade FX
// does not run, or the pre-overlay back buffer if `ui_compose` is inactive.
// Other APIs fall back to ReShade's screenshot copy. `pre_tonemap = true`
// captures the sRGB-encoded scene color input at the tonemap draw. Bytes go to
// <path>.bin with <path>.json.
namespace mgsv_probe::screenshot {

using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;

inline constexpr uint32_t NOT_SEEN = UINT32_MAX;
inline constexpr uint32_t TONEMAP_HASH = 0xE04D1471u;
inline constexpr uint32_t TONEMAP_LUT_HASH = 0xC0C26E46u;
inline constexpr GUID SCENE_WITHOUT_UI_GUID = {0x7e4d1f2a, 0x9c3b, 0x4a5e, {0x8b, 0x1d, 0x6f, 0x2c, 0x4a, 0x9e, 0x3b, 0x11}};
inline constexpr GUID UI_IMAGE_GUID = {0x9d12e4b7, 0x5c38, 0x4b1a, {0x92, 0x4f, 0x6a, 0x8d, 0x3e, 0x1b, 0x7c, 0x22}};

struct State {
  std::shared_mutex mutex;
  std::atomic<bool> requested = false;
  std::atomic<bool> pre_tonemap_armed = false;
  std::atomic<bool> layers_mode = false;
  std::atomic<bool> layers_finish_pending = false;
  // The effect runtime has no color space query; the swapchain's arrives
  // with the present event, in either order with the runtime's.
  std::atomic<uint32_t> color_space = NOT_SEEN;
  std::filesystem::path pending;
  std::filesystem::path saved;
  std::string source;
  std::string error;
  uint64_t taken = 0u;
  uint64_t armed_at = 0u;
  // Pre-effects capture state (staged at reshade_begin_effects, flushed at present).
  ComPtr<ID3D11Texture2D> pre_effects_staging;
  // Non-owning identity pointer only; never dereference or hold a COM ref on a swapchain back buffer.
  const ID3D11Texture2D* pre_effects_source = nullptr;
  D3D11_TEXTURE2D_DESC pre_effects_desc = {};
  // Pre-tonemap capture state.
  ComPtr<ID3D11DeviceContext> recording_context;
  ComPtr<ID3D11Texture2D> recorded;
  ComPtr<ID3D11Texture2D> staging;
  ComPtr<ID3D11Query> completion;
  uint64_t finished_list_id = 0u;
  bool query_issued = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t format = 0u;
  uint32_t shader_hash = 0u;
  uint32_t layers_color_space = 0u;
};

inline State state;

inline void WriteStagingTexture(ID3D11DeviceContext* context, ID3D11Texture2D* staging,
                                const D3D11_TEXTURE2D_DESC& desc, const std::filesystem::path& base_path,
                                uint32_t color_space_value, const char* source_name) {
  const auto format = reshade::api::format_to_default_typed(static_cast<reshade::api::format>(desc.Format));
  const uint32_t row_bytes = reshade::api::format_row_pitch(format, desc.Width);
  if (row_bytes == 0u || desc.Height == 0u) throw std::runtime_error("The texture format has no per-pixel size");
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) {
    throw std::runtime_error("Cannot map staging texture");
  }
  std::filesystem::create_directories(base_path.parent_path());
  std::ofstream bin(std::filesystem::path(base_path).replace_extension(".bin"), std::ios::binary);
  for (uint32_t row = 0u; row < desc.Height; ++row) {
    bin.write(static_cast<const char*>(mapped.pData) + (static_cast<size_t>(row) * mapped.RowPitch),
              static_cast<std::streamsize>(row_bytes));
  }
  context->Unmap(staging, 0u);
  if (!bin) throw std::runtime_error("Failed writing texture bytes");
  std::ofstream(std::filesystem::path(base_path).replace_extension(".json"))
      << Json{
             {"width", desc.Width},
             {"height", desc.Height},
             {"format", static_cast<uint32_t>(format)},
             {"color_space", color_space_value},
             {"source", source_name},
         }
             .dump();
}

inline void WriteTexture(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source,
                         const std::filesystem::path& base_path, uint32_t color_space_value,
                         const char* source_name) {
  D3D11_TEXTURE2D_DESC desc = {};
  source->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging_desc = desc;
  staging_desc.MipLevels = 1u;
  staging_desc.ArraySize = 1u;
  staging_desc.SampleDesc = {.Count = 1u, .Quality = 0u};
  staging_desc.Usage = D3D11_USAGE_STAGING;
  staging_desc.BindFlags = 0u;
  staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging_desc.MiscFlags = 0u;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) {
    throw std::runtime_error("Cannot allocate staging texture");
  }
  context->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, source, 0u, nullptr);
  WriteStagingTexture(context, staging.Get(), desc, base_path, color_space_value, source_name);
}

inline void Request(const std::filesystem::path& path, bool pre_tonemap = false, bool capture_layers = false) {
  const std::unique_lock lock(state.mutex);
  if (state.requested.load(std::memory_order_relaxed) || state.pre_tonemap_armed.load(std::memory_order_relaxed)
      || state.layers_finish_pending.load(std::memory_order_relaxed) || state.staging != nullptr) {
    throw std::runtime_error("A screenshot is still waiting for the next frame");
  }
  state.pending = path;
  state.source.clear();
  state.error.clear();
  state.pre_effects_staging.Reset();
  state.pre_effects_source = nullptr;
  state.pre_effects_desc = {};
  state.recording_context.Reset();
  state.recorded.Reset();
  state.staging.Reset();
  state.completion.Reset();
  state.finished_list_id = 0u;
  state.query_issued = false;
  state.width = 0u;
  state.height = 0u;
  state.format = 0u;
  state.shader_hash = 0u;
  state.armed_at = GetTickCount64();
  state.layers_mode.store(capture_layers, std::memory_order_release);
  if (pre_tonemap) {
    state.pre_tonemap_armed.store(true, std::memory_order_release);
  } else {
    state.color_space.store(NOT_SEEN, std::memory_order_relaxed);
    state.requested.store(true, std::memory_order_release);
  }
}

inline void OnDraw(ID3D11DeviceContext* context, const GUID& pixel_tag_guid) {
  if (!state.pre_tonemap_armed.load(std::memory_order_acquire) || context == nullptr) return;
  ComPtr<ID3D11PixelShader> shader;
  context->PSGetShader(&shader, nullptr, nullptr);
  if (shader == nullptr) return;
  uint32_t hash = 0u;
  UINT tag_bytes = sizeof(hash);
  if (FAILED(shader->GetPrivateData(pixel_tag_guid, &tag_bytes, &hash)) || tag_bytes != sizeof(hash)) return;
  if (hash != TONEMAP_HASH && hash != TONEMAP_LUT_HASH) return;

  ComPtr<ID3D11ShaderResourceView> srv;
  context->PSGetShaderResources(0u, 1u, &srv);
  if (srv == nullptr) return;
  ComPtr<ID3D11Resource> resource;
  srv->GetResource(&resource);
  ComPtr<ID3D11Texture2D> source;
  if (resource == nullptr || FAILED(resource.As(&source))) return;

  const std::unique_lock lock(state.mutex);
  if (!state.pre_tonemap_armed.load(std::memory_order_relaxed)) return;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (device == nullptr) return;

  D3D11_TEXTURE2D_DESC desc = {};
  source->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging_desc = desc;
  staging_desc.Usage = D3D11_USAGE_STAGING;
  staging_desc.BindFlags = 0u;
  staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging_desc.MiscFlags = 0u;
  staging_desc.MipLevels = 1u;
  staging_desc.ArraySize = 1u;
  ComPtr<ID3D11Texture2D> staging;
  constexpr D3D11_QUERY_DESC query_desc = {.Query = D3D11_QUERY_EVENT};
  ComPtr<ID3D11Query> completion;
  if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))
      || FAILED(device->CreateQuery(&query_desc, &completion))) {
    state.pre_tonemap_armed.store(false, std::memory_order_release);
    state.error = "Cannot allocate pre-tonemap readback texture or query";
    ++state.taken;
    return;
  }

  if (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
    D3D11_TEXTURE2D_DESC mirror_desc = desc;
    mirror_desc.Usage = D3D11_USAGE_DEFAULT;
    mirror_desc.BindFlags = 0u;
    mirror_desc.CPUAccessFlags = 0u;
    mirror_desc.MiscFlags = 0u;
    mirror_desc.MipLevels = 1u;
    mirror_desc.ArraySize = 1u;
    ComPtr<ID3D11Texture2D> recorded;
    if (FAILED(device->CreateTexture2D(&mirror_desc, nullptr, &recorded))) {
      state.pre_tonemap_armed.store(false, std::memory_order_release);
      state.error = "Cannot allocate deferred pre-tonemap mirror texture";
      ++state.taken;
      return;
    }
    context->CopySubresourceRegion(recorded.Get(), 0u, 0u, 0u, 0u, source.Get(), 0u, nullptr);
    state.recorded = std::move(recorded);
    state.recording_context = context;
    state.query_issued = false;
  } else {
    context->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, source.Get(), 0u, nullptr);
    context->End(completion.Get());
    state.query_issued = true;
  }
  state.staging = std::move(staging);
  state.completion = std::move(completion);
  state.width = desc.Width;
  state.height = desc.Height;
  state.format = static_cast<uint32_t>(desc.Format);
  state.shader_hash = hash;
  state.pre_tonemap_armed.store(false, std::memory_order_release);
}

inline void OnFinish(ID3D11DeviceContext* context, ID3D11CommandList* list) {
  if (list == nullptr || context == nullptr) return;
  const std::unique_lock lock(state.mutex);
  if (state.recording_context.Get() == context && state.finished_list_id == 0u) {
    state.finished_list_id = command_lists::Assign(list);
  }
}

inline void OnExecute(ID3D11DeviceContext* context, ID3D11CommandList* list) {
  if (list == nullptr || context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  const std::unique_lock lock(state.mutex);
  if (state.recorded == nullptr || state.query_issued || state.finished_list_id == 0u) return;
  if (command_lists::Read(list) != state.finished_list_id) return;
  context->CopyResource(state.staging.Get(), state.recorded.Get());
  context->End(state.completion.Get());
  state.query_issued = true;
}

inline void PollPreTonemap(ID3D11DeviceContext* immediate) {
  if (immediate == nullptr) return;
  const std::unique_lock lock(state.mutex);
  if (state.pre_tonemap_armed.load(std::memory_order_relaxed)) {
    if (GetTickCount64() - state.armed_at > 10000u) {
      state.pre_tonemap_armed.store(false, std::memory_order_release);
      state.error = "Pre-tonemap screenshot timed out waiting for a tonemap draw";
      ++state.taken;
    }
    return;
  }
  if (state.staging == nullptr) return;
  if (!state.query_issued) {
    if (GetTickCount64() - state.armed_at > 10000u) {
      state.recording_context.Reset();
      state.recorded.Reset();
      state.staging.Reset();
      state.completion.Reset();
      state.error = "Pre-tonemap screenshot timed out waiting for command list execution";
      ++state.taken;
    }
    return;
  }
  BOOL finished = FALSE;
  const HRESULT ready = immediate->GetData(state.completion.Get(), &finished, sizeof(finished), D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (ready == S_FALSE || (ready == S_OK && finished == FALSE)) {
    if (GetTickCount64() - state.armed_at > 10000u) {
      state.recording_context.Reset();
      state.recorded.Reset();
      state.staging.Reset();
      state.completion.Reset();
      state.error = "Pre-tonemap screenshot timed out waiting for GPU completion";
      ++state.taken;
    }
    return;
  }
  try {
    if (FAILED(ready)) throw std::runtime_error("Pre-tonemap completion query failed");
    const uint32_t row_bytes = reshade::api::format_row_pitch(static_cast<reshade::api::format>(state.format), state.width);
    if (row_bytes == 0u || state.height == 0u) throw std::runtime_error("Pre-tonemap format has no per-pixel size");
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(immediate->Map(state.staging.Get(), 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
      throw std::runtime_error("Cannot map pre-tonemap staging texture");
    }
    std::filesystem::create_directories(state.pending.parent_path());
    std::ofstream bin(std::filesystem::path(state.pending).replace_extension(".bin"), std::ios::binary);
    for (uint32_t row = 0u; row < state.height; ++row) {
      bin.write(static_cast<const char*>(mapped.pData) + (static_cast<size_t>(row) * mapped.RowPitch),
                static_cast<std::streamsize>(row_bytes));
    }
    immediate->Unmap(state.staging.Get(), 0u);
    if (!bin) throw std::runtime_error("Failed writing pre-tonemap screenshot bytes");
    std::ofstream(std::filesystem::path(state.pending).replace_extension(".json"))
        << Json{
               {"width", state.width},
               {"height", state.height},
               {"format", state.format},
               {"color_space", 0},
               {"source", "pre_tonemap"},
               {"pre_tonemap", true},
               {"shader_hash", state.shader_hash},
               {"settings", lighting_controls::Settings()},
           }
               .dump(2);
    state.saved = state.pending;
    state.source = "pre_tonemap";
  } catch (const std::exception& error) {
    state.error = error.what();
  }
  state.recording_context.Reset();
  state.recorded.Reset();
  state.staging.Reset();
  state.completion.Reset();
  ++state.taken;
}

inline void OnReshadeBeginEffects(reshade::api::effect_runtime* runtime, reshade::api::command_list* cmd_list,
                                  reshade::api::resource_view rtv, reshade::api::resource_view /*rtv_srgb*/) {
  if (!state.requested.load(std::memory_order_acquire) || state.layers_mode.load(std::memory_order_acquire)) return;
  if (runtime == nullptr || cmd_list == nullptr || rtv.handle == 0u) return;
  if (runtime->get_device()->get_api() != reshade::api::device_api::d3d11) return;

  const std::unique_lock lock(state.mutex);
  if (!state.requested.load(std::memory_order_relaxed) || state.layers_mode.load(std::memory_order_relaxed)
      || state.pre_effects_staging != nullptr) {
    return;
  }
  auto* view = reinterpret_cast<ID3D11RenderTargetView*>(rtv.handle);  // NOLINT(performance-no-int-to-ptr)
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  ComPtr<ID3D11Texture2D> source;
  ComPtr<ID3D11Device> device;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (resource == nullptr || FAILED(resource.As(&source)) || source == nullptr || context == nullptr) {
    state.requested.store(false, std::memory_order_relaxed);
    state.source.clear();
    state.error = "Cannot resolve pre-effects render target texture";
    ++state.taken;
    return;
  }
  source->GetDevice(&device);
  if (device == nullptr) {
    state.requested.store(false, std::memory_order_relaxed);
    state.source.clear();
    state.error = "The pre-effects render target has no D3D11 device";
    ++state.taken;
    return;
  }

  D3D11_TEXTURE2D_DESC desc = {};
  source->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging_desc = desc;
  staging_desc.MipLevels = 1u;
  staging_desc.ArraySize = 1u;
  staging_desc.SampleDesc = {.Count = 1u, .Quality = 0u};
  staging_desc.Usage = D3D11_USAGE_STAGING;
  staging_desc.BindFlags = 0u;
  staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging_desc.MiscFlags = 0u;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) {
    state.requested.store(false, std::memory_order_relaxed);
    state.source.clear();
    state.error = "Cannot allocate pre-effects staging texture";
    ++state.taken;
    return;
  }
  context->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, source.Get(), 0u, nullptr);
  state.pre_effects_staging = std::move(staging);
  state.pre_effects_source = source.Get();
  state.pre_effects_desc = desc;
}

inline void OnDestroySwapchain(reshade::api::swapchain* /*swapchain*/, bool /*resize*/) {
  const std::unique_lock lock(state.mutex);
  state.pre_effects_staging.Reset();
  state.pre_effects_source = nullptr;
  state.pre_effects_desc = {};
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, const reshade::api::rect* /*source*/,
                      const reshade::api::rect* /*dest*/, uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (!state.requested.load(std::memory_order_acquire) || swapchain == nullptr) return;
  if (queue != nullptr && queue->get_device()->get_api() == reshade::api::device_api::d3d11) {
    const std::unique_lock lock(state.mutex);
    if (!state.requested.load(std::memory_order_relaxed)) return;
    const auto back_buffer_handle = swapchain->get_back_buffer(swapchain->get_current_back_buffer_index()).handle;
    auto* back_buffer = reinterpret_cast<ID3D11Texture2D*>(back_buffer_handle);  // NOLINT(performance-no-int-to-ptr)
    if (state.pre_effects_staging != nullptr && back_buffer != nullptr && state.pre_effects_source != back_buffer) {
      return;
    }
    state.requested.store(false, std::memory_order_relaxed);
    state.error.clear();
    try {
      if (back_buffer == nullptr) throw std::runtime_error("The swapchain back buffer is null");
      if (state.pre_effects_staging != nullptr) {
        ComPtr<ID3D11Texture2D> staging = std::move(state.pre_effects_staging);
        const D3D11_TEXTURE2D_DESC desc = state.pre_effects_desc;
        state.pre_effects_source = nullptr;
        state.pre_effects_desc = {};
        ComPtr<ID3D11Device> device;
        back_buffer->GetDevice(&device);
        if (device == nullptr) throw std::runtime_error("The capture source has no D3D11 device");
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        if (context == nullptr) throw std::runtime_error("Cannot get the immediate D3D11 device context");
        const uint32_t cs = static_cast<uint32_t>(swapchain->get_color_space());
        WriteStagingTexture(context.Get(), staging.Get(), desc, state.pending, cs, "pre_effects");
        state.saved = state.pending;
        state.source = "pre_effects";
        ++state.taken;
        return;
      }
      ComPtr<ID3D11Texture2D> scene_without_ui;
      ComPtr<IUnknown> stored_scene;
      UINT scene_size = sizeof(IUnknown*);
      if (SUCCEEDED(back_buffer->GetPrivateData(SCENE_WITHOUT_UI_GUID, &scene_size, stored_scene.GetAddressOf())) && stored_scene != nullptr) {
        stored_scene.As(&scene_without_ui);
      }
      ID3D11Texture2D* capture_source = (scene_without_ui != nullptr ? scene_without_ui.Get() : back_buffer);
      ComPtr<ID3D11Device> device;
      capture_source->GetDevice(&device);
      if (device == nullptr) throw std::runtime_error("The capture source has no D3D11 device");
      ComPtr<ID3D11DeviceContext> context;
      device->GetImmediateContext(&context);
      if (context == nullptr) throw std::runtime_error("Cannot get the immediate D3D11 device context");
      const uint32_t cs = static_cast<uint32_t>(swapchain->get_color_space());
      if (state.layers_mode.load(std::memory_order_relaxed)) {
        if (scene_without_ui != nullptr) {
          WriteTexture(device.Get(), context.Get(), scene_without_ui.Get(), state.pending.string() + "_hudless", cs, "layers_hudless");
        }
        WriteTexture(device.Get(), context.Get(), back_buffer, state.pending.string() + "_final_pre", cs, "layers_final_pre");
        state.layers_color_space = cs;
        state.layers_finish_pending.store(true, std::memory_order_release);
        return;
      }
      const char* source_name = (scene_without_ui != nullptr ? "scene_without_ui" : "back_buffer_pre_overlay");
      WriteTexture(device.Get(), context.Get(), capture_source, state.pending, cs, source_name);
      state.saved = state.pending;
      state.source = source_name;
    } catch (const std::exception& error) {
      state.pre_effects_staging.Reset();
      state.pre_effects_source = nullptr;
      state.pre_effects_desc = {};
      state.source.clear();
      state.error = error.what();
    }
    ++state.taken;
    return;
  }
  state.color_space.store(static_cast<uint32_t>(swapchain->get_color_space()), std::memory_order_release);
}

inline void OnFinishPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (!state.layers_finish_pending.load(std::memory_order_acquire) || swapchain == nullptr) return;
  if (queue == nullptr || queue->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(state.mutex);
  if (!state.layers_finish_pending.exchange(false, std::memory_order_relaxed)) return;
  state.layers_mode.store(false, std::memory_order_relaxed);
  try {
    const auto back_buffer_handle = swapchain->get_back_buffer(swapchain->get_current_back_buffer_index()).handle;
    auto* back_buffer = reinterpret_cast<ID3D11Texture2D*>(back_buffer_handle);  // NOLINT(performance-no-int-to-ptr)
    if (back_buffer != nullptr) {
      ComPtr<ID3D11Device> device;
      back_buffer->GetDevice(&device);
      ComPtr<ID3D11DeviceContext> context;
      if (device != nullptr) device->GetImmediateContext(&context);
      if (device != nullptr && context != nullptr) {
        WriteTexture(device.Get(), context.Get(), back_buffer, state.pending.string() + "_final_post", state.layers_color_space, "layers_final_post");
        ComPtr<ID3D11Texture2D> ui_image;
        ComPtr<IUnknown> stored_ui;
        UINT ui_size = sizeof(IUnknown*);
        if (SUCCEEDED(back_buffer->GetPrivateData(UI_IMAGE_GUID, &ui_size, stored_ui.GetAddressOf())) && stored_ui != nullptr) {
          stored_ui.As(&ui_image);
        }
        if (ui_image != nullptr) {
          WriteTexture(device.Get(), context.Get(), ui_image.Get(), state.pending.string() + "_ui", state.layers_color_space, "layers_ui");
        }
      }
    }
    state.saved = state.pending;
    state.source = "layers";
  } catch (const std::exception& error) {
    state.source.clear();
    state.error = error.what();
  }
  ++state.taken;
}

inline void OnReshadePresent(reshade::api::effect_runtime* runtime) {
  if (!state.requested.load(std::memory_order_acquire) || state.color_space.load(std::memory_order_acquire) == NOT_SEEN) return;
  const std::unique_lock lock(state.mutex);
  state.requested.store(false, std::memory_order_relaxed);
  state.error.clear();
  try {
    uint32_t width = 0u;
    uint32_t height = 0u;
    runtime->get_screenshot_width_and_height(&width, &height);
    const auto desc = runtime->get_device()->get_resource_desc(runtime->get_back_buffer(runtime->get_current_back_buffer_index()));
    const auto format = reshade::api::format_to_default_typed(desc.texture.format);
    const uint32_t row_bytes = reshade::api::format_row_pitch(format, width);
    if (row_bytes == 0u || height == 0u) throw std::runtime_error("The back buffer format has no per-pixel size");
    std::vector<uint8_t> pixels(static_cast<size_t>(row_bytes) * height);
    if (!runtime->capture_screenshot(pixels.data())) throw std::runtime_error("ReShade could not copy the back buffer");
    std::filesystem::create_directories(state.pending.parent_path());
    std::ofstream(std::filesystem::path(state.pending).replace_extension(".bin"), std::ios::binary).write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    std::ofstream(std::filesystem::path(state.pending).replace_extension(".json"))
        << Json{{"width", width}, {"height", height}, {"format", static_cast<uint32_t>(format)}, {"color_space", state.color_space.load(std::memory_order_relaxed)}, {"source", "reshade_screenshot"}}.dump();
    state.saved = state.pending;
    state.source = "reshade_screenshot";
    ++state.taken;
  } catch (const std::exception& error) {
    state.source.clear();
    state.error = error.what();
    ++state.taken;
  }
}

inline Json Status() {
  const std::shared_lock lock(state.mutex);
  return {{"taken", state.taken}, {"path", state.saved.string()}, {"source", state.source}, {"error", state.error}};
}

inline void Reset() {
  const std::unique_lock lock(state.mutex);
  state.requested.store(false, std::memory_order_relaxed);
  state.pre_tonemap_armed.store(false, std::memory_order_release);
  state.layers_mode.store(false, std::memory_order_release);
  state.layers_finish_pending.store(false, std::memory_order_release);
  state.pre_effects_staging.Reset();
  state.pre_effects_source = nullptr;
  state.pre_effects_desc = {};
  state.recording_context.Reset();
  state.recorded.Reset();
  state.staging.Reset();
  state.completion.Reset();
  state.finished_list_id = 0u;
  state.query_issued = false;
}

}  // namespace mgsv_probe::screenshot
