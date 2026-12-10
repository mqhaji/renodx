// SPDX-License-Identifier: MIT
// Local diagnostic code. Never stage this directory or its output.
#ifndef MGSV_LIGHTING_PROBE_PRESENT_WATCH_HPP_
#define MGSV_LIGHTING_PROBE_PRESENT_WATCH_HPP_

#include <d3d11.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace mgsv_probe::present_watch {

using Microsoft::WRL::ComPtr;
using Json = nlohmann::json;
inline constexpr UINT PATCH_SIZE = 32u;
inline constexpr std::array<std::array<float, 2>, 6> PATCH_CENTERS = {
    {
        {0.06f, 0.30f},
        {0.18f, 0.30f},
        {0.06f, 0.50f},
        {0.18f, 0.50f},
        {0.06f, 0.65f},
        {0.18f, 0.65f},
    },
};

struct Slot {
  ComPtr<ID3D11Texture2D> staging;
  ComPtr<ID3D11Query> completion;
  uint32_t frame = 0u;
  uint64_t tick = 0u;
  uint64_t source = 0u;
  uint64_t predicate = 0u;
  bool predicate_value = false;
  bool pending = false;
};

struct Session {
  std::shared_mutex mutex;
  std::array<Slot, 8> slots;
  ComPtr<ID3D11DeviceContext> context;
  D3D11_TEXTURE2D_DESC source_description = {};
  std::array<D3D11_BOX, PATCH_CENTERS.size()> boxes = {};
  std::filesystem::path directory;
  std::ofstream pixels;
  Json samples = Json::array();
  Json provenance;
  uint32_t requested = 0u;
  uint32_t observed = 0u;
  uint32_t dropped = 0u;
  uint32_t stride = 0u;
  uint64_t stopped = 0u;
  uint64_t offset = 0u;
  bool collecting = true;
  bool completed = false;
  std::string label;
  std::string status = "Waiting for the next Present";
};

static std::shared_mutex session_mutex;
static std::shared_ptr<Session> session;

inline Json Status() {
  std::shared_ptr<Session> selected;
  {
    const std::shared_lock lock(session_mutex);
    selected = session;
  }
  if (selected == nullptr) return {{"active", false}, {"status", "Idle"}};
  const std::shared_lock lock(selected->mutex);
  return {{"active", !selected->completed}, {"status", selected->status}, {"observed", selected->observed}, {"requested", selected->requested}, {"saved", selected->samples.size()}, {"dropped", selected->dropped}, {"path", selected->directory.string()}};
}

inline bool Request(const Json& command, const std::filesystem::path& root) {
  auto next = std::make_shared<Session>();
  next->requested = command.value("frames", 1800u);
  next->label = command.value("label", std::string("left-background watch"));
  next->provenance = command.value("provenance", Json::object());
  if (next->requested == 0u || next->requested > 6000u || next->label.size() > 160u) {
    throw std::runtime_error("Present watch requires 1..6000 intervals and a label <=160 characters");
  }
  next->directory = root / ("capture_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()));
  std::shared_ptr<Session> previous;
  {
    const std::shared_lock lock(session_mutex);
    previous = session;
  }
  if (previous != nullptr) {
    const std::shared_lock lock(previous->mutex);
    if (!previous->completed) return false;
  }
  const std::unique_lock lock(session_mutex);
  if (session != previous) return false;
  session = std::move(next);
  return true;
}

inline void Cancel() {
  std::shared_ptr<Session> retired;
  {
    const std::unique_lock lock(session_mutex);
    retired.swap(session);
  }
  if (retired != nullptr) {
    const std::unique_lock lock(retired->mutex);
    retired->collecting = false;
    retired->completed = true;
    retired->status = "Canceled; any raw data is incomplete without a completion manifest";
  }
}

// Immediate-context copies execute after the game's submitted work at this
// event, not while a native deferred list is being recorded or replayed.
inline void Present(ID3D11DeviceContext* context, ID3D11Texture2D* back_buffer) try {
  std::shared_ptr<Session> selected;
  {
    const std::shared_lock lock(session_mutex);
    selected = session;
  }
  if (selected == nullptr) return;
  const std::unique_lock lock(selected->mutex);
  if (selected->completed) return;
  if (context == nullptr || back_buffer == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    throw std::runtime_error("Present watch requires a valid immediate context and current back buffer");
  }
  D3D11_TEXTURE2D_DESC description = {};
  back_buffer->GetDesc(&description);
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11Device> source_device;
  context->GetDevice(&device);
  back_buffer->GetDevice(&source_device);
  if (source_device != device) {
    // ReShade hooks resource GetDevice to return its proxy, while native
    // contexts return the underlying device. Its explicit unwrap interface
    // identifies that same device without accepting unrelated allocations.
    // external/reshade/source/{com_utils.hpp,d3d11/d3d11_device.cpp}
    constexpr GUID unwrapped_object = {
        .Data1 = 0x7F2C9A11u,
        .Data2 = 0x3B4Eu,
        .Data3 = 0x4D6Au,
        .Data4 = {0x81u, 0x2Fu, 0x5Eu, 0x9Cu, 0xD3u, 0x7Au, 0x1Bu, 0x42u},
    };
    const auto identity = [&](ID3D11Device* candidate) {
      ComPtr<IUnknown> unwrapped;
      ComPtr<IUnknown> canonical;
      if (candidate != nullptr) {
        if (SUCCEEDED(candidate->QueryInterface(unwrapped_object, &unwrapped))) {
          unwrapped.As(&canonical);
        } else {
          candidate->QueryInterface(IID_PPV_ARGS(&canonical));
        }
      }
      return canonical;
    };
    const auto context_identity = identity(device.Get());
    const auto source_identity = identity(source_device.Get());
    if (context_identity == nullptr || context_identity != source_identity) {
      throw std::runtime_error("Present watch back buffer belongs to another device");
    }
  }
  if (selected->context == nullptr) {
    selected->context = context;
    if (description.Width < PATCH_SIZE || description.Height < PATCH_SIZE || description.SampleDesc.Count != 1u || description.ArraySize != 1u) {
      throw std::runtime_error("Present watch requires a single-sample 2D back buffer >=32x32");
    }
    switch (description.Format) {
      case DXGI_FORMAT_R16G16B16A16_FLOAT:  selected->stride = 8u; break;
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: selected->stride = 4u; break;
      default:                              throw std::runtime_error("Present watch back-buffer format unsupported");
    }
    selected->source_description = description;
    for (size_t index = 0u; index < selected->boxes.size(); ++index) {
      const auto left = std::min(static_cast<UINT>(PATCH_CENTERS[index][0] * static_cast<float>(description.Width)), description.Width - PATCH_SIZE);
      const auto top = std::min(static_cast<UINT>(PATCH_CENTERS[index][1] * static_cast<float>(description.Height)), description.Height - PATCH_SIZE);
      selected->boxes[index] = {.left = left, .top = top, .front = 0u, .right = left + PATCH_SIZE, .bottom = top + PATCH_SIZE, .back = 1u};
    }
    auto staging_description = description;
    staging_description.Width = PATCH_SIZE;
    staging_description.Height = PATCH_SIZE * static_cast<UINT>(PATCH_CENTERS.size());
    staging_description.MipLevels = 1u;
    staging_description.Usage = D3D11_USAGE_STAGING;
    staging_description.BindFlags = 0u;
    staging_description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_description.MiscFlags = 0u;
    const D3D11_QUERY_DESC query = {.Query = D3D11_QUERY_EVENT};
    for (auto& slot : selected->slots) {
      if (FAILED(device->CreateTexture2D(&staging_description, nullptr, &slot.staging)) || FAILED(device->CreateQuery(&query, &slot.completion))) {
        throw std::runtime_error("Present watch readback-ring allocation failed");
      }
    }
    if (!std::filesystem::create_directories(selected->directory)) throw std::runtime_error("Present watch directory exists");
    selected->pixels.open(selected->directory / "patches.bin", std::ios::binary);
    if (!selected->pixels) throw std::runtime_error("Present watch raw output unavailable");
    selected->status = "Observing bounded left-background patches at Present";
  }
  const auto& original = selected->source_description;
  if (selected->context.Get() != context || description.Width != original.Width || description.Height != original.Height || description.Format != original.Format) {
    throw std::runtime_error("Present watch source size/format/context changed; prior samples are incomplete");
  }
  for (auto& slot : selected->slots) {
    if (!slot.pending) continue;
    BOOL completed = FALSE;
    const auto result = context->GetData(slot.completion.Get(), &completed, sizeof(completed), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (result == S_FALSE || (result == S_OK && completed == FALSE)) continue;
    if (FAILED(result)) throw std::runtime_error("Present watch completion query failed");
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const auto ready = context->Map(slot.staging.Get(), 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (ready == DXGI_ERROR_WAS_STILL_DRAWING) continue;
    if (FAILED(ready)) throw std::runtime_error("Present watch completed staging map failed");
    const auto row_bytes = PATCH_SIZE * selected->stride;
    for (UINT row = 0u; row < PATCH_SIZE * PATCH_CENTERS.size(); ++row) {
      selected->pixels.write(static_cast<const char*>(mapped.pData) + (static_cast<size_t>(row) * mapped.RowPitch), row_bytes);
    }
    context->Unmap(slot.staging.Get(), 0u);
    if (!selected->pixels) throw std::runtime_error("Present watch raw output write failed");
    selected->samples.push_back({{"frame", slot.frame}, {"tick_ms", slot.tick}, {"source", slot.source}, {"offset", selected->offset}, {"predicate", slot.predicate}, {"predicate_value", slot.predicate_value}});
    selected->offset += static_cast<uint64_t>(row_bytes) * PATCH_SIZE * PATCH_CENTERS.size();
    slot.pending = false;
  }
  if (selected->collecting) {
    const auto free = std::ranges::find_if(selected->slots, [](const auto& slot) { return !slot.pending; });
    if (free == selected->slots.end()) {
      ++selected->dropped;
    } else {
      ComPtr<ID3D11Predicate> predicate;
      BOOL predicate_value = FALSE;
      context->GetPredication(&predicate, &predicate_value);
      free->predicate = reinterpret_cast<uintptr_t>(predicate.Get());
      free->predicate_value = predicate_value != FALSE;
      for (size_t index = 0u; index < selected->boxes.size(); ++index) {
        context->CopySubresourceRegion(free->staging.Get(), 0u, 0u, static_cast<UINT>(index) * PATCH_SIZE, 0u, back_buffer, 0u, &selected->boxes[index]);
      }
      free->frame = selected->observed;
      free->tick = GetTickCount64();
      free->source = reinterpret_cast<uintptr_t>(back_buffer);
      context->End(free->completion.Get());
      free->pending = true;
    }
    if (++selected->observed >= selected->requested) {
      selected->collecting = false;
      selected->stopped = GetTickCount64();
      selected->status = "Draining pending Present patches without flushing";
    }
    return;
  }
  if (std::ranges::any_of(selected->slots, [](const auto& slot) { return slot.pending; })) {
    if (GetTickCount64() - selected->stopped > 15000u) throw std::runtime_error("Present watch completion timeout; data incomplete");
    return;
  }
  selected->pixels.close();
  Json boxes = Json::array();
  for (const auto& box : selected->boxes) {
    boxes.push_back({box.left, box.top, box.right, box.bottom});
  }
  std::ofstream manifest(selected->directory / "manifest.json");
  manifest << Json({{"version", 1u}, {"capture_type", "present_patches"}, {"gpu_complete", true}, {"label", selected->label}, {"width", original.Width}, {"height", original.Height}, {"storage_format", original.Format}, {"patch_size", PATCH_SIZE}, {"stride", selected->stride}, {"boxes", boxes}, {"requested", selected->requested}, {"observed", selected->observed}, {"dropped", selected->dropped}, {"provenance", selected->provenance}, {"samples", selected->samples}, {"bytes", selected->offset}, {"limitations", "Six small patches at this probe's Present callback, not a full frame or guaranteed post-ReShade/OS presentation. No draw/source/camera/SDK tracing. Copies and disk writes add overhead; missing frames are explicit. No Flush or busy wait. HDR transfer must be established from captured output settings, not guessed from storage format."}}).dump(2);
  if (!manifest) throw std::runtime_error("Present watch manifest write failed");
  selected->completed = true;
  selected->status = "Saved GPU-complete Present patch watch";
  selected->slots = {};
  selected->context.Reset();
} catch (const std::exception& error) {
  std::shared_ptr<Session> failed;
  {
    const std::shared_lock lock(session_mutex);
    failed = session;
  }
  if (failed != nullptr) {
    const std::unique_lock lock(failed->mutex);
    failed->collecting = false;
    failed->completed = true;
    failed->status = error.what();
    failed->pixels.close();
    failed->slots = {};
    failed->context.Reset();
  }
}

}  // namespace mgsv_probe::present_watch
#endif