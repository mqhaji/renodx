// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_FRAME_TIMELINE_HPP_
#define MGSV_LIGHTING_PROBE_FRAME_TIMELINE_HPP_

#include <d3d11.h>
#include <processthreadsapi.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// GPU time of whole executed command lists over many frames, with two
// timestamps per list and none per draw, so the frame runs close to its normal
// length. The time between lists holds the immediate context's work, the D3D12
// blocks and the GPU's waits.
namespace mgsv_probe::frame_timeline {

using Microsoft::WRL::ComPtr;

inline constexpr uint32_t MAX_FRAMES = 120u;
inline constexpr uint32_t MAX_LISTS = 160u;
// Presents to wait after the last frame before reading the queries back.
inline constexpr uint32_t READ_DELAY = 8u;

struct Frame {
  ComPtr<ID3D11Query> disjoint;
  // Start, end, then a start and end per list.
  std::vector<ComPtr<ID3D11Query>> timestamps;
  uint32_t lists = 0u;
};

struct State {
  std::mutex mutex;
  std::vector<Frame> frames;
  uint32_t presents = 0u;
  std::filesystem::path directory;
  std::string status = "Idle";
  std::string path;
};
static State state;
static std::atomic<bool> active = false;

inline void Request(ID3D11Device* device, uint32_t frames, const std::filesystem::path& directory) {
  const std::scoped_lock lock(state.mutex);
  if (active.load(std::memory_order_relaxed)) throw std::runtime_error("A frame timeline is already active");
  if (frames == 0u || frames > MAX_FRAMES) throw std::runtime_error("A frame timeline supports 1 to 120 frames");
  constexpr D3D11_QUERY_DESC DISJOINT = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
  constexpr D3D11_QUERY_DESC TIMESTAMP = {.Query = D3D11_QUERY_TIMESTAMP};
  state.frames.assign(frames, {});
  for (auto& frame : state.frames) {
    frame.timestamps.resize((MAX_LISTS + 1u) * 2u);
    if (FAILED(device->CreateQuery(&DISJOINT, &frame.disjoint))) throw std::runtime_error("cannot create the frame timeline's queries");
    for (auto& query : frame.timestamps) {
      if (FAILED(device->CreateQuery(&TIMESTAMP, &query))) throw std::runtime_error("cannot create the frame timeline's queries");
    }
  }
  state.presents = 0u;
  state.directory = directory;
  state.path.clear();
  state.status = "Recording";
  active.store(true, std::memory_order_release);
}

// Ends the start timestamp of a list about to execute on the immediate context,
// and returns the end timestamp to end after it.
inline ID3D11Query* BeginList(ID3D11DeviceContext* context) {
  if (!active.load(std::memory_order_acquire) || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return nullptr;
  const std::scoped_lock lock(state.mutex);
  if (state.presents == 0u || state.presents > state.frames.size()) return nullptr;
  auto& frame = state.frames[state.presents - 1u];
  if (frame.lists == MAX_LISTS) return nullptr;
  const uint32_t index = (++frame.lists) * 2u;
  context->End(frame.timestamps[index].Get());
  return frame.timestamps[index + 1u].Get();
}

inline void Present(ID3D11DeviceContext* context) {
  if (!active.load(std::memory_order_acquire)) return;
  const std::scoped_lock lock(state.mutex);
  if (state.presents != 0u && state.presents <= state.frames.size()) {
    context->End(state.frames[state.presents - 1u].timestamps[1].Get());
    context->End(state.frames[state.presents - 1u].disjoint.Get());
  }
  if (++state.presents <= state.frames.size()) {
    context->Begin(state.frames[state.presents - 1u].disjoint.Get());
    context->End(state.frames[state.presents - 1u].timestamps[0].Get());
    return;
  }
  if (state.presents < state.frames.size() + READ_DELAY) return;
  nlohmann::json report = {{"process", GetCurrentProcessId()}, {"note", "Milliseconds from each Present: the frame's length, then the start and length of each command list executed on the immediate context."}, {"frames", nlohmann::json::array()}};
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
    report["frames"].push_back({{"ms", milliseconds(ticks[0], ticks[1])}, {"lists", std::move(lists)}});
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
}

inline nlohmann::json Status() {
  const std::scoped_lock lock(state.mutex);
  return {{"active", active.load(std::memory_order_relaxed)}, {"status", state.status}, {"path", state.path}};
}

}  // namespace mgsv_probe::frame_timeline

#endif  // MGSV_LIGHTING_PROBE_FRAME_TIMELINE_HPP_
