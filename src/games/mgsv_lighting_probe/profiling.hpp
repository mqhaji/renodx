// SPDX-License-Identifier: MIT
// Local, one-shot profiling. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_PROFILING_HPP_
#define MGSV_LIGHTING_PROBE_PROFILING_HPP_

#include <d3d11.h>
#include <d3d11_1.h>
#include <guiddef.h>
#include <processthreadsapi.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include <nlohmann/json.hpp>

#include "command_lists.hpp"

namespace mgsv_probe::profiling {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

struct Measurement {
  const char* operation = nullptr;
  uintptr_t context = 0u;
  uintptr_t command_list = 0u;
  uint64_t command_list_id = 0u;
  bool deferred = false;
  double cpu_ms = 0.0;
  ComPtr<ID3D11Query> start;
  ComPtr<ID3D11Query> end;
};

struct InputBuffer {
  ComPtr<ID3D11Buffer> buffer;
  uint64_t version = 0u;
};

struct Recording {
  uintptr_t context = 0u;
  uint64_t serial = 0u;
  uint64_t finished_list_id = 0u;
  uintptr_t finished_list_address = 0u;
  bool finished = false;
};

struct State {
  std::shared_mutex mutex;
  bool requested = false;
  bool collecting = false;
  uint64_t generation = 0u;
  std::string status = "Idle";
  std::filesystem::path path;
  std::vector<Measurement> measurements;
  std::vector<InputBuffer> input_buffers;
  std::vector<Recording> recordings;
  nlohmann::json light_inputs = nlohmann::json::array();
  nlohmann::json buffer_writes = nlohmann::json::array();
  uint64_t input_sequence = 0u;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11Query> disjoint;
  ComPtr<ID3D11Query> start;
  ComPtr<ID3D11Query> end;
  Clock::time_point started;
};

inline State state;
// This pointer is only the fast recording gate. The owned state is protected
// separately; ordinary rendering creates no queries or timing records.
inline std::atomic<ID3D11DeviceContext*> active_context = nullptr;

inline void RecordBufferWrite(ID3D11DeviceContext* context, ID3D11Resource* resource, const char* operation) {
  if (active_context.load(std::memory_order_acquire) == nullptr || resource == nullptr) return;
  const std::unique_lock lock(state.mutex);
  if (!state.collecting) return;
  const auto buffer = std::ranges::find_if(state.input_buffers, [resource](const auto& candidate) {
    return candidate.buffer.Get() == resource;
  });
  if (buffer == state.input_buffers.end()) return;
  ++buffer->version;
  state.buffer_writes.push_back({{"sequence", ++state.input_sequence}, {"context", reinterpret_cast<uintptr_t>(context)}, {"buffer", reinterpret_cast<uintptr_t>(resource)}, {"operation", operation}, {"version", buffer->version}});
}

inline void RecordLightInputs(ID3D11DeviceContext* context, const GUID& shader_tag) {
  if (active_context.load(std::memory_order_acquire) == nullptr) return;
  ComPtr<ID3D11PixelShader> shader;
  context->PSGetShader(&shader, nullptr, nullptr);
  uint32_t hash = 0u;
  UINT bytes = sizeof(hash);
  if (shader == nullptr || FAILED(shader->GetPrivateData(shader_tag, &bytes, &hash))) return;
  constexpr std::array hashes = {
      0x08292A5Eu, 0x1D4DB9C5u, 0x80F0A0BCu, 0x0636037Au, 0x1B5FA666u,
      0x22A2A1C6u, 0x246ED82Cu, 0x3AA3593Bu, 0x3AF9D807u, 0x4671E064u,
      0x541068FCu, 0x699E8CD0u, 0x6C006674u, 0x73783915u, 0x77FA7216u,
      0x81D871E3u, 0x8E139033u, 0xA54AA716u, 0xB08273FDu, 0xCF3011AAu,
      0xD3CF7256u, 0xD7F4F7B2u, 0xDB15C6F6u, 0xE82F8D58u, 0x5AFD2E17u,
      0x0C708B4Bu, 0xFB8F891Fu, 0xB067B01Du};
  if (std::ranges::find(hashes, hash) == hashes.end()) return;
  std::array<ID3D11Buffer*, 2> buffers = {};
  std::array<ComPtr<ID3D11Buffer>, 2> retained;
  std::array<D3D11_BUFFER_DESC, 2> descriptions = {};
  std::array<UINT, 2> first = {};
  std::array<UINT, 2> count = {};
  ComPtr<ID3D11DeviceContext1> context1;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->PSGetConstantBuffers1(2u, 2u, buffers.data(), first.data(), count.data());
  } else {
    context->PSGetConstantBuffers(2u, 2u, buffers.data());
  }
  for (size_t index = 0u; index < buffers.size(); ++index) {
    retained[index].Attach(buffers[index]);
    if (buffers[index] != nullptr) {
      buffers[index]->GetDesc(&descriptions[index]);
      if (context1 == nullptr) {
        count[index] = descriptions[index].ByteWidth / 16u;
      }
    }
  }
  std::array<ID3D11RenderTargetView*, 2> native_targets = {};
  std::array<ComPtr<ID3D11RenderTargetView>, 2> targets;
  context->OMGetRenderTargets(2u, native_targets.data(), nullptr);
  for (size_t index = 0u; index < targets.size(); ++index) {
    targets[index].Attach(native_targets[index]);
  }
  ComPtr<ID3D11BlendState> blend;
  UINT sample_mask = 0u;
  context->OMGetBlendState(&blend, nullptr, &sample_mask);
  D3D11_BLEND_DESC blend_description = {};
  if (blend != nullptr) {
    blend->GetDesc(&blend_description);
  }
  bool writes_rgb = false;
  for (size_t index = 0u; index < targets.size(); ++index) {
    writes_rgb |= targets[index] != nullptr && sample_mask != 0u
                  && (blend == nullptr || (blend_description.RenderTarget[blend_description.IndependentBlendEnable != 0 ? index : 0u].RenderTargetWriteMask & 7u) != 0u);
  }
  ComPtr<ID3D11ShaderResourceView> depth;
  context->PSGetShaderResources(2u, 1u, &depth);
  const auto native_context = reinterpret_cast<uintptr_t>(context);
  const std::unique_lock lock(state.mutex);
  if (!state.collecting || active_context.load(std::memory_order_relaxed) == nullptr) return;
  if (state.light_inputs.size() >= 4096u) return;
  auto recording = std::ranges::find_if(state.recordings, [native_context](const auto& candidate) {
    return candidate.context == native_context && !candidate.finished;
  });
  if (recording == state.recordings.end()) {
    state.recordings.push_back({.context = native_context, .serial = state.recordings.size() + 1u});
    recording = std::prev(state.recordings.end());
  }
  nlohmann::json record = {{"sequence", ++state.input_sequence}, {"context", native_context}, {"recording", recording->serial}, {"shader", hash}, {"writes_rgb", writes_rgb}, {"depth_view", reinterpret_cast<uintptr_t>(depth.Get())}, {"target", reinterpret_cast<uintptr_t>(targets[0].Get())}, {"buffers", nlohmann::json::array()}};
  for (size_t index = 0u; index < buffers.size(); ++index) {
    auto buffer = std::ranges::find_if(state.input_buffers, [&retained, index](const auto& candidate) {
      return candidate.buffer == retained[index];
    });
    if (buffer == state.input_buffers.end()) {
      state.input_buffers.push_back({.buffer = retained[index]});
      buffer = std::prev(state.input_buffers.end());
    }
    record["buffers"].push_back({{"slot", index + 2u}, {"buffer", reinterpret_cast<uintptr_t>(buffers[index])}, {"first_constant", first[index]}, {"constant_count", count[index]}, {"allocation_bytes", descriptions[index].ByteWidth}, {"usage", descriptions[index].Usage}, {"version", buffer->version}});
  }
  state.light_inputs.push_back(std::move(record));
}

inline nlohmann::json GetStatus() {
  const std::shared_lock lock(state.mutex);
  return {{"status", state.status}, {"path", state.path.string()}, {"active", state.requested || active_context.load(std::memory_order_acquire) != nullptr}};
}

inline bool Request() {
  const std::unique_lock lock(state.mutex);
  if (state.requested || active_context.load(std::memory_order_acquire) != nullptr) return false;
  state.requested = true;
  state.path.clear();
  state.status = "Waiting for the next full Present interval";
  return true;
}

struct TimingScope {
  ID3D11DeviceContext* context = nullptr;
  Clock::time_point started;
  Measurement measurement;
  uint64_t generation = 0u;

  TimingScope(ID3D11DeviceContext* current, const char* operation,
              bool record_deferred = false, ID3D11CommandList* command_list = nullptr) {
    const auto* immediate = active_context.load(std::memory_order_acquire);
    if (immediate == nullptr || (current != immediate && !record_deferred)) return;
    {
      const std::shared_lock lock(state.mutex);
      if (!state.collecting) return;
      generation = state.generation;
    }
    measurement.operation = operation;
    measurement.context = reinterpret_cast<uintptr_t>(current);
    measurement.command_list = reinterpret_cast<uintptr_t>(command_list);
    measurement.command_list_id = command_lists::Read(command_list);
    measurement.deferred = current != immediate;
    if (!measurement.deferred) {
      ComPtr<ID3D11Device> device;
      current->GetDevice(&device);
      const D3D11_QUERY_DESC description = {.Query = D3D11_QUERY_TIMESTAMP};
      if (FAILED(device->CreateQuery(&description, &measurement.start))
          || FAILED(device->CreateQuery(&description, &measurement.end))) return;
      current->End(measurement.start.Get());
    }
    context = current;
    started = Clock::now();
  }

  ~TimingScope() {
    if (context == nullptr) return;
    measurement.cpu_ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    if (!measurement.deferred) {
      context->End(measurement.end.Get());
    }
    const std::unique_lock lock(state.mutex);
    if (state.collecting && generation == state.generation) {
      state.measurements.push_back(std::move(measurement));
    }
  }

  TimingScope(const TimingScope&) = delete;
  TimingScope& operator=(const TimingScope&) = delete;
  TimingScope(TimingScope&&) = delete;
  TimingScope& operator=(TimingScope&&) = delete;
};

inline void OnDestroyDevice(reshade::api::device* device) {
  const std::unique_lock lock(state.mutex);
  if (state.device.Get() != reinterpret_cast<ID3D11Device*>(device->get_native())) return;  // NOLINT(performance-no-int-to-ptr)
  active_context.store(nullptr, std::memory_order_release);
  state.requested = false;
  state.collecting = false;
  state.measurements.clear();
  state.input_buffers.clear();
  state.recordings.clear();
  state.light_inputs.clear();
  state.buffer_writes.clear();
  state.start.Reset();
  state.end.Reset();
  state.disjoint.Reset();
  state.device.Reset();
  state.status = "Device retired";
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source*/, const reshade::api::rect* /*destination*/,
                      uint32_t /*count*/, const reshade::api::rect* /*dirty*/) try {
  {
    const std::shared_lock lock(state.mutex);
    if (!state.requested && active_context.load(std::memory_order_acquire) == nullptr) return;
  }
  if (queue->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  ComPtr<ID3D11DeviceContext> immediate;
  reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native())->GetImmediateContext(&immediate);  // NOLINT(performance-no-int-to-ptr)
  auto* context = immediate.Get();
  if (active_context.exchange(nullptr, std::memory_order_acq_rel) != nullptr) {
    const auto stopped = Clock::now();
    context->End(state.end.Get());
    context->End(state.disjoint.Get());
    context->Flush();
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock = {};
    const uint64_t deadline = GetTickCount64() + 5000u;
    HRESULT ready;
    do {
      ready = context->GetData(state.disjoint.Get(), &clock, sizeof(clock), D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (ready != S_FALSE) break;
      SwitchToThread();
    } while (GetTickCount64() < deadline);
    UINT64 first = 0u;
    UINT64 last = 0u;
    const bool valid = ready == S_OK && clock.Disjoint == 0 && clock.Frequency != 0u
                       && context->GetData(state.start.Get(), &first, sizeof(first), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
                       && context->GetData(state.end.Get(), &last, sizeof(last), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && last >= first;
    nlohmann::json result = {
        {"process", GetCurrentProcessId()}, {"gpu_clock_valid", valid}, {"frequency", clock.Frequency}, {"cpu_present_interval_ms", std::chrono::duration<double, std::milli>(stopped - state.started).count()}, {"note", "One instrumented Present interval. GPU spans include query overhead and queue waits. ExecuteCommandList includes native and added work. Deferred CPU records measure dispatch calls, not the whole shadow callback. CPU records from different threads can overlap."}, {"measurements", nlohmann::json::array()}};
    if (valid) {
      result["gpu_present_interval_ms"] = 1000.0 * static_cast<double>(last - first) / static_cast<double>(clock.Frequency);
    }
    std::vector<Measurement> measurements;
    {
      const std::unique_lock lock(state.mutex);
      state.collecting = false;
      measurements.swap(state.measurements);
      result["light_inputs"] = std::move(state.light_inputs);
      result["buffer_writes"] = std::move(state.buffer_writes);
      result["recordings"] = nlohmann::json::array();
      for (const auto& recording : state.recordings) {
        result["recordings"].push_back({{"context", recording.context}, {"serial", recording.serial}, {"list", recording.finished_list_address}, {"list_id", recording.finished_list_id}});
      }
    }
    double gpu_sum = 0.0;
    for (const auto& measurement : measurements) {
      nlohmann::json record = {{"operation", measurement.operation}, {"context", measurement.context}, {"command_list", measurement.command_list}, {"command_list_id", measurement.command_list_id}, {"deferred", measurement.deferred}, {"cpu_call_ms", measurement.cpu_ms}};
      UINT64 start = 0u;
      UINT64 end = 0u;
      if (valid && !measurement.deferred
          && context->GetData(measurement.start.Get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && context->GetData(measurement.end.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && end >= start) {
        const double milliseconds = 1000.0 * static_cast<double>(end - start) / static_cast<double>(clock.Frequency);
        record["gpu_ms"] = milliseconds;
        record["start_tick"] = start;
        record["end_tick"] = end;
        gpu_sum += milliseconds;
      }
      result["measurements"].push_back(std::move(record));
    }
    result["gpu_operation_sum_ms"] = gpu_sum;
    const auto directory = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path()
                           / "build/analysis/mgsv/mgsv-shadow-profiles";
    std::filesystem::create_directories(directory);
    const auto path = directory / ("profile_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()) + ".json");
    std::ofstream file(path);
    file << result.dump(2);
    const std::unique_lock lock(state.mutex);
    state.path = path;
    state.status = (file.good() ? "Profile complete" : "Cannot write profile");
    state.device.Reset();
    state.input_buffers.clear();
    state.recordings.clear();
    state.disjoint.Reset();
    state.start.Reset();
    state.end.Reset();
  }
  {
    const std::unique_lock lock(state.mutex);
    if (!state.requested) return;
    state.requested = false;
    context->GetDevice(&state.device);
    const D3D11_QUERY_DESC timestamp = {.Query = D3D11_QUERY_TIMESTAMP};
    const D3D11_QUERY_DESC disjoint = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
    if (FAILED(state.device->CreateQuery(&timestamp, &state.start))
        || FAILED(state.device->CreateQuery(&timestamp, &state.end))
        || FAILED(state.device->CreateQuery(&disjoint, &state.disjoint))) {
      state.status = "Cannot create timing queries";
      return;
    }
    state.measurements.clear();
    state.measurements.reserve(2048u);
    state.input_buffers.clear();
    state.recordings.clear();
    state.light_inputs = nlohmann::json::array();
    state.buffer_writes = nlohmann::json::array();
    state.input_sequence = 0u;
    ++state.generation;
    state.collecting = true;
    state.started = Clock::now();
    state.status = "Measuring one Present interval";
  }
  // Put timestamps around execution on the immediate context. Deferred lists
  // can replay freely because they never contain these timestamp writes.
  context->Begin(state.disjoint.Get());
  context->End(state.start.Get());
  active_context.store(context, std::memory_order_release);
} catch (const std::exception& error) {
  active_context.store(nullptr, std::memory_order_release);
  const std::unique_lock lock(state.mutex);
  state.requested = false;
  state.collecting = false;
  state.status = error.what();
}

}  // namespace mgsv_probe::profiling

#endif  // MGSV_LIGHTING_PROBE_PROFILING_HPP_
