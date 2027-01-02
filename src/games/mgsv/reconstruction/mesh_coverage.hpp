/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_MESH_COVERAGE_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_MESH_COVERAGE_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <type_traits>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>
#include "../../../../external/reshade/deps/d3d12/include/directx/D3D12TokenizedProgramFormat.hpp"

#include "../../../utils/command_action.hpp"
#include "../rendering/submission.hpp"
#include "dxbc.hpp"
#include "logging.hpp"
#include "state.hpp"

// Filters MGSV's 8x8 ordered-alpha coverage masks (g_tex_mesh, t15) while
// temporal reconstruction is active. Every deferred and cutout pixel shader
// that discards against t15.w is tagged once at creation by scanning its DXBC.
// Eligible varying-alpha 8x8 BGRA8/RGBA8 UNORM textures are redirected on slot
// 15 to a mutable DEFAULT proxy synced on the immediate context before draw or
// command-list execution (including replays), so the proxy holds each tile's
// rounded alpha mean (RGB intact) while reconstruction is on and exact native
// pixels when reconstruction turns Off. Deferred writes invalidate at execution
// time, immutable constant-alpha textures stay native once inspected, mutable
// constant-alpha textures keep native pixels in their proxy so cached lists
// pick up later varying writes, and transient readback failures copy native
// fallback pixels and retry after a short backoff or the next write.
namespace mgsv::reconstruction::mesh_coverage {

inline constexpr GUID MESH_COVERAGE_SHADER_GUID = {
    .Data1 = 0x9C4E2B71,
    .Data2 = 0x6A13,
    .Data3 = 0x4F8D,
    .Data4 = {0x94, 0x2E, 0x51, 0xB8, 0x3D, 0x70, 0xE2, 0x19},
};
inline constexpr uint32_t MESH_TEXTURE_SLOT = 15u;
inline constexpr uint32_t MESH_TILE_SIZE = 8u;
inline constexpr size_t MESH_TILE_BYTES = static_cast<size_t>(MESH_TILE_SIZE) * MESH_TILE_SIZE * 4u;
inline constexpr uint64_t READBACK_RETRY_DELAY_MS = 1000u;

struct TextureEntry {
  ID3D11Resource* resource = nullptr;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> proxy_texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> proxy_srv;
  bool immutable = false;
  bool synced = false;
  bool has_pixels = false;
  bool is_varying = false;
  bool uploaded_filtered = false;
  uint64_t retry_after_tick = 0u;
  uint8_t min_alpha = 0u;
  uint8_t max_alpha = 0u;
  uint8_t mean_alpha = 0u;
  std::array<uint8_t, MESH_TILE_BYTES> native_pixels = {};
  std::array<uint8_t, MESH_TILE_BYTES> filtered_pixels = {};
};

struct ProxyUse {
  // Keeps the native texture alive for as long as the recorded list can replay
  // it, matching D3D11's own command-list lifetime and preventing address reuse.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct __declspec(uuid("A3E74C18-5F2B-4D90-8B61-2C9E4A07F5D3")) DeviceData {
  std::shared_mutex mutex;
  std::vector<TextureEntry> textures;
  std::vector<uint16_t> logged_alpha_ranges;
};

struct __declspec(uuid("7B219D44-E83C-46A5-9F12-6D40C8A1B3E7")) CommandListData {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> native_srv;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> native_texture;
  DXGI_FORMAT native_format = DXGI_FORMAT_UNKNOWN;
  bool native_immutable = false;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> bound_proxy;
  std::vector<ProxyUse> used_proxies;
  // Non-owning lookup keys only; never dereferenced. D3D11 keeps written
  // resources alive while the recorded list remains alive.
  std::vector<ID3D11Resource*> written_resources;
  bool uses_mesh_alpha_test = false;
  bool replaced = false;
};

inline void MarkDirty(reshade::api::device* device, ID3D11Resource* native_resource) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || native_resource == nullptr) return;
  auto* cache = device->get_private_data<DeviceData>();
  if (cache == nullptr) return;
  {
    const std::shared_lock lock(cache->mutex);
    const bool needs_dirty = std::ranges::any_of(cache->textures, [native_resource](const TextureEntry& entry) {
      return entry.resource == native_resource && (entry.synced || entry.retry_after_tick != 0u);
    });
    if (!needs_dirty) return;
  }
  const std::unique_lock lock(cache->mutex);
  for (auto& entry : cache->textures) {
    if (entry.resource == native_resource) {
      entry.synced = false;
      entry.retry_after_tick = 0u;
    }
  }
}

inline void RecordWrite(reshade::api::command_list* command_list, reshade::api::resource dest) {
  if (command_list == nullptr || dest.handle == 0u) return;
  auto* device = command_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* native_dest = reinterpret_cast<ID3D11Resource*>(dest.handle);                  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    MarkDirty(device, native_dest);
    return;
  }
  auto* data = command_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  const auto desc = device->get_resource_desc(dest);
  if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.width != MESH_TILE_SIZE
      || desc.texture.height != MESH_TILE_SIZE || desc.texture.levels != 1u || desc.texture.depth_or_layers != 1u) return;
  if (std::ranges::find(data->written_resources, native_dest) == data->written_resources.end()) {
    data->written_resources.push_back(native_dest);
  }
}

inline bool SyncProxyOnImmediate(ID3D11Device* native_device, ID3D11DeviceContext* immediate, DeviceData* cache,
                                 ID3D11Texture2D* texture, DXGI_FORMAT format) {
  {
    const uint64_t now = GetTickCount64();
    const std::shared_lock lock(cache->mutex);
    for (const auto& entry : cache->textures) {
      if (entry.resource == texture && entry.format == format) {
        const bool want_filtered = state::IsEnabled() && entry.is_varying;
        if (entry.synced && entry.has_pixels && entry.uploaded_filtered == want_filtered) {
          return entry.is_varying;
        }
        if (!entry.synced && entry.retry_after_tick != 0u && now < entry.retry_after_tick) {
          return false;
        }
        break;
      }
    }
  }

  // Serialize immediate-context readback and proxy updates with Present and
  // reconstruction transitions that share the execution lock.
  const rendering::submission::ExecutionGuard execution_guard;
  const bool enabled = state::IsEnabled();
  const uint64_t now_guarded = GetTickCount64();
  Microsoft::WRL::ComPtr<ID3D11Texture2D> proxy_texture;
  bool synced = false;
  bool has_pixels = false;
  bool is_varying = false;
  uint8_t cached_min_alpha = 0u;
  uint8_t cached_max_alpha = 0u;
  uint8_t cached_mean_alpha = 0u;
  std::array<uint8_t, MESH_TILE_BYTES> native_pixels = {};
  std::array<uint8_t, MESH_TILE_BYTES> filtered_pixels = {};
  {
    const std::shared_lock lock(cache->mutex);
    bool found = false;
    for (const auto& entry : cache->textures) {
      if (entry.resource == texture && entry.format == format) {
        found = true;
        const bool want_filtered = enabled && entry.is_varying;
        if (entry.synced && entry.has_pixels && entry.uploaded_filtered == want_filtered) {
          return entry.is_varying;
        }
        if (!entry.synced && entry.retry_after_tick != 0u && now_guarded < entry.retry_after_tick) {
          return false;
        }
        proxy_texture = entry.proxy_texture;
        synced = entry.synced;
        has_pixels = entry.has_pixels;
        is_varying = entry.is_varying;
        if (synced && has_pixels) {
          cached_min_alpha = entry.min_alpha;
          cached_max_alpha = entry.max_alpha;
          cached_mean_alpha = entry.mean_alpha;
          native_pixels = entry.native_pixels;
          filtered_pixels = entry.filtered_pixels;
        }
        break;
      }
    }
    if (!found || proxy_texture == nullptr) return false;
  }

  const auto commit_entry = [cache, texture, format, &proxy_texture](const auto& apply_update) {
    const std::unique_lock lock(cache->mutex);
    for (auto& entry : cache->textures) {
      if (entry.resource == texture && entry.format == format && entry.proxy_texture.Get() == proxy_texture.Get()) {
        apply_update(&entry);
        break;
      }
    }
  };
  const auto log_filtered = [](uint8_t min_value, uint8_t max_value, uint8_t mean_value) {
    logging::Info("mesh coverage texture filtered size=8x8 alpha_range=",
                  static_cast<uint32_t>(min_value), "..", static_cast<uint32_t>(max_value),
                  " mean=", static_cast<uint32_t>(mean_value));
  };

  if (synced && has_pixels) {
    const bool upload_filtered = enabled && is_varying;
    const auto& pixels = (upload_filtered ? filtered_pixels : native_pixels);
    immediate->UpdateSubresource(proxy_texture.Get(), 0u, nullptr, pixels.data(), MESH_TILE_SIZE * 4u, 0u);
    const auto range_key = static_cast<uint16_t>(cached_min_alpha | (static_cast<uint16_t>(cached_max_alpha) << 8u));
    bool should_log = false;
    commit_entry([cache, upload_filtered, range_key, &should_log](TextureEntry* entry) {
      entry->uploaded_filtered = upload_filtered;
      if (upload_filtered && std::ranges::find(cache->logged_alpha_ranges, range_key) == cache->logged_alpha_ranges.end()) {
        cache->logged_alpha_ranges.push_back(range_key);
        should_log = true;
      }
    });
    if (should_log) {
      log_filtered(cached_min_alpha, cached_max_alpha, cached_mean_alpha);
    }
    return is_varying;
  }

  static std::atomic_flag warned_readback;
  const D3D11_TEXTURE2D_DESC staging_desc = {
      .Width = MESH_TILE_SIZE,
      .Height = MESH_TILE_SIZE,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_STAGING,
      .BindFlags = 0u,
      .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
      .MiscFlags = 0u,
  };
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const bool created_staging = SUCCEEDED(native_device->CreateTexture2D(&staging_desc, nullptr, &staging));
  bool mapped_ok = false;
  if (created_staging) {
    immediate->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, texture, 0u, nullptr);
    mapped_ok = SUCCEEDED(immediate->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped));
  }

  uint8_t min_alpha = 255u;
  uint8_t max_alpha = 0u;
  uint32_t sum_alpha = 0u;
  const bool read_ok = mapped_ok && mapped.pData != nullptr && mapped.RowPitch >= MESH_TILE_SIZE * 4u;
  if (read_ok) {
    const auto* source = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0u; y < MESH_TILE_SIZE; ++y) {
      const auto* row = source + (static_cast<size_t>(y) * mapped.RowPitch);
      std::memcpy(native_pixels.data() + (static_cast<size_t>(y) * MESH_TILE_SIZE * 4u), row, MESH_TILE_SIZE * 4u);
      for (uint32_t x = 0u; x < MESH_TILE_SIZE; ++x) {
        const uint8_t alpha = row[(x * 4u) + 3u];
        min_alpha = std::min(min_alpha, alpha);
        max_alpha = std::max(max_alpha, alpha);
        sum_alpha += alpha;
      }
    }
  }
  if (mapped_ok) {
    immediate->Unmap(staging.Get(), 0u);
  }

  if (!read_ok) {
    if (!warned_readback.test_and_set(std::memory_order_relaxed)) {
      logging::Warn("mesh coverage readback failed; copying native texture to proxy");
    }
    immediate->CopySubresourceRegion(proxy_texture.Get(), 0u, 0u, 0u, 0u, texture, 0u, nullptr);
    const uint64_t retry_after_tick = GetTickCount64() + READBACK_RETRY_DELAY_MS;
    commit_entry([retry_after_tick](TextureEntry* entry) {
      entry->synced = false;
      entry->has_pixels = false;
      entry->is_varying = false;
      entry->uploaded_filtered = false;
      entry->retry_after_tick = retry_after_tick;
    });
    return false;
  }

  is_varying = min_alpha != max_alpha;
  filtered_pixels = native_pixels;
  const auto mean_alpha = static_cast<uint8_t>((sum_alpha + 32u) / 64u);
  if (is_varying) {
    for (size_t texel = 0u; texel < static_cast<size_t>(MESH_TILE_SIZE) * MESH_TILE_SIZE; ++texel) {
      filtered_pixels[(texel * 4u) + 3u] = mean_alpha;
    }
  }
  const bool upload_filtered = enabled && is_varying;
  const auto& pixels = (upload_filtered ? filtered_pixels : native_pixels);
  immediate->UpdateSubresource(proxy_texture.Get(), 0u, nullptr, pixels.data(), MESH_TILE_SIZE * 4u, 0u);

  const auto range_key = static_cast<uint16_t>(min_alpha | (static_cast<uint16_t>(max_alpha) << 8u));
  const bool can_log = !is_varying || upload_filtered;
  bool should_log = false;
  commit_entry([cache, is_varying, upload_filtered, min_alpha, max_alpha, mean_alpha, &native_pixels, &filtered_pixels, range_key, can_log, &should_log](TextureEntry* entry) {
    entry->synced = true;
    entry->has_pixels = true;
    entry->is_varying = is_varying;
    entry->uploaded_filtered = upload_filtered;
    entry->retry_after_tick = 0u;
    entry->min_alpha = min_alpha;
    entry->max_alpha = max_alpha;
    entry->mean_alpha = mean_alpha;
    entry->native_pixels = native_pixels;
    entry->filtered_pixels = filtered_pixels;
    if (can_log && std::ranges::find(cache->logged_alpha_ranges, range_key) == cache->logged_alpha_ranges.end()) {
      cache->logged_alpha_ranges.push_back(range_key);
      should_log = true;
    }
  });
  if (should_log) {
    if (is_varying) {
      log_filtered(min_alpha, max_alpha, mean_alpha);
    } else {
      logging::Info("mesh coverage texture kept native (constant alpha=", static_cast<uint32_t>(min_alpha), ")");
    }
  }
  return is_varying;
}

inline void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout /*layout*/,
                           uint32_t count, const reshade::api::pipeline_subobject* objects,
                           reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d11 || pipeline.handle == 0u || count != 1u || objects == nullptr
      || objects[0].type != reshade::api::pipeline_subobject_type::pixel_shader || objects[0].data == nullptr) return;
  const auto& shader = *static_cast<const reshade::api::shader_desc*>(objects[0].data);
  bool has_discard = false;
  bool reads_t15_alpha = false;
  const bool parsed = dxbc::ForEachInstruction(shader.code, shader.code_size, [&](D3D10_SB_OPCODE_TYPE opcode, uint32_t token, size_t instruction, size_t end) {
    size_t operand_count = 0u;
    switch (opcode) {
      case D3D10_SB_OPCODE_DISCARD: {
        size_t cursor = instruction + 1u;
        for (auto extension = token; DECODE_IS_D3D10_SB_OPCODE_EXTENDED(extension) != 0u;) {
          if (cursor >= end) return false;
          extension = dxbc::ReadWord(shader.code, cursor++);
        }
        if (!dxbc::ReadOperand(shader.code, &cursor, end) || cursor != end) return false;
        has_discard = true;
        return true;
      }
      case D3D10_SB_OPCODE_LD:
        operand_count = 3u;
        break;
      case D3D10_SB_OPCODE_SAMPLE:
        operand_count = 4u;
        break;
      case D3D10_SB_OPCODE_SAMPLE_L:
      case D3D10_SB_OPCODE_SAMPLE_B:
      case D3D10_SB_OPCODE_SAMPLE_C:
      case D3D10_SB_OPCODE_SAMPLE_C_LZ:
        operand_count = 5u;
        break;
      case D3D10_SB_OPCODE_SAMPLE_D:
        operand_count = 6u;
        break;
      default:
        return true;
    }

    size_t cursor = instruction + 1u;
    for (auto extension = token; DECODE_IS_D3D10_SB_OPCODE_EXTENDED(extension) != 0u;) {
      if (cursor >= end) return false;
      extension = dxbc::ReadWord(shader.code, cursor++);
    }
    std::array<dxbc::Operand, 6> operands = {};
    for (size_t index = 0u; index < operand_count; ++index) {
      const auto operand = dxbc::ReadOperand(shader.code, &cursor, end);
      if (!operand) return false;
      operands[index] = *operand;
    }
    if (cursor != end) return false;
    if (opcode != D3D10_SB_OPCODE_LD && operands[3].type != D3D10_SB_OPERAND_TYPE_SAMPLER) return false;

    const auto& dst = operands[0];
    const auto& resource = operands[2];
    if (dst.type != D3D10_SB_OPERAND_TYPE_NULL && resource.type == D3D10_SB_OPERAND_TYPE_RESOURCE
        && resource.direct && resource.index == MESH_TEXTURE_SLOT) {
      uint32_t write_mask = 0xFu;
      if (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(dst.token) == D3D10_SB_OPERAND_4_COMPONENT
          && DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(dst.token) == D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) {
        write_mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(dst.token) >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
      }
      if (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(resource.token) == D3D10_SB_OPERAND_4_COMPONENT) {
        switch (DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(resource.token)) {
          case D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE:
            for (uint32_t lane = 0u; lane < 4u; ++lane) {
              if ((write_mask & (1u << lane)) != 0u
                  && DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(resource.token, lane) == D3D10_SB_4_COMPONENT_W) {
                reads_t15_alpha = true;
              }
            }
            break;
          case D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE:
            if (write_mask != 0u
                && DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(resource.token) == D3D10_SB_4_COMPONENT_W) {
              reads_t15_alpha = true;
            }
            break;
          case D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE: {
            const uint32_t src_mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(resource.token) >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
            if ((write_mask & src_mask & 8u) != 0u) {
              reads_t15_alpha = true;
            }
            break;
          }
          default:
            break;
        }
      }
    }
    return true;
  });
  if (parsed && has_discard && reads_t15_alpha) {
    const uint8_t flag = 1u;
    auto* object = reinterpret_cast<ID3D11DeviceChild*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
    object->SetPrivateData(MESH_COVERAGE_SHADER_GUID, sizeof(flag), &flag);
  }
}

inline void OnBindPipeline(reshade::api::command_list* command_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if ((stages & reshade::api::pipeline_stage::pixel_shader) == reshade::api::pipeline_stage{}) return;
  auto* data = command_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  uint8_t flag = 0u;
  if (pipeline.handle != 0u) {
    auto* object = reinterpret_cast<ID3D11DeviceChild*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
    UINT bytes = sizeof(flag);
    if (FAILED(object->GetPrivateData(MESH_COVERAGE_SHADER_GUID, &bytes, &flag)) || bytes != sizeof(flag)) {
      flag = 0u;
    }
  }
  data->uses_mesh_alpha_test = flag != 0u;
}

inline void OnPushDescriptors(reshade::api::command_list* command_list, reshade::api::shader_stage stages,
                              reshade::api::pipeline_layout /*layout*/, uint32_t /*parameter*/,
                              const reshade::api::descriptor_table_update& update) {
  if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(reshade::api::shader_stage::pixel)) == 0u
      || update.type != reshade::api::descriptor_type::shader_resource_view) return;
  if (update.binding > MESH_TEXTURE_SLOT || update.count <= MESH_TEXTURE_SLOT - update.binding) return;
  auto* data = command_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  // ReShade invokes this after the native PSSetShaderResources call overwrote
  // slot 15, even when the game rebound the same native SRV pointer.
  data->replaced = false;
  data->bound_proxy.Reset();
  const auto* views = static_cast<const reshade::api::resource_view*>(update.descriptors);
  auto* srv = (views != nullptr
                   ? reinterpret_cast<ID3D11ShaderResourceView*>(views[MESH_TEXTURE_SLOT - update.binding].handle)  // NOLINT(performance-no-int-to-ptr)
                   : nullptr);
  if (data->native_srv.Get() == srv) return;
  data->native_srv = srv;
  data->native_texture.Reset();
  data->native_format = DXGI_FORMAT_UNKNOWN;
  data->native_immutable = false;
  if (srv == nullptr) return;
  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv->GetDesc(&srv_desc);
  if (srv_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || srv_desc.Texture2D.MostDetailedMip != 0u
      || (srv_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && srv_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) return;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  srv->GetResource(&resource);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (resource == nullptr || FAILED(resource.As(&texture))) return;
  D3D11_TEXTURE2D_DESC desc = {};
  texture->GetDesc(&desc);
  if (desc.Width != MESH_TILE_SIZE || desc.Height != MESH_TILE_SIZE || desc.MipLevels != 1u || desc.ArraySize != 1u
      || desc.SampleDesc.Count != 1u
      || (desc.Usage != D3D11_USAGE_DEFAULT && desc.Usage != D3D11_USAGE_IMMUTABLE)
      || desc.CPUAccessFlags != 0u
      || (desc.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS)) != 0u) return;
  data->native_texture = std::move(texture);
  data->native_format = srv_desc.Format;
  data->native_immutable = desc.Usage == D3D11_USAGE_IMMUTABLE;
}

inline void OnExecuteSecondaryCommandList(reshade::api::command_list* command_list,
                                          reshade::api::command_list* secondary_command_list) {
  if (command_list == nullptr || secondary_command_list == nullptr) return;
  auto* device = command_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;

  // ReShade invokes FinishCommandList as (finished list, recording deferred context).
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> recording_context;
  auto* secondary_native = reinterpret_cast<IUnknown*>(secondary_command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (secondary_native != nullptr && SUCCEEDED(secondary_native->QueryInterface(IID_PPV_ARGS(&recording_context)))
      && recording_context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
    auto* recording_data = secondary_command_list->get_private_data<CommandListData>();
    auto* finished_data = command_list->get_private_data<CommandListData>();
    if (recording_data != nullptr && finished_data != nullptr) {
      finished_data->used_proxies = std::move(recording_data->used_proxies);
      finished_data->written_resources = std::move(recording_data->written_resources);
      recording_data->used_proxies.clear();
      recording_data->written_resources.clear();
    }
    return;
  }

  auto* target_context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* secondary_data = secondary_command_list->get_private_data<CommandListData>();
  if (target_context == nullptr || secondary_data == nullptr) return;
  if (target_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    auto* target_data = command_list->get_private_data<CommandListData>();
    if (target_data == nullptr) return;
    auto* cache = device->get_private_data<DeviceData>();
    for (const auto& proxy : secondary_data->used_proxies) {
      if (std::ranges::find(target_data->written_resources, proxy.texture.Get()) != target_data->written_resources.end()) {
        // The outer list writes this texture before executing secondary, so
        // copy post-write native pixels on the deferred timeline before
        // secondary runs instead of syncing pre-write pixels on immediate.
        Microsoft::WRL::ComPtr<ID3D11Texture2D> proxy_texture;
        if (cache != nullptr) {
          const std::shared_lock lock(cache->mutex);
          for (const auto& entry : cache->textures) {
            if (entry.resource == proxy.texture.Get() && entry.format == proxy.format) {
              proxy_texture = entry.proxy_texture;
              break;
            }
          }
        }
        if (proxy_texture != nullptr) {
          target_context->CopySubresourceRegion(proxy_texture.Get(), 0u, 0u, 0u, 0u, proxy.texture.Get(), 0u, nullptr);
        }
        continue;
      }
      const bool exists = std::ranges::any_of(target_data->used_proxies, [&proxy](const ProxyUse& existing) {
        return existing.texture.Get() == proxy.texture.Get() && existing.format == proxy.format;
      });
      if (!exists) {
        target_data->used_proxies.push_back(proxy);
      }
    }
    for (auto* written : secondary_data->written_resources) {
      if (std::ranges::find(target_data->written_resources, written) == target_data->written_resources.end()) {
        target_data->written_resources.push_back(written);
      }
    }
    return;
  }

  if (!secondary_data->used_proxies.empty()) {
    if (auto* cache = device->get_private_data<DeviceData>(); cache != nullptr) {
      auto* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
      for (const auto& proxy : secondary_data->used_proxies) {
        SyncProxyOnImmediate(native_device, target_context, cache, proxy.texture.Get(), proxy.format);
      }
    }
  }
  for (auto* written : secondary_data->written_resources) {
    MarkDirty(device, written);
  }
}

inline constexpr auto DRAW_CALLBACK = [](auto& command) {
  if (!command.IsDispatch()) {
    if (auto* data = command.cmd_list->template get_private_data<CommandListData>(); data != nullptr) {
      const bool written_in_list = data->native_texture != nullptr
                                   && std::ranges::find(data->written_resources, data->native_texture.Get()) != data->written_resources.end();
      const bool wants_filter = state::IsEnabled() && data->uses_mesh_alpha_test && data->native_texture != nullptr && !written_in_list;
      if (wants_filter || data->replaced) {
        auto* device = command.cmd_list->get_device();
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> desired;
        if (wants_filter) {
          if (auto* cache = device->template get_private_data<DeviceData>(); cache != nullptr) {
            bool found = false;
            {
              const std::shared_lock lock(cache->mutex);
              for (const auto& entry : cache->textures) {
                if (entry.resource == data->native_texture.Get() && entry.format == data->native_format) {
                  found = true;
                  if (!(entry.immutable && entry.synced && entry.has_pixels && !entry.is_varying)) {
                    desired = entry.proxy_srv;
                  }
                  break;
                }
              }
            }
            if (!found) {
              const D3D11_TEXTURE2D_DESC proxy_desc = {
                  .Width = MESH_TILE_SIZE,
                  .Height = MESH_TILE_SIZE,
                  .MipLevels = 1u,
                  .ArraySize = 1u,
                  .Format = data->native_format,
                  .SampleDesc = {.Count = 1u, .Quality = 0u},
                  .Usage = D3D11_USAGE_DEFAULT,
                  .BindFlags = D3D11_BIND_SHADER_RESOURCE,
                  .CPUAccessFlags = 0u,
                  .MiscFlags = 0u,
              };
              const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
                  .Format = data->native_format,
                  .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
                  .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u},
              };
              auto* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
              Microsoft::WRL::ComPtr<ID3D11Texture2D> created_texture;
              Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> created_srv;
              if (SUCCEEDED(native_device->CreateTexture2D(&proxy_desc, nullptr, &created_texture))
                  && SUCCEEDED(native_device->CreateShaderResourceView(created_texture.Get(), &srv_desc, &created_srv))) {
                const std::unique_lock lock(cache->mutex);
                for (const auto& entry : cache->textures) {
                  if (entry.resource == data->native_texture.Get() && entry.format == data->native_format) {
                    found = true;
                    if (!(entry.immutable && entry.synced && entry.has_pixels && !entry.is_varying)) {
                      desired = entry.proxy_srv;
                    }
                    break;
                  }
                }
                if (!found) {
                  desired = created_srv;
                  cache->textures.push_back({
                      .resource = data->native_texture.Get(),
                      .format = data->native_format,
                      .proxy_texture = std::move(created_texture),
                      .proxy_srv = std::move(created_srv),
                      .immutable = data->native_immutable,
                  });
                }
              } else {
                static std::atomic_flag warned_create;
                if (!warned_create.test_and_set(std::memory_order_relaxed)) {
                  logging::Warn("could not create mesh coverage proxy texture; keeping native texture");
                }
              }
            }
            if (desired != nullptr) {
              if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
                auto* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
                if (!SyncProxyOnImmediate(native_device, context, cache, data->native_texture.Get(), data->native_format)) {
                  desired.Reset();
                }
              } else {
                // Record dependency even when bound_proxy is already bound so a
                // FinishCommandList(TRUE) continuation list still syncs it.
                const bool exists = std::ranges::any_of(data->used_proxies, [data](const ProxyUse& existing) {
                  return existing.texture.Get() == data->native_texture.Get() && existing.format == data->native_format;
                });
                if (!exists) {
                  data->used_proxies.push_back({
                      .texture = data->native_texture,
                      .format = data->native_format,
                  });
                }
              }
            }
          }
        }
        // Bind through the native context so ReShade does not echo our swap
        // back to OnPushDescriptors as a game binding.
        if (desired != nullptr) {
          if (!data->replaced || data->bound_proxy.Get() != desired.Get()) {
            ID3D11ShaderResourceView* srv = desired.Get();
            context->PSSetShaderResources(MESH_TEXTURE_SLOT, 1u, &srv);
            data->replaced = true;
            data->bound_proxy = std::move(desired);
          }
        } else if (data->replaced) {
          ID3D11ShaderResourceView* native = data->native_srv.Get();
          context->PSSetShaderResources(MESH_TEXTURE_SLOT, 1u, &native);
          data->replaced = false;
          data->bound_proxy.Reset();
        }
      }
    }
  }
  return renodx::utils::command_action::CallbackResult<std::remove_reference_t<decltype(command)>>{};
};

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0u) return;
  auto* cache = device->get_private_data<DeviceData>();
  if (cache == nullptr) return;
  auto* native_resource = reinterpret_cast<ID3D11Resource*>(resource.handle);  // NOLINT(performance-no-int-to-ptr)
  {
    const std::shared_lock lock(cache->mutex);
    const bool tracked = std::ranges::any_of(cache->textures, [native_resource](const TextureEntry& entry) {
      return entry.resource == native_resource;
    });
    if (!tracked) return;
  }
  std::vector<TextureEntry> retired;
  {
    const std::unique_lock lock(cache->mutex);
    for (size_t index = 0u; index < cache->textures.size();) {
      if (cache->textures[index].resource == native_resource) {
        retired.push_back(std::move(cache->textures[index]));
        cache->textures[index] = std::move(cache->textures.back());
        cache->textures.pop_back();
      } else {
        ++index;
      }
    }
  }
}

inline bool OnCopyResource(reshade::api::command_list* command_list, reshade::api::resource /*source*/, reshade::api::resource dest) {
  RecordWrite(command_list, dest);
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* command_list, reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource dest, uint32_t dest_subresource,
                                const reshade::api::subresource_box* /*dest_box*/, reshade::api::filter_mode /*filter*/) {
  if (dest_subresource == 0u) {
    RecordWrite(command_list, dest);
  }
  return false;
}

inline bool OnUpdateTextureRegion(reshade::api::device* device, const reshade::api::subresource_data& /*data*/,
                                  reshade::api::resource dest, uint32_t dest_subresource,
                                  const reshade::api::subresource_box* /*dest_box*/) {
  if (dest_subresource == 0u && dest.handle != 0u) {
    MarkDirty(device, reinterpret_cast<ID3D11Resource*>(dest.handle));  // NOLINT(performance-no-int-to-ptr)
  }
  return false;
}

inline bool OnUpdateTextureRegionCommand(reshade::api::command_list* command_list, const reshade::api::subresource_data& /*data*/,
                                         reshade::api::resource dest, uint32_t dest_subresource,
                                         const reshade::api::subresource_box* /*dest_box*/) {
  if (dest_subresource == 0u) {
    RecordWrite(command_list, dest);
  }
  return false;
}

inline bool OnResolveTextureRegion(reshade::api::command_list* command_list, reshade::api::resource /*source*/,
                                   uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                   reshade::api::resource dest, uint32_t dest_subresource,
                                   uint32_t /*dest_x*/, uint32_t /*dest_y*/, uint32_t /*dest_z*/,
                                   reshade::api::format /*format*/) {
  if (dest_subresource == 0u) {
    RecordWrite(command_list, dest);
  }
  return false;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->create_private_data<DeviceData>();
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  std::vector<TextureEntry> retired_textures;
  if (auto* cache = device->get_private_data<DeviceData>(); cache != nullptr) {
    const std::unique_lock lock(cache->mutex);
    retired_textures.swap(cache->textures);
  }
  device->destroy_private_data<DeviceData>();
}

inline void OnInitCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->create_private_data<CommandListData>();
  }
}

inline void OnResetCommandList(reshade::api::command_list* command_list) {
  if (auto* data = command_list->get_private_data<CommandListData>(); data != nullptr) {
    *data = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->destroy_private_data<CommandListData>();
  }
}

inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
    reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
    reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
    reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
    reshade::register_event<reshade::addon_event::execute_secondary_command_list>(OnExecuteSecondaryCommandList);
    reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
    reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResource);
    reshade::register_event<reshade::addon_event::copy_texture_region>(OnCopyTextureRegion);
    reshade::register_event<reshade::addon_event::update_texture_region>(OnUpdateTextureRegion);
    reshade::register_event<reshade::addon_event::update_texture_region_command>(OnUpdateTextureRegionCommand);
    reshade::register_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegion);
    renodx::utils::command_action::Register(DRAW_CALLBACK, {.command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW | renodx::utils::command_action::COMMAND_TYPE_INDIRECT});
  } else if (reason == DLL_PROCESS_DETACH) {
    renodx::utils::command_action::Unregister(DRAW_CALLBACK);
    reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
    reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
    reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
    reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::unregister_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
    reshade::unregister_event<reshade::addon_event::execute_secondary_command_list>(OnExecuteSecondaryCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
    reshade::unregister_event<reshade::addon_event::copy_resource>(OnCopyResource);
    reshade::unregister_event<reshade::addon_event::copy_texture_region>(OnCopyTextureRegion);
    reshade::unregister_event<reshade::addon_event::update_texture_region>(OnUpdateTextureRegion);
    reshade::unregister_event<reshade::addon_event::update_texture_region_command>(OnUpdateTextureRegionCommand);
    reshade::unregister_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegion);
  }
}

}  // namespace mgsv::reconstruction::mesh_coverage

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_MESH_COVERAGE_HPP_
