// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_FRAME_TIMELINE_HPP_
#define MGSV_LIGHTING_PROBE_FRAME_TIMELINE_HPP_

#include <d3d11.h>
#include <processthreadsapi.h>
#include <profileapi.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../mgsv/rendering/probe_api.hpp"

// GPU time of whole executed command lists over many frames, with two
// timestamps per list and none per draw, plus optional D3D11<->D3D12 handoff
// timestamps on the same GPU clock.
namespace mgsv_probe::frame_timeline {

using Microsoft::WRL::ComPtr;

inline constexpr uint32_t MAX_FRAMES = 120u;
inline constexpr uint32_t MAX_LISTS = 160u;
inline constexpr uint32_t MAX_HANDOFFS = 16u;
// Presents to wait after the last frame before reading the queries back.
inline constexpr uint32_t READ_DELAY = 8u;

struct Handoff {
  const char* stream = nullptr;
  uint32_t list_index = 0u;
  std::array<ComPtr<ID3D11Query>, 3> timestamps;
  std::array<bool, 3> recorded = {};
};

struct Frame {
  ComPtr<ID3D11Query> disjoint;
  // Start, end, then a start and end per list.
  std::vector<ComPtr<ID3D11Query>> timestamps;
  uint32_t lists = 0u;
  int64_t cpu_start_tick = 0;
  int64_t cpu_end_tick = 0;
  std::vector<Handoff> handoffs;
  uint32_t handoff_count = 0u;
};

struct State {
  std::shared_mutex mutex;
  std::vector<Frame> frames;
  uint32_t presents = 0u;
  std::filesystem::path directory;
  std::string status = "Idle";
  std::string path;
};
static State state;
static std::atomic<bool> active = false;

inline void SetHandoffCallback(mgsv::rendering::probe::HandoffCallback callback) {
  auto* provider = mgsv::rendering::probe::shared.data;
  if (provider == nullptr) return;
  const std::shared_lock lock(provider->mutex);
  if (provider->set_handoff_callback != nullptr) {
    provider->set_handoff_callback(callback);
  }
}

inline void OnHandoff(const char* stream, mgsv::rendering::probe::HandoffStage stage, void* d3d11_context) {
  if (!active.load(std::memory_order_acquire) || d3d11_context == nullptr) return;
  auto* context = static_cast<ID3D11DeviceContext*>(d3d11_context);
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  const std::unique_lock lock(state.mutex);
  if (state.presents == 0u || state.presents > state.frames.size()) return;
  auto& frame = state.frames[state.presents - 1u];
  const size_t stage_index = static_cast<size_t>(stage);
  if (stage_index >= 3u) return;
  if (stage == mgsv::rendering::probe::HandoffStage::BEFORE_SIGNAL11) {
    if (frame.handoff_count >= MAX_HANDOFFS) return;
    auto& handoff = frame.handoffs[frame.handoff_count++];
    handoff.stream = stream;
    handoff.list_index = frame.lists;
    handoff.recorded = {};
    context->End(handoff.timestamps[0].Get());
    handoff.recorded[0] = true;
    return;
  }
  if (frame.handoff_count == 0u) return;
  auto& handoff = frame.handoffs[frame.handoff_count - 1u];
  if (handoff.stream != stream) return;
  context->End(handoff.timestamps[stage_index].Get());
  handoff.recorded[stage_index] = true;
}

inline void Request(ID3D11Device* device, uint32_t frames, const std::filesystem::path& directory) {
  const std::unique_lock lock(state.mutex);
  if (active.load(std::memory_order_relaxed)) throw std::runtime_error("A frame timeline is already active");
  if (frames == 0u || frames > MAX_FRAMES) throw std::runtime_error("A frame timeline supports 1 to 120 frames");
  constexpr D3D11_QUERY_DESC DISJOINT = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
  constexpr D3D11_QUERY_DESC TIMESTAMP = {.Query = D3D11_QUERY_TIMESTAMP};
  state.frames.assign(frames, {});
  for (auto& frame : state.frames) {
    frame.timestamps.resize((MAX_LISTS + 1u) * 2u);
    frame.handoffs.resize(MAX_HANDOFFS);
    if (FAILED(device->CreateQuery(&DISJOINT, &frame.disjoint))) throw std::runtime_error("cannot create the frame timeline's queries");
    for (auto& query : frame.timestamps) {
      if (FAILED(device->CreateQuery(&TIMESTAMP, &query))) throw std::runtime_error("cannot create the frame timeline's queries");
    }
    for (auto& handoff : frame.handoffs) {
      for (auto& query : handoff.timestamps) {
        if (FAILED(device->CreateQuery(&TIMESTAMP, &query))) throw std::runtime_error("cannot create the frame timeline's handoff queries");
      }
    }
  }
  state.presents = 0u;
  state.directory = directory;
  state.path.clear();
  state.status = "Recording";
  active.store(true, std::memory_order_release);
  SetHandoffCallback(OnHandoff);
}

// Ends the start timestamp of a list about to execute on the immediate context,
// and returns the end timestamp to end after it.
inline ID3D11Query* BeginList(ID3D11DeviceContext* context) {
  if (!active.load(std::memory_order_acquire) || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return nullptr;
  const std::unique_lock lock(state.mutex);
  if (state.presents == 0u || state.presents > state.frames.size()) return nullptr;
  auto& frame = state.frames[state.presents - 1u];
  if (frame.lists == MAX_LISTS) return nullptr;
  const uint32_t index = (++frame.lists) * 2u;
  context->End(frame.timestamps[index].Get());
  return frame.timestamps[index + 1u].Get();
}

inline void Present(ID3D11DeviceContext* context) {
  if (!active.load(std::memory_order_acquire)) return;
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  const std::unique_lock lock(state.mutex);
  if (state.presents != 0u && state.presents <= state.frames.size()) {
    state.frames[state.presents - 1u].cpu_end_tick = now.QuadPart;
    context->End(state.frames[state.presents - 1u].timestamps[1].Get());
    context->End(state.frames[state.presents - 1u].disjoint.Get());
  }
  if (++state.presents <= state.frames.size()) {
    state.frames[state.presents - 1u].cpu_start_tick = now.QuadPart;
    context->Begin(state.frames[state.presents - 1u].disjoint.Get());
    context->End(state.frames[state.presents - 1u].timestamps[0].Get());
    return;
  }
  if (state.presents < state.frames.size() + READ_DELAY) return;
  LARGE_INTEGER qpc_frequency = {};
  QueryPerformanceFrequency(&qpc_frequency);
  nlohmann::json report = {{"process", GetCurrentProcessId()}, {"note", "Milliseconds from each Present: the frame's length (GPU and CPU), each executed command list, and D3D11<->D3D12 handoff timestamps."}, {"frames", nlohmann::json::array()}};
  for (const auto& frame : state.frames) {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock = {};
    if (context->GetData(frame.disjoint.Get(), &clock, sizeof(clock), 0u) != S_OK || clock.Disjoint != FALSE || clock.Frequency == 0u) continue;
    std::vector<uint64_t> ticks((frame.lists + 1u) * 2u);
    bool complete = true;
    for (size_t index = 0u; index < ticks.size() && complete; ++index) {
      complete = context->GetData(frame.timestamps[index].Get(), &ticks[index], sizeof(uint64_t), 0u) == S_OK;
    }
    if (!complete) continue;
    const auto milliseconds = [&](uint64_t from, uint64_t to) { return static_cast<double>(to - from) * 1000.0 / static_cast<double>(clock.Frequency); };
    nlohmann::json lists = nlohmann::json::array();
    for (size_t index = 2u; index < ticks.size(); index += 2u) {
      lists.push_back({milliseconds(ticks[0], ticks[index]), milliseconds(ticks[index], ticks[index + 1u])});
    }
    nlohmann::json handoffs = nlohmann::json::array();
    for (uint32_t index = 0u; index < frame.handoff_count; ++index) {
      const auto& handoff = frame.handoffs[index];
      if (!handoff.recorded[0] || !handoff.recorded[1] || !handoff.recorded[2]) continue;
      std::array<uint64_t, 3> h = {};
      if (context->GetData(handoff.timestamps[0].Get(), &h[0], sizeof(uint64_t), 0u) != S_OK
          || context->GetData(handoff.timestamps[1].Get(), &h[1], sizeof(uint64_t), 0u) != S_OK
          || context->GetData(handoff.timestamps[2].Get(), &h[2], sizeof(uint64_t), 0u) != S_OK) continue;
      handoffs.push_back({
          {"stream", handoff.stream != nullptr ? handoff.stream : "unknown"},
          {"list_index", handoff.list_index},
          {"begin_ms", milliseconds(ticks[0], h[0])},
          {"after_wait_ms", milliseconds(ticks[0], h[1])},
          {"end_ms", milliseconds(ticks[0], h[2])},
          {"wait_ms", milliseconds(h[0], h[1])},
          {"return_copy_ms", milliseconds(h[1], h[2])},
      });
    }
    const double cpu_ms = (qpc_frequency.QuadPart > 0 && frame.cpu_end_tick >= frame.cpu_start_tick
                               ? static_cast<double>(frame.cpu_end_tick - frame.cpu_start_tick) * 1000.0 / static_cast<double>(qpc_frequency.QuadPart)
                               : 0.0);
    report["frames"].push_back({{"ms", milliseconds(ticks[0], ticks[1])}, {"cpu_ms", cpu_ms}, {"lists", std::move(lists)}, {"handoffs", std::move(handoffs)}});
  }
  std::error_code error;
  std::filesystem::create_directories(state.directory, error);
  const auto path = state.directory / ("timeline_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()) + ".json");
  std::ofstream file(path);
  file << report.dump();
  state.path = path.string();
  state.status = file.good() ? "Complete" : "Cannot write the frame timeline";
  state.frames.clear();
  active.store(false, std::memory_order_release);
  SetHandoffCallback(nullptr);
}

inline void Shutdown() {
  SetHandoffCallback(nullptr);
  const std::unique_lock lock(state.mutex);
  state.frames.clear();
  active.store(false, std::memory_order_release);
}

inline nlohmann::json Status() {
  const std::shared_lock lock(state.mutex);
  return {{"active", active.load(std::memory_order_relaxed)}, {"status", state.status}, {"path", state.path}};
}

}  // namespace mgsv_probe::frame_timeline

#endif  // MGSV_LIGHTING_PROBE_FRAME_TIMELINE_HPP_
