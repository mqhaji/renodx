// SPDX-License-Identifier: MIT
// Local diagnostic code. Never stage this directory or its output.
#ifndef MGSV_LIGHTING_PROBE_STABILITY_HPP_
#define MGSV_LIGHTING_PROBE_STABILITY_HPP_

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <processthreadsapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "../../utils/resource.hpp"
#include "command_lists.hpp"
#include "ownership.hpp"
#include "render_targets.hpp"

namespace mgsv_probe::stability {

using Microsoft::WRL::ComPtr;
using Json = nlohmann::json;
inline constexpr GUID IDENTITY = {.Data1 = 0xecc201ad, .Data2 = 0x09ea, .Data3 = 0x42ad, .Data4 = {0xa2, 0xd1, 0xf2, 0x08, 0xf5, 0x40, 0xb6, 0x11}};
inline constexpr GUID RESOURCE_ID = {.Data1 = 0x9823a44c, .Data2 = 0xb8ea, .Data3 = 0x41a0, .Data4 = {0xac, 0xdb, 0x78, 0x6a, 0xa9, 0x8c, 0xb9, 0xf3}};

struct Identity {
  uint32_t crc = 0u;
  uint32_t reference = 0u;
  uint64_t fingerprint = 0u;
  uint32_t color_target_mask = 0u;
  bool output_signature_known = false;
  // t and u registers the bytecode declares; declared is not proof of a read.
  std::array<uint64_t, 2> texture_slots = {};
  uint64_t uav_slots = 0u;
  bool resources_known = false;
};
struct Reference {
  std::string name;
  std::vector<uint8_t> bytes;
  uint64_t fingerprint = 0u;
  std::vector<std::string> aliases;
};
struct Snapshot {
  ComPtr<ID3D11Resource> image;
  Json metadata;
  UINT row_bytes = 0u;
  UINT rows = 0u;
};
struct Recording {
  ComPtr<ID3D11DeviceContext> context;
  uint64_t finished_list_id = 0u;
  uintptr_t finished_list_address = 0u;
  uint64_t serial = 0u;
  uint64_t executions = 0u;
  bool closed = false;
  bool start_known = false;
  Json events = Json::array();
  std::vector<Snapshot> snapshots;
};
// One GPU span: a recorded draw or dispatch (recording set) or an executed
// list on the immediate context (timeline entry).
struct Timestamp {
  std::shared_ptr<Recording> recording;
  size_t index = 0u;
  ComPtr<ID3D11Query> start;
  ComPtr<ID3D11Query> end;
};
struct Session {
  std::shared_mutex mutex;
  uint64_t unexpanded_draws = 0u;
  Json shader_counts = Json::object();
  ComPtr<ID3D11DeviceContext> immediate;
  ComPtr<ID3D11Query> completion;
  ComPtr<ID3D11InfoQueue> debug_queue;
  uint64_t debug_cursor = 0u;
  uint64_t debug_discarded = 0u;
  Json debug_messages = Json::array();
  // Open an existing registry without registering a module or electing a handler.
  std::shared_ptr<void> registry_mapping;
  std::shared_ptr<void> registry_view;
  renodx::utils::resource::SharedData* registry = nullptr;
  std::vector<std::shared_ptr<Recording>> recordings;
  std::vector<Snapshot> frozen;
  Json timeline = Json::array();
  Json resources = Json::object();
  Json omitted = Json::object();
  Json references = Json::array();
  Json provenance = Json::object();
  std::filesystem::path directory;
  std::string label;
  std::vector<std::string> snapshot_shaders;
  std::vector<std::string> snapshot_roles;
  std::vector<float> patch_region;
  bool pixels = false;
  bool patches = false;
  bool draw_inventory = false;
  // Leaves the per-event lists out of the manifest; readbacks keep their
  // event numbers.
  bool lean = false;
  // GPU timestamps around every draw, dispatch and executed list in the
  // interval. Deferred lists carry their own timestamp writes, so each span
  // is measured where the GPU executes it.
  bool gpu_timing = false;
  ComPtr<ID3D11Query> timing_disjoint;
  ComPtr<ID3D11Query> timing_start;
  ComPtr<ID3D11Query> timing_end;
  std::vector<Timestamp> timestamps;
  uint64_t timestamp_failures = 0u;
  bool collecting = false;
  bool draining = false;
  bool completed = false;
  uint32_t frame = 0u;
  uint32_t frames = 0u;
  uint64_t sequence = 0u;
  uint64_t events = 0u;
  uint64_t dropped_events = 0u;
  uint64_t bytes = 0u;
  uint64_t budget = 0u;
  uint64_t started = 0u;
  uint64_t stopped = 0u;
  uint64_t executions = 0u;
  uint64_t unobserved_executions = 0u;
  std::string status = "Waiting for a full Present interval";
};
struct State {
  std::shared_mutex mutex;
  std::shared_ptr<Session> session;
  std::vector<Reference> references;
};
static State state;
static std::atomic<bool> active = false;
static std::atomic<uint64_t> next_resource = 1u;
static thread_local bool internal_copy = false;
inline constexpr uint64_t MAX_EVENTS = 65536u;
inline constexpr size_t MAX_TIMESTAMPS = 65536u;

// Ends a new start timestamp on context and returns the pair; the caller ends
// the second query after the measured work. The session lock must be held.
inline Timestamp BeginTimestamp(Session* session, ID3D11DeviceContext* context) {
  Timestamp timestamp;
  if (!session->gpu_timing || session->timestamps.size() >= MAX_TIMESTAMPS) return timestamp;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  const D3D11_QUERY_DESC description = {.Query = D3D11_QUERY_TIMESTAMP};
  if (FAILED(device->CreateQuery(&description, &timestamp.start)) || FAILED(device->CreateQuery(&description, &timestamp.end))) {
    ++session->timestamp_failures;
    return {};
  }
  context->End(timestamp.start.Get());
  return timestamp;
}

inline uint64_t Fingerprint(const void* data, size_t bytes) {
  uint64_t result = 14695981039346656037ULL;
  for (size_t index = 0u; index < bytes; ++index) {
    result = (result ^ static_cast<const uint8_t*>(data)[index]) * 1099511628211ULL;
  }
  return result;
}

inline Json Status() {
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return {{"active", false}, {"status", "Idle"}, {"stage_patches_supported", true}, {"forward_draws_supported", true}, {"patch_region_supported", true}};
  const std::shared_lock lock(session->mutex);
  return {{"active", !session->completed}, {"status", session->status}, {"frame", session->frame}, {"frames", session->frames}, {"events", session->events}, {"dropped_events", session->dropped_events}, {"snapshot_bytes", session->bytes}, {"budget_bytes", session->budget}, {"path", session->directory.string()}, {"stage_patches_supported", true}, {"forward_draws_supported", true}, {"patch_region_supported", true}, {"patches", session->patches}, {"draw_inventory", session->draw_inventory}};
}

inline void Identify(ID3D11DeviceChild* shader, const void* code, size_t bytes, uint32_t crc) {
  if (shader == nullptr || code == nullptr) return;
  Identity identity = {.crc = crc, .fingerprint = Fingerprint(code, bytes)};
  static const std::shared_ptr<void> COMPILER(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* module) {
    if (module != nullptr) {
      FreeLibrary(static_cast<HMODULE>(module));
    }
  });
  using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
  const auto reflect = reinterpret_cast<Reflect>(COMPILER != nullptr ? GetProcAddress(static_cast<HMODULE>(COMPILER.get()), "D3DReflect") : nullptr);
  ComPtr<ID3D11ShaderReflection> reflection;
  if (reflect != nullptr && SUCCEEDED(reflect(code, bytes, __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(reflection.GetAddressOf())))) {
    D3D11_SHADER_DESC desc = {};
    if (SUCCEEDED(reflection->GetDesc(&desc))) {
      identity.output_signature_known = true;
      for (UINT index = 0u; index < desc.OutputParameters; ++index) {
        D3D11_SIGNATURE_PARAMETER_DESC parameter = {};
        if (SUCCEEDED(reflection->GetOutputParameterDesc(index, &parameter)) && parameter.SystemValueType == D3D_NAME_TARGET && parameter.SemanticIndex < 8u) {
          identity.color_target_mask |= 1u << parameter.SemanticIndex;
        }
      }
    }
  }
  // Declared t and u registers come from the SM4/5 token stream: release
  // bytecode can strip RDEF reflection, but its dcl_ instructions remain.
  const auto* data = static_cast<const uint8_t*>(code);
  const auto read = [data](size_t offset) {
    uint32_t value = 0u;
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
  };
  const uint32_t chunks = bytes >= 32u && std::memcmp(data, "DXBC", 4u) == 0 ? read(28u) : 0u;
  for (uint32_t chunk = 0u; chunk < chunks && 32u + ((chunk + 1u) * 4u) <= bytes; ++chunk) {
    const size_t offset = read(32u + (chunk * 4u));
    if (offset + 16u > bytes || (std::memcmp(data + offset, "SHDR", 4u) != 0 && std::memcmp(data + offset, "SHEX", 4u) != 0)) continue;
    const size_t program = offset + 8u;
    const size_t length = std::min<size_t>(read(program + 4u), (bytes - program) / 4u);
    identity.resources_known = true;
    for (size_t token = 2u; token < length;) {
      const uint32_t opcode = read(program + (token * 4u));
      const uint32_t type = opcode & 0x7FFu;
      size_t size = (opcode >> 24u) & 0x7Fu;
      // Custom data (53) stores its length in the following token.
      if (type == 53u) size = token + 1u < length ? read(program + ((token + 1u) * 4u)) : 0u;
      if (size == 0u) break;
      // dcl_resource, dcl_resource_raw/structured, dcl_uav_typed/raw/structured.
      const bool texture = type == 88u || type == 161u || type == 162u;
      const bool uav = type == 156u || type == 157u || type == 158u;
      if ((texture || uav) && token + 3u < length) {
        const uint32_t operand = read(program + ((token + 1u) * 4u));
        const uint32_t slot = read(program + ((token + 2u + (operand >> 31u)) * 4u));
        if (texture && slot < 128u) identity.texture_slots[slot / 64u] |= uint64_t{1} << (slot % 64u);
        if (uav && slot < 64u) identity.uav_slots |= uint64_t{1} << slot;
      }
      token += size;
    }
  }
  {
    const std::shared_lock lock(state.mutex);
    for (size_t index = 0u; index < state.references.size(); ++index) {
      const auto& reference = state.references[index];
      if (reference.bytes.size() == bytes && reference.fingerprint == identity.fingerprint
          && std::memcmp(reference.bytes.data(), code, bytes) == 0) {
        identity.reference = static_cast<uint32_t>(index + 1u);
        break;
      }
    }
  }
  shader->SetPrivateData(IDENTITY, sizeof(identity), &identity);
}

// The returned record is owned by the session lock, never borrowed after it.
inline std::shared_ptr<Recording> Current(Session* session, ID3D11DeviceContext* context) {
  const auto found = std::ranges::find_if(session->recordings, [context](const auto& record) {
    return record->context.Get() == context && !record->closed;
  });
  if (found != session->recordings.end()) return *found;
  auto record = std::make_shared<Recording>();
  record->context = context;
  record->serial = session->recordings.size() + 1u;
  record->start_known = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
  if (!record->start_known) {
    for (const auto& previous : std::views::reverse(session->recordings)) {
      if (previous->context.Get() != context) continue;
      record->start_known = previous->closed;
      break;
    }
  }
  session->recordings.push_back(record);
  return record;
}

inline Json UpgradeState(Session* session, uint64_t handle, bool view) {
  Json result = {{"registry_available", session->registry != nullptr}, {"tracked", false}, {"handle", handle}};
  if (session->registry == nullptr || handle == 0u) return result;
  uint64_t owner = handle;
  if (view) {
    session->registry->resource_view_infos.if_contains(handle, [&](const auto& entry) {
      const auto& info = entry.second;
      owner = info.original_resource.handle;
      result.update({{"tracked", true}, {"destroyed", info.destroyed}, {"is_clone", info.is_clone}, {"upgraded", info.upgraded}, {"clone_enabled", info.clone_enabled}, {"clone_can_deactivate", info.clone_can_deactivate}, {"original_resource", owner}, {"clone_resource", info.clone_resource.handle}, {"clone_view", info.clone.handle}, {"fallback_view", info.fallback.handle}, {"clone_target", reinterpret_cast<uintptr_t>(info.clone_target)}, {"upgrade_target", reinterpret_cast<uintptr_t>(info.upgrade_target)}, {"original_view_format", static_cast<uint32_t>(info.desc.format)}, {"clone_view_format", static_cast<uint32_t>(info.clone_desc.format)}, {"fallback_view_format", static_cast<uint32_t>(info.fallback_desc.format)}});
    });
  }
  Json allocation = {{"tracked", false}, {"handle", owner}};
  if (owner != 0u) {
    session->registry->resource_infos.if_contains(owner, [&](const auto& entry) {
      const auto& info = entry.second;
      allocation.update({{"tracked", true}, {"destroyed", info.destroyed}, {"is_clone", info.is_clone}, {"upgraded", info.upgraded}, {"clone_enabled", info.clone_enabled}, {"clone_can_deactivate", info.clone_can_deactivate}, {"clone_resource", info.clone.handle}, {"fallback_resource", info.fallback.handle}, {"proxy_resource", info.proxy_resource.handle}, {"resource_tag", info.resource_tag}, {"clone_target", reinterpret_cast<uintptr_t>(info.clone_target)}, {"upgrade_target", reinterpret_cast<uintptr_t>(info.upgrade_target)}});
    });
  }
  result["allocation"] = std::move(allocation);
  result["observation_note"] = "CPU registry state at recording, not GPU execution or pixel validity; target pointers are opaque identities";
  return result;
}

inline uint64_t Resource(Session* session, ID3D11Resource* resource) {
  if (resource == nullptr) return 0u;
  uint64_t identity = 0u;
  UINT bytes = sizeof(identity);
  if (FAILED(resource->GetPrivateData(RESOURCE_ID, &bytes, &identity)) || bytes != sizeof(identity)) {
    identity = next_resource.fetch_add(1u, std::memory_order_relaxed);
    if (FAILED(resource->SetPrivateData(RESOURCE_ID, sizeof(identity), &identity))) return 0u;
  }
  const auto key = std::to_string(identity);
  if (session->resources.contains(key)) return identity;
  Json description = {{"pointer", reinterpret_cast<uintptr_t>(resource)}, {"upgrade_at_first_observation", UpgradeState(session, reinterpret_cast<uintptr_t>(resource), false)}};
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11Buffer> buffer;
  if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) {
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    description.update({{"kind", "texture2d"}, {"width", desc.Width}, {"height", desc.Height}, {"format", desc.Format}, {"mips", desc.MipLevels}, {"array_size", desc.ArraySize}, {"samples", desc.SampleDesc.Count}, {"bind", desc.BindFlags}, {"usage", desc.Usage}});
  } else if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&buffer)))) {
    D3D11_BUFFER_DESC desc = {};
    buffer->GetDesc(&desc);
    description.update({{"kind", "buffer"}, {"bytes", desc.ByteWidth}, {"bind", desc.BindFlags}, {"usage", desc.Usage}, {"stride", desc.StructureByteStride}});
  } else {
    description["kind"] = "unsupported";
  }
  session->resources[key] = std::move(description);
  return identity;
}

inline Json View(Session* session, ID3D11View* view) {
  if (view == nullptr) return nullptr;
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  Json result = {{"view", reinterpret_cast<uintptr_t>(view)}, {"resource", Resource(session, resource.Get())}, {"upgrade", UpgradeState(session, reinterpret_cast<uintptr_t>(view), true)}, {"allocation_upgrade", UpgradeState(session, reinterpret_cast<uintptr_t>(resource.Get()), false)}};
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11RenderTargetView> rtv;
  ComPtr<ID3D11DepthStencilView> dsv;
  ComPtr<ID3D11UnorderedAccessView> uav;
  if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&srv)))) {
    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {};
    srv->GetDesc(&desc);
    result.update({{"format", desc.Format}, {"dimension", desc.ViewDimension}, {"type", "srv"}});
    if (desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
      result.update({{"mip", desc.Texture2D.MostDetailedMip}, {"mip_count", desc.Texture2D.MipLevels}, {"slice", 0u}});
    } else if (desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) {
      result.update({{"mip", desc.Texture2DArray.MostDetailedMip}, {"mip_count", desc.Texture2DArray.MipLevels}, {"slice", desc.Texture2DArray.FirstArraySlice}, {"slice_count", desc.Texture2DArray.ArraySize}});
    } else if (desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX) {
      result.update({{"first_element", desc.BufferEx.FirstElement}, {"elements", desc.BufferEx.NumElements}, {"flags", desc.BufferEx.Flags}});
    } else if (desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFER) {
      result.update({{"first_element", desc.Buffer.FirstElement}, {"elements", desc.Buffer.NumElements}});
    }
  } else if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&rtv)))) {
    D3D11_RENDER_TARGET_VIEW_DESC desc = {};
    rtv->GetDesc(&desc);
    result.update({{"format", desc.Format}, {"dimension", desc.ViewDimension}, {"type", "rtv"}});
    if (desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) {
      result.update({{"mip", desc.Texture2D.MipSlice}, {"slice", 0u}});
    }
  } else if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&dsv)))) {
    D3D11_DEPTH_STENCIL_VIEW_DESC desc = {};
    dsv->GetDesc(&desc);
    result.update({{"format", desc.Format}, {"dimension", desc.ViewDimension}, {"flags", desc.Flags}, {"type", "dsv"}});
    if (desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D) {
      result.update({{"mip", desc.Texture2D.MipSlice}, {"slice", 0u}});
    }
  } else if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&uav)))) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {};
    uav->GetDesc(&desc);
    result.update({{"format", desc.Format}, {"dimension", desc.ViewDimension}, {"type", "uav"}});
    if (desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D) {
      result.update({{"mip", desc.Texture2D.MipSlice}, {"slice", 0u}});
    } else if (desc.ViewDimension == D3D11_UAV_DIMENSION_BUFFER) {
      result.update({{"first_element", desc.Buffer.FirstElement}, {"elements", desc.Buffer.NumElements}, {"flags", desc.Buffer.Flags}});
    }
  }
  return result;
}

// Draw-inventory binding: the view actually bound and, when RenoDX redirected
// the game's view to a float clone, the game's own view format and allocation.
inline Json InventoryView(Session* session, ID3D11View* view, std::string role) {
  const auto metadata = View(session, view);
  // The view pointer tells which engine entry (plain or _SRGB) a binding came through.
  Json result = {{"role", std::move(role)}, {"resource", metadata.at("resource")}, {"view", metadata.at("view")}, {"format", metadata.value("format", 0u)}, {"dimension", metadata.value("dimension", 0u)}};
  for (const char* key : {"mip", "mip_count", "slice", "slice_count", "flags", "first_element", "elements"}) {
    if (metadata.contains(key)) result[key] = metadata.at(key);
  }
  const auto& upgrade = metadata.at("upgrade");
  if (upgrade.value("upgraded", false)) result["upgraded_in_place"] = true;
  // A destroyed clone view keeps its registry record; D3D can reuse the pointer for an unrelated view.
  if (!upgrade.value("is_clone", false) || upgrade.value("destroyed", true)) return result;
  result["native_format"] = upgrade.value("fallback_view_format", 0u);
  // The game bound the original view, so its allocation is alive during this call.
  const auto& allocation = upgrade.at("allocation");
  if (allocation.value("tracked", false) && !allocation.value("destroyed", true)) {
    result["native_resource"] = Resource(session, reinterpret_cast<ID3D11Resource*>(upgrade.value("original_resource", uint64_t{0})));  // NOLINT(performance-no-int-to-ptr)
  }
  return result;
}

inline void Append(Session* session, const std::shared_ptr<Recording>& recording, Json event) {
  if (session->events >= MAX_EVENTS) {
    ++session->dropped_events;
    return;
  }
  const auto shader = event.value("shader", Json::object());
  const bool selected_shader = shader.contains("reference")
                               && std::ranges::find(session->snapshot_shaders, shader.at("reference").get<std::string>()) != session->snapshot_shaders.end();
  if (selected_shader || mgsv_probe::native_ownership::current.load(std::memory_order_relaxed) != nullptr) {
    const auto scope = mgsv::engine::views::GetScope();
    event["native_owner"] = mgsv_probe::ownership::DescribeOwner(scope.owner);
    event["native_node"] = scope.node;
    // The engine plugin recording this work on the build thread; jobs take theirs from the branch.
    if (const auto path = mgsv_probe::plugin_scope::CurrentPath(); !path.empty()) event["plugin"] = path;
  }
  event.update({{"sequence", ++session->sequence}, {"recorded_frame", session->frame}, {"thread", GetCurrentThreadId()}, {"context", reinterpret_cast<uintptr_t>(recording->context.Get())}});
  if (recording->context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    session->timeline.push_back({{"kind", "immediate"}, {"sequence", session->sequence}, {"frame", session->frame}, {"recording", recording->serial}, {"event", recording->events.size()}});
  }
  recording->events.push_back(std::move(event));
  ++session->events;
}

inline void Freeze(Session* session, ID3D11DeviceContext* immediate, const std::vector<Snapshot>& snapshots,
                   size_t first, uint64_t recording, uint64_t execution) {
  ComPtr<ID3D11Device> device;
  immediate->GetDevice(&device);
  for (size_t index = first; index < snapshots.size(); ++index) {
    if (session->patches && session->frozen.size() >= 32768u) {
      session->omitted["freeze_snapshot_limit"] = session->omitted.value("freeze_snapshot_limit", 0u) + 1u;
      break;
    }
    const auto& source = snapshots[index];
    const uint64_t bytes = static_cast<uint64_t>(source.row_bytes) * source.rows;
    const uint64_t available = (session->budget / session->frames) * (session->frame + 1u);
    if (session->bytes + bytes > available) {
      session->omitted["freeze_budget"] = session->omitted.value("freeze_budget", 0u) + 1u;
      continue;
    }
    Snapshot frozen = {.metadata = source.metadata, .row_bytes = source.row_bytes, .rows = source.rows};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11Buffer> buffer;
    if (SUCCEEDED(source.image.As(&texture))) {
      D3D11_TEXTURE2D_DESC desc = {};
      texture->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) throw std::runtime_error("stability staging texture failed");
      staging.As(&frozen.image);
    } else {
      source.image.As(&buffer);
      D3D11_BUFFER_DESC desc = {};
      buffer->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) throw std::runtime_error("stability staging buffer failed");
      staging.As(&frozen.image);
    }
    internal_copy = true;
    immediate->CopyResource(frozen.image.Get(), source.image.Get());
    internal_copy = false;
    frozen.metadata.update({{"frame", session->frame}, {"recording", recording}, {"execution", execution}, {"file", std::to_string(session->frozen.size()) + ".bin"}});
    session->bytes += bytes;
    session->frozen.push_back(std::move(frozen));
  }
}

inline void Copy(Session* session, const std::shared_ptr<Recording>& recording, ID3D11Resource* resource,
                 Json metadata, size_t event, const std::string& role) {
  if (!session->pixels || resource == nullptr) return;
  // Reserve both the recorded copy and at least its first execution's freeze.
  size_t snapshot_limit = 96u;
  if (session->patches) {
    snapshot_limit = (session->patch_region.empty() ? 256u : 8192u);
  }
  if (recording->snapshots.size() >= snapshot_limit
      || session->frozen.size() >= (session->patches ? 32768u : 512u)) {
    session->omitted["snapshot_limit"] = session->omitted.value("snapshot_limit", 0u) + 1u;
    return;
  }
  Snapshot snapshot;
  ComPtr<ID3D11Device> device;
  resource->GetDevice(&device);
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11Buffer> buffer;
  UINT subresource = 0u;
  std::vector<D3D11_BOX> boxes;
  D3D11_BOX buffer_region = {};
  bool partial_buffer = false;
  const uint64_t available = (session->budget / session->frames) * (session->frame + 1u);
  if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) {
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    if (session->patches && (desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0u) {
      // D3D11 requires whole-subresource copies for depth/stencil. Keep its
      // binding metadata rather than issuing an invalid partial diagnostic copy.
      session->omitted["patch_depth_stencil"] = session->omitted.value("patch_depth_stencil", 0u) + 1u;
      return;
    }
    if (desc.SampleDesc.Count != 1u || !metadata.contains("mip") || !metadata.contains("slice")) {
      session->omitted["unsupported_view_or_msaa"] = session->omitted.value("unsupported_view_or_msaa", 0u) + 1u;
      return;
    }
    const UINT mip = metadata.at("mip");
    const UINT slice = metadata.at("slice");
    if (mip >= desc.MipLevels || slice >= desc.ArraySize) return;
    subresource = D3D11CalcSubresource(mip, slice, desc.MipLevels);
    desc.Width = std::max(1u, desc.Width >> mip);
    desc.Height = std::max(1u, desc.Height >> mip);
    // ReShade's format values are DXGI's. Block-compressed formats have no
    // per-pixel stride (a row of four pixels is one block) and are skipped.
    const auto format = static_cast<reshade::api::format>(desc.Format);
    const UINT stride = reshade::api::format_row_pitch(format, 1u);
    if (stride == 0u || reshade::api::format_row_pitch(format, 4u) != 4u * stride) {
      session->omitted["unsupported_storage"] = session->omitted.value("unsupported_storage", 0u) + 1u;
      auto& by_format = session->omitted["unsupported_storage_formats"];
      const auto key = std::to_string(desc.Format);
      by_format[key] = by_format.value(key, 0u) + 1u;
      return;
    }
    metadata.update({{"source_width", desc.Width}, {"source_height", desc.Height}});
    if (session->patches) {
      // Copy native pixels, never resample. A requested region covers every
      // selected draw; the default keeps the original six background patches.
      if (session->patch_region.empty()) {
        const UINT width = std::min(desc.Width, std::max(1u, (desc.Width + 119u) / 120u));
        const UINT height = std::min(desc.Height, std::max(1u, ((desc.Height * 2u) + 134u) / 135u));
        constexpr std::array<std::array<float, 2>, 6> positions = {{{0.06f, 0.30f}, {0.18f, 0.30f}, {0.06f, 0.50f}, {0.18f, 0.50f}, {0.06f, 0.65f}, {0.18f, 0.65f}}};
        for (const auto& position : positions) {
          const UINT left = std::min(static_cast<UINT>(position[0] * static_cast<float>(desc.Width)), desc.Width - width);
          const UINT top = std::min(static_cast<UINT>(position[1] * static_cast<float>(desc.Height)), desc.Height - height);
          boxes.push_back({.left = left, .top = top, .front = 0u, .right = left + width, .bottom = top + height, .back = 1u});
        }
      } else {
        const auto& region = session->patch_region;
        const UINT left = std::min(static_cast<UINT>(region[0] * static_cast<float>(desc.Width)), desc.Width - 1u);
        const UINT top = std::min(static_cast<UINT>(region[1] * static_cast<float>(desc.Height)), desc.Height - 1u);
        const UINT right = std::clamp(static_cast<UINT>(std::ceil(region[2] * static_cast<float>(desc.Width))), left + 1u, desc.Width);
        const UINT bottom = std::clamp(static_cast<UINT>(std::ceil(region[3] * static_cast<float>(desc.Height))), top + 1u, desc.Height);
        boxes.push_back({.left = left, .top = top, .front = 0u, .right = right, .bottom = bottom, .back = 1u});
      }
      metadata["patch_boxes"] = Json::array();
      for (const auto& box : boxes) {
        metadata["patch_boxes"].push_back({box.left, box.top, box.right, box.bottom});
      }
      desc.Width = boxes[0].right - boxes[0].left;
      desc.Height = (boxes[0].bottom - boxes[0].top) * static_cast<UINT>(boxes.size());
      metadata["patch_height"] = boxes[0].bottom - boxes[0].top;
    }
    snapshot.row_bytes = desc.Width * stride;
    snapshot.rows = desc.Height;
    const uint64_t bytes = static_cast<uint64_t>(snapshot.row_bytes) * snapshot.rows;
    if (session->bytes + (2u * bytes) > available) {
      session->omitted["record_budget"] = session->omitted.value("record_budget", 0u) + 1u;
      return;
    }
    metadata.update({{"kind", "texture"}, {"width", desc.Width}, {"height", desc.Height}, {"storage_format", desc.Format}, {"subresource", subresource}, {"scope", "only the specified mip and array slice"}});
    desc.MipLevels = desc.ArraySize = 1u;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = desc.CPUAccessFlags = desc.MiscFlags = 0u;
    ComPtr<ID3D11Texture2D> created;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &created))) throw std::runtime_error("stability private texture failed");
    created.As(&snapshot.image);
  } else if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&buffer)))) {
    D3D11_BUFFER_DESC desc = {};
    buffer->GetDesc(&desc);
    if (session->patches && role.starts_with("ia_")) {
      const UINT offset = metadata.value("capture_offset", 0u);
      if (offset >= desc.ByteWidth) {
        session->omitted["geometry_range"] = session->omitted.value("geometry_range", 0u) + 1u;
        return;
      }
      const UINT bytes = std::min(desc.ByteWidth - offset, 4096u);
      buffer_region = {.left = offset, .top = 0u, .front = 0u, .right = offset + bytes, .bottom = 1u, .back = 1u};
      metadata.update({{"source_byte_width", desc.ByteWidth}, {"capture_offset", offset}, {"scope", "at most 4096 bytes from the recorded input binding/draw offset, not the whole geometry allocation"}});
      desc.ByteWidth = bytes;
      partial_buffer = true;
    } else if (desc.ByteWidth > 65536u && metadata.contains("first_element") && metadata.contains("elements")) {
      // A view into a large buffer: copy only the elements it exposes.
      const UINT format = metadata.value("format", 0u);
      const UINT stride = ((metadata.value("flags", 0u) & D3D11_BUFFEREX_SRV_FLAG_RAW) != 0u || format == DXGI_FORMAT_R32_TYPELESS
                           ? 4u
                           : (format == DXGI_FORMAT_R32G32B32A32_FLOAT || format == DXGI_FORMAT_R32G32B32A32_UINT ? 16u : 0u));
      const uint64_t first = static_cast<uint64_t>(metadata.at("first_element").get<UINT>()) * stride;
      const uint64_t bytes = static_cast<uint64_t>(metadata.at("elements").get<UINT>()) * stride;
      if (stride != 0u && bytes != 0u && first + bytes <= desc.ByteWidth) {
        buffer_region = {.left = static_cast<UINT>(first), .top = 0u, .front = 0u, .right = static_cast<UINT>(first + bytes), .bottom = 1u, .back = 1u};
        metadata.update({{"source_byte_width", desc.ByteWidth}, {"capture_offset", first}, {"scope", "only the bound view's elements"}});
        desc.ByteWidth = static_cast<UINT>(bytes);
        partial_buffer = true;
      }
    }
    // A bound view's range can be larger than a whole small buffer.
    if (desc.ByteWidth > (partial_buffer ? 1048576u : 65536u) || session->bytes + (2ull * desc.ByteWidth) > available) {
      session->omitted["large_buffer_or_budget"] = session->omitted.value("large_buffer_or_budget", 0u) + 1u;
      return;
    }
    snapshot.row_bytes = desc.ByteWidth;
    snapshot.rows = 1u;
    metadata.update({{"kind", "buffer"}, {"byte_width", desc.ByteWidth}});
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = desc.CPUAccessFlags = desc.MiscFlags = desc.StructureByteStride = 0u;
    ComPtr<ID3D11Buffer> created;
    if (FAILED(device->CreateBuffer(&desc, nullptr, &created))) throw std::runtime_error("stability private buffer failed");
    created.As(&snapshot.image);
  } else {
    return;
  }
  metadata.update({{"event", event}, {"role", role}, {"source", Resource(session, resource)}, {"row_bytes", snapshot.row_bytes}});
  snapshot.metadata = std::move(metadata);
  internal_copy = true;
  if (session->patches && texture != nullptr) {
    const UINT height = boxes[0].bottom - boxes[0].top;
    for (size_t index = 0u; index < boxes.size(); ++index) {
      recording->context->CopySubresourceRegion(snapshot.image.Get(), 0u, 0u, static_cast<UINT>(index) * height, 0u, resource, subresource, &boxes[index]);
    }
  } else {
    recording->context->CopySubresourceRegion(snapshot.image.Get(), 0u, 0u, 0u, 0u, resource, subresource,
                                              (partial_buffer ? &buffer_region : nullptr));
  }
  internal_copy = false;
  session->bytes += static_cast<uint64_t>(snapshot.row_bytes) * snapshot.rows;
  recording->snapshots.push_back(std::move(snapshot));
}

struct WorkScope {
  std::shared_ptr<Session> session;
  std::shared_ptr<Recording> recording;
  std::vector<ComPtr<ID3D11View>> outputs;
  size_t event = 0u;
  size_t first_snapshot = 0u;
  bool capture_pixels = false;
  ID3D11DeviceContext* timed_context = nullptr;
  ComPtr<ID3D11Query> timed_end;

  WorkScope(ID3D11DeviceContext* context, const char* operation, std::array<int64_t, 5> arguments = {}, bool compute = false) {
    try {
      if (!active.load(std::memory_order_acquire) || internal_copy) return;
      {
        const std::shared_lock lock(state.mutex);
        session = state.session;
      }
      if (session == nullptr) return;
      const std::unique_lock lock(session->mutex);
      if (!session->collecting || session->events >= MAX_EVENTS) {
        ++session->dropped_events;
        return;
      }
      ComPtr<ID3D11Device> device;
      ComPtr<ID3D11Device> selected;
      context->GetDevice(&device);
      session->immediate->GetDevice(&selected);
      if (device != selected) {
        return;
      }
      ComPtr<ID3D11ComputeShader> cs;
      ComPtr<ID3D11PixelShader> ps;
      ComPtr<ID3D11VertexShader> vs;
      if (compute) {
        context->CSGetShader(&cs, nullptr, nullptr);
      } else {
        context->PSGetShader(&ps, nullptr, nullptr);
        context->VSGetShader(&vs, nullptr, nullptr);
      }
      const auto read_identity = [](ID3D11DeviceChild* shader, Identity* identity) {
        UINT bytes = sizeof(*identity);
        return shader != nullptr && SUCCEEDED(shader->GetPrivateData(IDENTITY, &bytes, identity)) && bytes == sizeof(*identity);
      };
      const auto describe_shader = [&read_identity](ID3D11DeviceChild* shader) -> Json {
        Identity identity;
        if (!read_identity(shader, &identity)) {
          return {{"observed", false}, {"pointer", reinterpret_cast<uintptr_t>(shader)}};
        }
        std::string name;
        Json aliases = Json::array();
        {
          const std::shared_lock lock(state.mutex);
          if (identity.reference != 0u && identity.reference <= state.references.size()) {
            name = state.references[identity.reference - 1u].name;
            aliases = state.references[identity.reference - 1u].aliases;
          }
        }
        const bool reference_match = !name.empty();
        if (!reference_match) {
          std::array<char, 11> text = {};
          snprintf(text.data(), text.size(), "0x%08X", identity.crc);
          name = text.data();
        }
        return {{"observed", true}, {"pointer", reinterpret_cast<uintptr_t>(shader)}, {"crc32", identity.crc}, {"fnv1a64", std::to_string(identity.fingerprint)}, {"reference", name}, {"reference_match", reference_match}, {"reference_aliases", aliases}, {"output_signature_known", identity.output_signature_known}, {"color_target_mask", identity.color_target_mask}, {"resources_known", identity.resources_known}};
      };
      Json shader = describe_shader(compute ? static_cast<ID3D11DeviceChild*>(cs.Get()) : static_cast<ID3D11DeviceChild*>(ps.Get()));
      const auto name = shader.value("reference", std::string());
      const auto crc = shader.value("crc32", 0u);
      // Snapshot only meaningful boundaries. All work still gets identity/targets.
      constexpr std::array anchors = {
          0xBDE1F4CDu,
          0x6E29F0ABu,
          0x2EA8F13Fu,
          0x59B44963u,
          0x410AE8C5u,
          0xC973024Du,
          0xD6714838u,
          0xA621C684u,
          0xBC4665A3u,
          0xB301C16Du,
          0xDC3A84C3u,
          0x72C1D157u,
          0xFE1DC3F8u,
          0xE04D1471u,
          0xC0C26E46u,
          0x1FF96E86u,
          0xA13321B6u,
          0x2C230875u,
          0xC3538951u,
          0x58C10658u,
          0x9815404Fu,
          0x93A0C8D8u,
          0x83272BCBu,
          0xB2601810u,
          0x6DAF0C4Au,
          0xEF836D9Du,
      };
      const bool named_anchor = std::ranges::any_of(anchors, [&name](uint32_t hash) {
        std::array<char, 11> text = {};
        snprintf(text.data(), text.size(), "0x%08X", hash);
        return name == text.data();
      });
      bool explicitly_selected = std::ranges::find(session->snapshot_shaders, name) != session->snapshot_shaders.end();
      for (const auto& alias : shader.value("reference_aliases", Json::array())) {
        explicitly_selected = explicitly_selected || std::ranges::find(session->snapshot_shaders, alias.get<std::string>()) != session->snapshot_shaders.end();
      }
      if (session->patches && !explicitly_selected) {
        ++session->unexpanded_draws;
        return;
      }
      std::array<ComPtr<ID3D11RenderTargetView>, 8> native_targets;
      std::array<ComPtr<ID3D11UnorderedAccessView>, 8> native_uavs;
      ComPtr<ID3D11DepthStencilView> native_depth;
      uint32_t target_mask = 0u;
      uint32_t uav_mask = 0u;
      if (!compute) {
        std::array<ID3D11RenderTargetView*, 8> targets = {};
        std::array<ID3D11UnorderedAccessView*, 8> uavs = {};
        context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), &native_depth);
        context->OMGetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, static_cast<UINT>(uavs.size()), uavs.data());
        for (UINT slot = 0u; slot < targets.size(); ++slot) {
          native_targets[slot].Attach(targets[slot]);
          native_uavs[slot].Attach(uavs[slot]);
          if (targets[slot] != nullptr) {
            target_mask |= 1u << slot;
          }
          if (uavs[slot] != nullptr) {
            uav_mask |= 1u << slot;
          }
        }
      }
      if (session->draw_inventory) {
        Json record = {{"operation", operation}, {"arguments", arguments}, {"shader", shader}, {"vertex_shader", describe_shader(vs.Get())}, {"outputs", Json::array()}, {"inputs", Json::array()}};
        for (UINT slot = 0u; slot < native_targets.size(); ++slot) {
          if (native_targets[slot] != nullptr) record["outputs"].push_back(InventoryView(session.get(), native_targets[slot].Get(), "rt" + std::to_string(slot)));
          if (native_uavs[slot] != nullptr) record["outputs"].push_back(InventoryView(session.get(), native_uavs[slot].Get(), "ps_u" + std::to_string(slot)));
        }
        if (native_depth != nullptr) {
          auto depth = InventoryView(session.get(), native_depth.Get(), "depth");
          record["depth"] = depth.at("resource");
          record["depth_view"] = std::move(depth);
        }
        // Only registers the bytecode declares; a shader without reflection keeps every bound view.
        const auto add_inputs = [&](std::span<ID3D11ShaderResourceView*> views, ID3D11DeviceChild* stage_shader, const std::string& stage) {
          Identity identity;
          const bool known = read_identity(stage_shader, &identity) && identity.resources_known;
          for (UINT slot = 0u; slot < views.size(); ++slot) {
            ComPtr<ID3D11ShaderResourceView> view;
            view.Attach(views[slot]);
            if (view == nullptr || (known && ((identity.texture_slots[slot / 64u] >> (slot % 64u)) & 1u) == 0u)) continue;
            record["inputs"].push_back(InventoryView(session.get(), view.Get(), stage + "_t" + std::to_string(slot)));
          }
        };
        std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views = {};
        if (compute) {
          context->CSGetShaderResources(0u, static_cast<UINT>(views.size()), views.data());
          add_inputs(views, cs.Get(), "cs");
          Identity identity;
          const bool known = read_identity(cs.Get(), &identity) && identity.resources_known;
          for (UINT slot = 0u; slot < D3D11_PS_CS_UAV_REGISTER_COUNT; ++slot) {
            if (known && ((identity.uav_slots >> slot) & 1u) == 0u) continue;
            ComPtr<ID3D11UnorderedAccessView> view;
            context->CSGetUnorderedAccessViews(slot, 1u, &view);
            if (view != nullptr) record["outputs"].push_back(InventoryView(session.get(), view.Get(), "cs_u" + std::to_string(slot)));
          }
        } else {
          context->PSGetShaderResources(0u, static_cast<UINT>(views.size()), views.data());
          add_inputs(views, ps.Get(), "ps");
          views = {};
          context->VSGetShaderResources(0u, static_cast<UINT>(views.size()), views.data());
          add_inputs(views, vs.Get(), "vs");
        }
        std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
        UINT count = static_cast<UINT>(viewports.size());
        context->RSGetViewports(&count, viewports.data());
        record["viewports"] = Json::array();
        for (UINT index = 0u; index < count; ++index) {
          const auto& viewport = viewports[index];
          record["viewports"].push_back({viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height});
        }
        auto timed = Current(session.get(), context);
        const size_t before = timed->events.size();
        Append(session.get(), timed, std::move(record));
        // Append drops events past the cap; time only an event that was kept.
        if (timed->events.size() == before + 1u) {
          if (auto timestamp = BeginTimestamp(session.get(), context); timestamp.start != nullptr) {
            timed_context = context;
            timed_end = timestamp.end;
            timestamp.recording = std::move(timed);
            timestamp.index = before;
            session->timestamps.push_back(std::move(timestamp));
          }
        }
        return;
      }
      const uint32_t missing_targets = shader.value("color_target_mask", 0u) & ~target_mask;
      const bool detailed = explicitly_selected || compute || named_anchor || std::ranges::find(anchors, crc) != anchors.end()
                            || name.find("Rain") != std::string::npos || name.find("rain") != std::string::npos
                            || target_mask == 0u || missing_targets != 0u;
      const auto shader_key = std::to_string(crc);
      session->shader_counts[shader_key] = session->shader_counts.value(shader_key, uint64_t{0}) + 1u;
      if (!detailed) {
        ++session->unexpanded_draws;
        return;
      }
      const bool boundary = !compute || name == "prepare_reconstruction" || name.starts_with("post_");
      capture_pixels = detailed && boundary && session->pixels && (compute || named_anchor || std::ranges::find(anchors, crc) != anchors.end());
      if (!session->snapshot_shaders.empty()) {
        capture_pixels = session->pixels && std::ranges::find(session->snapshot_shaders, name) != session->snapshot_shaders.end();
        if (!capture_pixels && session->pixels) {
          for (const auto& alias : shader.value("reference_aliases", Json::array())) {
            if (std::ranges::find(session->snapshot_shaders, alias.get<std::string>()) != session->snapshot_shaders.end()) {
              capture_pixels = true;
              break;
            }
          }
        }
      }
      // Full-image mode copies only the first instance in each recording.
      // Small patches retain each selected draw, including distinct floor batches.
      recording = Current(session.get(), context);
      for (const auto& previous : recording->events) {
        if (session->patches) break;
        if (previous.value("snapshot_shader", uint64_t{0}) == shader.value("pointer", uint64_t{0})) {
          capture_pixels = false;
          break;
        }
      }
      event = recording->events.size();
      first_snapshot = recording->snapshots.size();
      Json record = {{"operation", operation}, {"arguments", arguments}, {"shader", shader}, {"vertex_shader", describe_shader(vs.Get())}, {"bindings", Json::array()}, {"outputs", Json::array()}, {"binding_note", "Bound views are not proof of shader reads"}};
      if (session->patches) {
        ComPtr<ID3D11Predicate> predicate;
        BOOL value = FALSE;
        context->GetPredication(&predicate, &value);
        record["predication"] = {{"query", reinterpret_cast<uintptr_t>(predicate.Get())}, {"value", value != FALSE}};
        if (!compute) {
          std::array<ID3D11Buffer*, 8> buffers = {};
          std::array<UINT, 8> strides = {};
          std::array<UINT, 8> offsets = {};
          context->IAGetVertexBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data(), strides.data(), offsets.data());
          record["vertex_buffers"] = Json::array();
          for (size_t slot = 0u; slot < buffers.size(); ++slot) {
            ComPtr<ID3D11Buffer> buffer;
            buffer.Attach(buffers[slot]);
            if (buffer == nullptr) continue;
            record["vertex_buffers"].push_back({{"slot", slot}, {"resource", Resource(session.get(), buffer.Get())}, {"stride", strides[slot]}, {"offset", offsets[slot]}});
            if (capture_pixels) {
              uint64_t offset = offsets[slot];
              if (std::strcmp(operation, "Draw") == 0) {
                offset += static_cast<uint64_t>(arguments[1]) * strides[slot];
              }
              if (std::strcmp(operation, "DrawInstanced") == 0) {
                offset += static_cast<uint64_t>(arguments[2]) * strides[slot];
              }
              if (offset <= UINT_MAX) {
                Copy(session.get(), recording, buffer.Get(), {{"stride", strides[slot]}, {"binding_offset", offsets[slot]}, {"capture_offset", offset}}, event, "ia_v" + std::to_string(slot));
              }
            }
          }
          ComPtr<ID3D11Buffer> indices;
          DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
          UINT offset = 0u;
          context->IAGetIndexBuffer(&indices, &format, &offset);
          record["index_buffer"] = {{"resource", Resource(session.get(), indices.Get())}, {"format", format}, {"offset", offset}};
          if (capture_pixels && indices != nullptr
              && (std::strcmp(operation, "DrawIndexed") == 0 || std::strcmp(operation, "DrawIndexedInstanced") == 0)) {
            const UINT index_bytes = (format == DXGI_FORMAT_R16_UINT ? 2u : 4u);
            const auto first = static_cast<uint64_t>(std::strcmp(operation, "DrawIndexed") == 0 ? arguments[1] : arguments[2]);
            const uint64_t capture_offset = offset + (first * index_bytes);
            if (capture_offset <= UINT_MAX) {
              Copy(session.get(), recording, indices.Get(), {{"format", format}, {"binding_offset", offset}, {"capture_offset", capture_offset}}, event, "ia_index");
            }
          }
        }
      }
      if (capture_pixels) {
        record["snapshot_shader"] = shader.value("pointer", uint64_t{0});
      }
      std::vector<std::pair<ComPtr<ID3D11View>, Json>> pending_views;
      const auto add_view = [&](ID3D11View* view, const std::string& role, bool output, bool pixels) {
        if (view == nullptr) return;
        auto metadata = View(session.get(), view);
        if (session->patches) {
          // Compact mode saves native allocation/view facts, not the verbose
          // process registry snapshot for every binding of every invocation.
          metadata.erase("upgrade");
          metadata.erase("allocation_upgrade");
        }
        metadata["role"] = role;
        record[output ? "outputs" : "bindings"].push_back(metadata);
        const bool material_input = role == "ps_t16" || role == "ps_t17" || role == "ps_t18"
                                    || role == "ps_t19" || role == "ps_t20" || role == "ps_t21"
                                    || role == "ps_t22" || role == "ps_t23" || role == "ps_t24"
                                    || role == "ps_t25" || role == "ps_t26" || role == "ps_t27";
        const bool patch_pixels = output || role == "ps_t0" || role == "ps_t1" || role == "ps_t2" || role == "ps_t3"
                                  || material_input || role == "cs_t0" || role == "cs_t1" || role == "cs_t2";
        const std::string snapshot_role = role + (output ? "_before" : "");
        const bool selected_role = session->snapshot_roles.empty() || std::ranges::find(session->snapshot_roles, snapshot_role) != session->snapshot_roles.end();
        if (pixels && capture_pixels && selected_role
            && (!session->patches || patch_pixels || !session->snapshot_roles.empty())) {
          metadata["role"] = role + (output ? "_before" : "");
          pending_views.emplace_back(view, std::move(metadata));
        }
        if (output) {
          outputs.emplace_back(view);
        }
      };
      if (compute) {
        for (UINT slot = 0u; slot < 8u; ++slot) {
          ComPtr<ID3D11UnorderedAccessView> view;
          context->CSGetUnorderedAccessViews(slot, 1u, &view);
          add_view(view.Get(), "cs_u" + std::to_string(slot), true, true);
        }
      } else {
        record["output_merger"] = {{"rtv_mask", target_mask}, {"pixel_uav_mask", uav_mask}, {"depth_bound", native_depth != nullptr}, {"no_color_target", target_mask == 0u}, {"signature_missing_targets", missing_targets}, {"note", "No RTV can be intentional depth/stencil, UAV, stream-output or query work; missing signature targets are candidates, not a diagnosis"}};
        if (target_mask == 0u) {
          std::array<ID3D11Buffer*, 4> buffers = {};
          context->SOGetTargets(static_cast<UINT>(buffers.size()), buffers.data());
          record["stream_output"] = Json::array();
          for (UINT slot = 0u; slot < buffers.size(); ++slot) {
            ComPtr<ID3D11Buffer> buffer;
            buffer.Attach(buffers[slot]);
            if (buffer == nullptr) continue;
            record["stream_output"].push_back({{"slot", slot}, {"resource", Resource(session.get(), buffer.Get())}});
          }
        }
        for (UINT slot = 0u; slot < native_targets.size(); ++slot) {
          add_view(native_targets[slot].Get(), "rt" + std::to_string(slot), true, true);
          add_view(native_uavs[slot].Get(), "ps_u" + std::to_string(slot), true, true);
        }
        add_view(native_depth.Get(), "depth_stencil", true, true);
        std::array<D3D11_VIEWPORT, 16> viewports = {};
        std::array<D3D11_RECT, 16> scissors = {};
        UINT count = static_cast<UINT>(viewports.size());
        context->RSGetViewports(&count, viewports.data());
        record["viewports"] = Json::array();
        for (UINT index = 0u; index < count; ++index) {
          const auto& value = viewports[index];
          record["viewports"].push_back({value.TopLeftX, value.TopLeftY, value.Width, value.Height, value.MinDepth, value.MaxDepth});
        }
        count = static_cast<UINT>(scissors.size());
        context->RSGetScissorRects(&count, scissors.data());
        record["scissors"] = Json::array();
        for (UINT index = 0u; index < count; ++index) {
          record["scissors"].push_back({scissors[index].left, scissors[index].top, scissors[index].right, scissors[index].bottom});
        }
        ComPtr<ID3D11DepthStencilState> depth_state;
        UINT stencil_ref = 0u;
        context->OMGetDepthStencilState(&depth_state, &stencil_ref);
        D3D11_DEPTH_STENCIL_DESC depth_desc = {};
        if (depth_state != nullptr) {
          depth_state->GetDesc(&depth_desc);
        }
        record["depth_state"] = {{"default", depth_state == nullptr}, {"enabled", depth_state == nullptr || depth_desc.DepthEnable != FALSE}, {"write_mask", depth_state == nullptr ? 1u : static_cast<UINT>(depth_desc.DepthWriteMask)}, {"function", depth_state == nullptr ? 2u : static_cast<UINT>(depth_desc.DepthFunc)}, {"stencil", depth_desc.StencilEnable != FALSE}, {"reference", stencil_ref}, {"read_mask", depth_desc.StencilReadMask}, {"write_mask_stencil", depth_desc.StencilWriteMask}};
        ComPtr<ID3D11RasterizerState> raster;
        context->RSGetState(&raster);
        D3D11_RASTERIZER_DESC raster_desc = {};
        if (raster != nullptr) {
          raster->GetDesc(&raster_desc);
        }
        record["scissor_enabled"] = raster_desc.ScissorEnable != FALSE;
        record["raster"] = {{"default", raster == nullptr}, {"cull", raster_desc.CullMode}, {"fill", raster_desc.FillMode}, {"depth_bias", raster_desc.DepthBias}, {"slope_bias", raster_desc.SlopeScaledDepthBias}, {"depth_clip", raster_desc.DepthClipEnable != FALSE}, {"front_ccw", raster_desc.FrontCounterClockwise != FALSE}};
        record["stencil_faces"] = Json::array();
        for (const auto& face : {depth_desc.FrontFace, depth_desc.BackFace}) {
          record["stencil_faces"].push_back({{"fail", face.StencilFailOp}, {"depth_fail", face.StencilDepthFailOp}, {"pass", face.StencilPassOp}, {"function", face.StencilFunc}});
        }
        D3D11_PRIMITIVE_TOPOLOGY topology = {};
        context->IAGetPrimitiveTopology(&topology);
        record["topology"] = topology;
        ComPtr<ID3D11Predicate> predicate;
        BOOL predicate_value = FALSE;
        context->GetPredication(&predicate, &predicate_value);
        record["predication"] = {{"query", reinterpret_cast<uintptr_t>(predicate.Get())}, {"value", predicate_value != FALSE}};
        ComPtr<ID3D11BlendState> blend;
        std::array<float, 4> factor = {};
        UINT mask = 0u;
        context->OMGetBlendState(&blend, factor.data(), &mask);
        D3D11_BLEND_DESC blend_desc = {};
        if (blend != nullptr) {
          blend->GetDesc(&blend_desc);
        }
        record["blend"] = {{"default", blend == nullptr}, {"sample_mask", mask}, {"factor", factor}, {"alpha_to_coverage", blend_desc.AlphaToCoverageEnable != FALSE}, {"targets", Json::array()}};
        for (UINT slot = 0u; slot < 8u; ++slot) {
          const auto& target = blend_desc.RenderTarget[blend_desc.IndependentBlendEnable != FALSE ? slot : 0u];
          record["blend"]["targets"].push_back({{"enabled", target.BlendEnable != FALSE}, {"write_mask", blend == nullptr ? 15u : target.RenderTargetWriteMask}, {"source", target.SrcBlend}, {"destination", target.DestBlend}, {"operation", target.BlendOp}, {"source_alpha", target.SrcBlendAlpha}, {"destination_alpha", target.DestBlendAlpha}, {"operation_alpha", target.BlendOpAlpha}});
        }
      }
      if (detailed) {
        for (UINT stage = 0u; stage < (compute ? 1u : 2u); ++stage) {
          std::string prefix = "cs";
          if (!compute) {
            prefix = (stage == 0u ? "ps" : "vs");
          }
          for (UINT slot = 0u; slot < 32u; ++slot) {
            ComPtr<ID3D11ShaderResourceView> view;
            if (compute) {
              context->CSGetShaderResources(slot, 1u, &view);
            } else if (stage == 0u) {
              context->PSGetShaderResources(slot, 1u, &view);
            } else {
              context->VSGetShaderResources(slot, 1u, &view);
            }
            add_view(view.Get(), prefix + "_t" + std::to_string(slot), false, compute || stage == 0u);
          }
          ComPtr<ID3D11DeviceContext1> context1;
          context->QueryInterface(IID_PPV_ARGS(&context1));
          for (UINT slot = 0u; slot < 14u; ++slot) {
            ComPtr<ID3D11Buffer> buffer;
            UINT first = 0u;
            UINT count = 0u;
            if (context1 != nullptr) {
              if (compute) {
                context1->CSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
              } else if (stage == 0u) {
                context1->PSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
              } else {
                context1->VSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
              }
            } else {
              if (compute) {
                context->CSGetConstantBuffers(slot, 1u, &buffer);
              } else if (stage == 0u) {
                context->PSGetConstantBuffers(slot, 1u, &buffer);
              } else {
                context->VSGetConstantBuffers(slot, 1u, &buffer);
              }
            }
            if (buffer == nullptr) continue;
            Json metadata = {{"resource", Resource(session.get(), buffer.Get())}, {"role", prefix + "_b" + std::to_string(slot)}, {"first_constant", first}, {"constant_count", count}, {"ranged_api", context1 != nullptr}};
            record["bindings"].push_back(metadata);
            const bool requested_buffer = std::ranges::find(session->snapshot_roles, metadata.at("role").get<std::string>()) != session->snapshot_roles.end();
            if (capture_pixels && (!session->patches || slot <= 5u || slot == 13u || requested_buffer)) {
              Copy(session.get(), recording, buffer.Get(), metadata, event, metadata.at("role"));
            }
          }
          record[prefix + "_samplers"] = Json::array();
          for (UINT slot = 0u; slot < 16u; ++slot) {
            if (session->patches) continue;
            ComPtr<ID3D11SamplerState> sampler;
            if (compute) {
              context->CSGetSamplers(slot, 1u, &sampler);
            } else if (stage == 0u) {
              context->PSGetSamplers(slot, 1u, &sampler);
            } else {
              context->VSGetSamplers(slot, 1u, &sampler);
            }
            if (sampler == nullptr) continue;
            D3D11_SAMPLER_DESC desc = {};
            sampler->GetDesc(&desc);
            record[prefix + "_samplers"].push_back({{"slot", slot}, {"filter", desc.Filter}, {"address", {desc.AddressU, desc.AddressV, desc.AddressW}}, {"mip_bias", desc.MipLODBias}, {"min_lod", desc.MinLOD}, {"max_lod", desc.MaxLOD}, {"comparison", desc.ComparisonFunc}, {"anisotropy", desc.MaxAnisotropy}});
          }
        }
      }
      for (const auto& [view, metadata] : pending_views) {
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        Copy(session.get(), recording, resource.Get(), metadata, event, metadata.at("role"));
        if (session->patches && metadata.value("role", std::string()) == "ps_t1" && metadata.contains("mip_count")) {
          // Reflection composition samples a roughness-selected LOD. Saving
          // only mip zero could miss a bad mip while the final ground darkens.
          ComPtr<ID3D11Texture2D> texture;
          if (SUCCEEDED(resource.As(&texture))) {
            D3D11_TEXTURE2D_DESC description = {};
            texture->GetDesc(&description);
            const UINT first = metadata.at("mip");
            const UINT count = std::min(metadata.at("mip_count").get<UINT>(), description.MipLevels - first);
            for (UINT level = 1u; level < std::min(count, 6u); ++level) {
              auto reduced = metadata;
              reduced["mip"] = first + level;
              Copy(session.get(), recording, resource.Get(), std::move(reduced), event, "ps_t1_mip" + std::to_string(level));
            }
          }
        }
      }
      Append(session.get(), recording, std::move(record));
    } catch (const std::exception&) {
      internal_copy = false;
      // Never let diagnostic allocation/JSON failures skip native work.
      active.store(false, std::memory_order_release);
      recording.reset();
    }
  }

  ~WorkScope() {
    if (timed_end != nullptr) timed_context->End(timed_end.Get());
    if (session == nullptr || recording == nullptr || !capture_pixels) return;
    try {
      const std::unique_lock lock(session->mutex);
      if (!session->collecting) return;
      for (const auto& view : outputs) {
        auto metadata = View(session.get(), view.Get());
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        const auto& record = recording->events.at(event);
        std::string role = "output_after";
        for (const auto& output : record.at("outputs")) {
          if (output.at("view") == metadata.at("view")) {
            role = output.at("role").get<std::string>() + "_after";
          }
        }
        if (session->snapshot_roles.empty() || std::ranges::find(session->snapshot_roles, role) != session->snapshot_roles.end()) {
          Copy(session.get(), recording, resource.Get(), std::move(metadata), event, role);
        }
      }
      if (recording->context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        Freeze(session.get(), recording->context.Get(), recording->snapshots, first_snapshot, recording->serial, ++session->executions);
      }
    } catch (const std::exception&) {
      internal_copy = false;
      active.store(false, std::memory_order_release);
    }
  }
  WorkScope(const WorkScope&) = delete;
  WorkScope& operator=(const WorkScope&) = delete;
};

inline void Mutation(ID3D11DeviceContext* context, ID3D11Resource* destination, ID3D11Resource* source,
                     const char* operation, Json details = Json::object()) try {
  if (!active.load(std::memory_order_acquire) || internal_copy) return;
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return;
  const std::unique_lock lock(session->mutex);
  if (!session->collecting) return;
  if (session->patches) return;
  if (session->draw_inventory) {
    // Keep texture clears and copies with the draws so the command tree also
    // shows jobs that initialize or move render targets without a shader.
    const std::string_view kind(operation);
    if (destination == nullptr || (!kind.starts_with("Clear") && !kind.starts_with("Copy"))) return;
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    destination->GetType(&dimension);
    if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) return;
    Append(session.get(), Current(session.get(), context), {{"operation", operation}, {"destination", Resource(session.get(), destination)}, {"source", Resource(session.get(), source)}});
    return;
  }
  if (destination != nullptr && (std::strcmp(operation, "MapBegin") == 0 || std::strcmp(operation, "Unmap") == 0 || std::strcmp(operation, "UpdateSubresource") == 0)) {
    uint64_t identity = 0u;
    UINT bytes = sizeof(identity);
    if (FAILED(destination->GetPrivateData(RESOURCE_ID, &bytes, &identity)) || !session->resources.contains(std::to_string(identity))) {
      session->omitted["untracked_buffer_writes"] = session->omitted.value("untracked_buffer_writes", 0u) + 1u;
      return;
    }
  }
  if (session->events >= MAX_EVENTS) {
    ++session->dropped_events;
    return;
  }
  details.update({{"operation", operation}, {"destination", Resource(session.get(), destination)}, {"source", Resource(session.get(), source)}, {"destination_upgrade", UpgradeState(session.get(), reinterpret_cast<uintptr_t>(destination), false)}, {"source_upgrade", UpgradeState(session.get(), reinterpret_cast<uintptr_t>(source), false)}});
  Append(session.get(), Current(session.get(), context), std::move(details));
} catch (const std::exception&) {
  active.store(false, std::memory_order_release);
}

inline void Finish(ID3D11DeviceContext* context, HRESULT result, ID3D11CommandList* list, BOOL restore) try {
  if (!active.load(std::memory_order_acquire)) return;
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return;
  const std::unique_lock lock(session->mutex);
  if (!session->collecting || session->events >= MAX_EVENTS) {
    ++session->dropped_events;
    return;
  }
  if (session->patches && std::ranges::none_of(session->recordings, [context](const auto& record) {
        return record->context.Get() == context && !record->closed;
      })) return;
  const auto record = Current(session.get(), context);
  Append(session.get(), record, {{"operation", "FinishCommandList"}, {"result", result}, {"restore", restore != FALSE}});
  if (SUCCEEDED(result)) {
    record->closed = true;
    record->finished_list_id = command_lists::Assign(list);
    record->finished_list_address = reinterpret_cast<uintptr_t>(list);
    if (list != nullptr && record->finished_list_id == 0u) {
      session->omitted["command_list_identity"] = session->omitted.value("command_list_identity", 0u) + 1u;
    }
  }
  // A failed finish does not establish a new recording boundary. Keep its
  // observations with the unfinished stream instead of assigning them to a list.
} catch (const std::exception&) {
  active.store(false, std::memory_order_release);
}

// Starts the GPU span of one ExecuteCommandList; Execute ends it after the call.
inline Timestamp BeginExecute(ID3D11DeviceContext* context) {
  if (!active.load(std::memory_order_acquire)) return {};
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return {};
  const std::unique_lock lock(session->mutex);
  if (!session->collecting || session->immediate.Get() != context) return {};
  return BeginTimestamp(session.get(), context);
}

inline void Execute(ID3D11DeviceContext* context, ID3D11CommandList* list, BOOL restore, Timestamp timing = {}) try {
  if (!active.load(std::memory_order_acquire)) return;
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return;
  const std::unique_lock lock(session->mutex);
  if (!session->collecting || session->immediate.Get() != context) return;
  if (session->timeline.size() >= MAX_EVENTS) {
    ++session->dropped_events;
    return;
  }
  const auto list_id = command_lists::Read(list);
  const auto record = std::ranges::find_if(session->recordings, [list_id](const auto& entry) {
    return list_id != 0u && entry->finished_list_id == list_id;
  });
  if (session->patches && record == session->recordings.end()) {
    ++session->unobserved_executions;
    return;
  }
  const uint64_t execution = ++session->executions;
  session->timeline.push_back({{"kind", "execute"}, {"sequence", ++session->sequence}, {"execution", execution}, {"frame", session->frame}, {"list", reinterpret_cast<uintptr_t>(list)}, {"list_id", list_id}, {"restore", restore != FALSE}, {"recording", record == session->recordings.end() ? 0u : (*record)->serial}, {"contents_observed", record != session->recordings.end()}});
  if (timing.start != nullptr) {
    context->End(timing.end.Get());
    session->timestamps.push_back({.index = session->timeline.size() - 1u, .start = std::move(timing.start), .end = std::move(timing.end)});
  }
  if (record != session->recordings.end()) {
    ++(*record)->executions;
    Freeze(session.get(), context, (*record)->snapshots, 0u, (*record)->serial, execution);
  }
} catch (const std::exception&) {
  internal_copy = false;
  active.store(false, std::memory_order_release);
}

// device creates the GPU timing queries now: arming happens at Present, and
// any delay there lets the game's next build start before the ownership
// capture that arms right after the inventory.
inline bool Request(const Json& command, const std::filesystem::path& root, ID3D11Device* device = nullptr) {
  auto session = std::make_shared<Session>();
  session->pixels = command.value("pixels", false);
  session->patches = command.value("patches", false);
  session->draw_inventory = command.value("draw_inventory", false);
  session->lean = command.value("lean", false);
  session->gpu_timing = command.value("gpu_timing", false);
  if (session->gpu_timing && !session->draw_inventory) throw std::runtime_error("GPU timing requires the draw inventory");
  if (session->gpu_timing) {
    const D3D11_QUERY_DESC disjoint = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
    const D3D11_QUERY_DESC timestamp = {.Query = D3D11_QUERY_TIMESTAMP};
    if (device == nullptr || FAILED(device->CreateQuery(&disjoint, &session->timing_disjoint)) || FAILED(device->CreateQuery(&timestamp, &session->timing_start))
        || FAILED(device->CreateQuery(&timestamp, &session->timing_end))) throw std::runtime_error("GPU timing queries failed");
    session->timestamps.reserve(8192u);
  }
  session->frames = command.value("frames", session->pixels ? 4u : 120u);
  const auto mib = command.value("budget_mib", 512u);
  session->label = command.value("label", std::string("unlabeled"));
  session->snapshot_shaders = command.value("snapshot_shaders", std::vector<std::string>());
  session->snapshot_roles = command.value("snapshot_roles", std::vector<std::string>());
  session->patch_region = command.value("patch_region", std::vector<float>());
  session->provenance = command.value("provenance", Json::object());
  if (command.contains("patch_region")) {
    const auto& region = session->patch_region;
    if (!session->patches || region.size() != 4u
        || std::ranges::any_of(region, [](float value) { return !std::isfinite(value) || value < 0.f || value > 1.f; })
        || region[0] >= region[2] || region[1] >= region[3]) {
      throw std::runtime_error("patch region requires stage patches and normalized left, top, right, bottom bounds");
    }
  }
  if (session->draw_inventory && (session->pixels || session->patches || session->frames != 1u)) {
    throw std::runtime_error("draw inventory requires exactly one metadata-only interval");
  }
  if (session->patches && (!session->pixels || session->snapshot_shaders.empty())) {
    throw std::runtime_error("stage patches require pixels and explicit shader selectors");
  }
  if (session->snapshot_shaders.size() > 32u) throw std::runtime_error("select at most 32 snapshot shaders");
  if (session->frames < 1u || session->frames > 600u || mib < 16u || mib > 2048u || session->label.size() > 160u) {
    throw std::runtime_error("stability request requires 1..600 frames, 16..2048 MiB, label <=160 characters");
  }
  session->budget = static_cast<uint64_t>(mib) * 1024u * 1024u;
  session->started = GetTickCount64();
  session->directory = root / ("capture_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(session->started));
  std::array<wchar_t, 160> mapping_name = {};
  renodx::utils::platform::FormatProcessSharedSlotName(mapping_name.data(), mapping_name.size(), L"Mapping", __uuidof(renodx::utils::resource::SharedData));
  session->registry_mapping = std::shared_ptr<void>(OpenFileMappingW(FILE_MAP_READ, FALSE, mapping_name.data()), [](void* handle) {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
  });
  // The inventory reads it only for views that are bound, to report the game's own view format.
  if (!session->patches && session->registry_mapping != nullptr) {
    session->registry_view = std::shared_ptr<void>(MapViewOfFile(session->registry_mapping.get(), FILE_MAP_READ, 0u, 0u, sizeof(void*)), [](void* view) {
      if (view != nullptr) {
        UnmapViewOfFile(view);
      }
    });
    if (session->registry_view != nullptr) {
      auto* control = *static_cast<renodx::utils::cross_addon::internal::ControlBlock<renodx::utils::resource::SharedData>**>(session->registry_view.get());
      if (control != nullptr) {
        session->registry = control->data;
      }
    }
  }
  std::shared_ptr<Session> previous;
  {
    const std::shared_lock lock(state.mutex);
    previous = state.session;
  }
  if (previous != nullptr) {
    const std::shared_lock session_lock(previous->mutex);
    if (!previous->completed) return false;
  }
  const std::unique_lock lock(state.mutex);
  if (state.session != previous) return false;
  for (const auto& reference : state.references) {
    session->references.push_back({{"name", reference.name}, {"bytes", reference.bytes.size()}, {"fnv1a64", std::to_string(reference.fingerprint)}, {"aliases", reference.aliases}});
  }
  state.session = std::move(session);
  return true;
}

inline void Mark(const std::string& label) {
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return;
  const std::unique_lock lock(session->mutex);
  if (!session->collecting) return;
  session->timeline.push_back({{"kind", "marker"}, {"sequence", ++session->sequence}, {"frame", session->frame}, {"label", label.substr(0u, 160u)}});
}

inline void Cancel() {
  active.store(false, std::memory_order_release);
  const std::unique_lock lock(state.mutex);
  state.session.reset();
}

inline void Present(ID3D11DeviceContext* context) try {
  std::shared_ptr<Session> session;
  {
    const std::shared_lock lock(state.mutex);
    session = state.session;
  }
  if (session == nullptr) return;
  const std::unique_lock lock(session->mutex);
  if (session->completed) return;
  if (session->immediate == nullptr) {
    session->immediate = context;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    device.As(&session->debug_queue);
    if (session->debug_queue != nullptr) {
      session->debug_cursor = session->debug_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
      session->debug_discarded = session->debug_queue->GetNumMessagesDiscardedByMessageCountLimit();
    }
    const D3D11_QUERY_DESC query = {.Query = D3D11_QUERY_EVENT};
    if (FAILED(device->CreateQuery(&query, &session->completion))) throw std::runtime_error("stability completion query failed");
    if (session->gpu_timing) {
      context->Begin(session->timing_disjoint.Get());
      context->End(session->timing_start.Get());
    }
    session->collecting = true;
    session->status = "Recording full Present intervals";
    active.store(true, std::memory_order_release);
    return;
  }
  if (session->immediate.Get() != context) return;
  if (session->collecting) {
    session->timeline.push_back({{"kind", "present"}, {"frame", session->frame}, {"sequence", ++session->sequence}, {"tick_ms", GetTickCount64()}});
    if (session->debug_queue != nullptr) {
      const auto count = session->debug_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
      if (count < session->debug_cursor) {
        session->omitted["debug_queue_external_reset"] = session->omitted.value("debug_queue_external_reset", 0u) + 1u;
        session->debug_cursor = 0u;
      }
      const auto discarded = session->debug_queue->GetNumMessagesDiscardedByMessageCountLimit();
      if (discarded > session->debug_discarded) {
        session->omitted["debug_queue_discarded"] = session->omitted.value("debug_queue_discarded", uint64_t{0}) + discarded - session->debug_discarded;
      }
      session->debug_discarded = discarded;
      const auto end = std::min(count, session->debug_cursor + 512u);
      for (auto index = session->debug_cursor; index < end; ++index) {
        SIZE_T bytes = 0u;
        if (session->debug_messages.size() >= 4096u || FAILED(session->debug_queue->GetMessage(index, nullptr, &bytes)) || bytes > 65536u || bytes < sizeof(D3D11_MESSAGE)) {
          session->omitted["debug_message_limit"] = session->omitted.value("debug_message_limit", 0u) + 1u;
          continue;
        }
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
        if (FAILED(session->debug_queue->GetMessage(index, message, &bytes))) continue;
        if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
          session->debug_messages.push_back({{"frame", session->frame}, {"index", index}, {"category", message->Category}, {"severity", message->Severity}, {"id", message->ID}, {"description", std::string(message->pDescription, std::min(message->DescriptionByteLength, size_t{2048}))}});
        }
      }
      if (end < count) {
        session->omitted["debug_message_backlog"] = session->omitted.value("debug_message_backlog", uint64_t{0}) + count - end;
      }
      session->debug_cursor = count;
    }
    for (const auto& record : session->recordings) {
      if (record->context.Get() == context) record->closed = true;
    }
    if (++session->frame < session->frames && active.load(std::memory_order_acquire)) return;
    session->collecting = false;
    session->draining = true;
    active.store(false, std::memory_order_release);
    session->stopped = GetTickCount64();
    session->status = "Waiting without flushing for GPU completion";
    if (session->gpu_timing) {
      context->End(session->timing_end.Get());
      context->End(session->timing_disjoint.Get());
    }
    context->End(session->completion.Get());
    return;
  }
  if (!session->draining) return;
  BOOL complete = FALSE;
  const HRESULT result = context->GetData(session->completion.Get(), &complete, sizeof(complete), D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (result == S_FALSE || (result == S_OK && complete == FALSE)) {
    if (GetTickCount64() - session->stopped < 15000u) return;
    throw std::runtime_error("stability GPU completion timed out; no pixels exported");
  }
  if (FAILED(result)) throw std::runtime_error("stability GPU completion query failed");
  if (!std::filesystem::create_directories(session->directory)) throw std::runtime_error("stability output already exists");
  // GPU spans in milliseconds, from the interval's first timestamp. A list
  // recorded here but executed after the interval has no reading.
  Json gpu_timing = nullptr;
  if (session->gpu_timing) {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock = {};
    UINT64 first = 0u;
    UINT64 last = 0u;
    const bool valid = context->GetData(session->timing_disjoint.Get(), &clock, sizeof(clock), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
                       && clock.Disjoint == FALSE && clock.Frequency != 0u
                       && context->GetData(session->timing_start.Get(), &first, sizeof(first), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
                       && context->GetData(session->timing_end.Get(), &last, sizeof(last), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && last >= first;
    const double scale = valid ? 1000.0 / static_cast<double>(clock.Frequency) : 0.0;
    uint64_t read = 0u;
    for (const auto& timestamp : session->timestamps) {
      UINT64 start = 0u;
      UINT64 end = 0u;
      if (!valid || context->GetData(timestamp.start.Get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
          || context->GetData(timestamp.end.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || end < start || start < first) continue;
      auto& target = timestamp.recording != nullptr ? timestamp.recording->events.at(timestamp.index) : session->timeline.at(timestamp.index);
      target["gpu_start_ms"] = static_cast<double>(start - first) * scale;
      target["gpu_ms"] = static_cast<double>(end - start) * scale;
      ++read;
    }
    gpu_timing = {{"valid", valid}, {"frequency", clock.Frequency}, {"interval_ms", valid ? static_cast<double>(last - first) * scale : 0.0}, {"timestamps", session->timestamps.size()}, {"read", read}, {"query_failures", session->timestamp_failures},
                  {"note", "Spans bracket each draw, dispatch and ExecuteCommandList with timestamps; the GPU can overlap neighbors, so spans need not sum to the interval. D3D12 work and cross-API waits fall between spans."}};
    session->timestamps.clear();
  }
  // The engine's own render target table, joined to the inventory by texture.
  // Parameter dwords: 3 width, 4 height, 5 format code, 6 MSAA, 7 kind,
  // 8 target-view sRGB, 10 shader-view sRGB, 11 comparison, 12 alias, 14 flags.
  Json engine_targets = nullptr;
  if (session->draw_inventory) {
    const auto table = std::make_unique<render_targets::Table>();
    if (render_targets::Read(table.get())) {
      engine_targets = Json::array();
      for (size_t index = 0u; index < table->count; ++index) {
        const auto& entry = table->entries[index];
        const auto& parameter = entry.parameter;
        std::array<char, 15> hash = {};
        snprintf(hash.data(), hash.size(), "0x%012llX", static_cast<unsigned long long>(entry.name & 0xFFFFFFFFFFFFull));
        engine_targets.push_back({{"index", entry.index}, {"state", entry.state}, {"name_hash", hash.data()}, {"target_view", entry.target_view}, {"shader_view", entry.shader_view}, {"resource", Resource(session.get(), entry.texture)}, {"width", parameter[3]}, {"height", parameter[4]}, {"format_code", parameter[5]}, {"msaa", parameter[6]}, {"kind", parameter[7]}, {"target_srgb", parameter[8]}, {"texture_srgb", parameter[10]}, {"comparison", parameter[11]}, {"alias", parameter[12]}, {"flags", parameter[14]}, {"parameter", parameter}});
      }
    } else {
      engine_targets = "unavailable: unverified executable or the table read faulted";
    }
  }
  Json report = {{"version", 1u}, {"process", GetCurrentProcessId()}, {"label", session->label}, {"pixels_requested", session->pixels}, {"gpu_complete", true}, {"frames", session->frame}, {"budget_bytes", session->budget}, {"snapshot_bytes", session->bytes}, {"snapshot_shaders", session->snapshot_shaders}, {"provenance", session->provenance}, {"dropped_events", session->dropped_events}, {"unexpanded_draws", session->unexpanded_draws}, {"shader_counts", session->shader_counts}, {"omitted", session->omitted}, {"references", session->references}, {"resources", session->resources}, {"timeline", session->lean ? Json(nullptr) : session->timeline}, {"engine_render_targets", engine_targets}, {"gpu_timing", gpu_timing}, {"recordings", Json::array()}, {"readbacks", Json::array()}, {"limitations", "Native API observation, not host decision telemetry. Unknown cached lists remain unknown. A recording can start mid-list. Frame numbers are Present intervals, not scene/camera/history IDs. Bound resources need not be read. Inventory inputs list only registers the bytecode declares, which is still not proof of a read; format is the bound view, native_format the game view RenoDX replaced with a clone. Snapshot mips/slices are explicit. Cached lists retain diagnostic copy commands until retired; restart without probe before profiling."}};
  report["upgrade_registry_available"] = session->registry != nullptr;
  report["patches"] = session->patches;
  report["patch_region"] = session->patch_region;
  report["draw_inventory"] = session->draw_inventory;
  report["lean"] = session->lean;
  report["unobserved_executions"] = session->unobserved_executions;
  report["debug_layer"] = {{"available", session->debug_queue != nullptr}, {"messages", session->debug_messages}, {"note", "Existing debug queue only; never enabled, cleared, or re-filtered. Retrieval filters, external clears and storage limits can hide messages. Frame is the interval collected, not exact offending draw or SDK status."}};
  for (const auto& record : session->recordings) {
    report["recordings"].push_back({{"serial", record->serial}, {"context", reinterpret_cast<uintptr_t>(record->context.Get())}, {"deferred", record->context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED}, {"list", record->finished_list_address}, {"list_id", record->finished_list_id}, {"executions", record->executions}, {"recording_start_known", record->start_known}, {"events", session->lean ? Json(nullptr) : record->events}});
  }
  for (const auto& snapshot : session->frozen) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(snapshot.image.Get(), 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
      throw std::runtime_error("completed stability staging resource unavailable");
    }
    std::ofstream output(session->directory / snapshot.metadata.at("file").get<std::string>(), std::ios::binary);
    for (UINT row = 0u; row < snapshot.rows; ++row) {
      output.write(static_cast<const char*>(mapped.pData) + (static_cast<size_t>(row) * mapped.RowPitch), snapshot.row_bytes);
    }
    context->Unmap(snapshot.image.Get(), 0u);
    if (!output) throw std::runtime_error("stability snapshot write failed");
    // Name the shader of the snapshot's event, which a lean manifest leaves out.
    auto metadata = snapshot.metadata;
    const auto event = metadata.value("event", size_t{0});
    for (const auto& record : session->recordings) {
      if (record->serial == metadata.value("recording", uint64_t{0}) && event < record->events.size()) {
        metadata["shader"] = record->events.at(event).value("shader", Json::object()).value("reference", std::string());
      }
    }
    report["readbacks"].push_back(std::move(metadata));
  }
  std::ofstream output(session->directory / "manifest.json");
  output << report.dump(2);
  if (!output) throw std::runtime_error("stability manifest write failed");
  session->completed = true;
  session->status = "Saved GPU-complete stability capture";
  session->recordings.clear();
  session->frozen.clear();
  session->immediate.Reset();
  session->completion.Reset();
  session->debug_queue.Reset();
} catch (const std::exception& error) {
  active.store(false, std::memory_order_release);
  std::shared_ptr<Session> failed;
  {
    const std::shared_lock lock(state.mutex);
    failed = state.session;
  }
  if (failed != nullptr) {
    const std::unique_lock session_lock(failed->mutex);
    failed->collecting = failed->draining = false;
    failed->completed = true;
    failed->status = error.what();
    failed->recordings.clear();
    failed->frozen.clear();
    failed->debug_queue.Reset();
  }
}

}  // namespace mgsv_probe::stability
#endif
