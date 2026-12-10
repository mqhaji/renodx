// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_PLUGIN_SCOPE_HPP_
#define MGSV_LIGHTING_PROBE_PLUGIN_SCOPE_HPP_

#include <libloaderapi.h>
#include <processthreadsapi.h>
#include <profileapi.h>
#include <winnt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include "../../utils/detour.hpp"
#include "../mgsv/engine/views.hpp"
#include "lighting_controls.hpp"
#include "native_ownership.hpp"

#include <nlohmann/json.hpp>

// Observes which engine render plugin is running. RenderPlugin::_Exec runs one
// plugin instance: PreExec, MainExec, its children, PostExec, then its last
// slot. A thread-local stack of instance names gives the plugin that recorded
// each inline draw and branched each job, so job-tree owners can be observed
// instead of matched by order and shaders.
namespace mgsv_probe::plugin_scope {

namespace native = native_ownership;
namespace views = mgsv::engine::views;
inline constexpr uintptr_t EXEC_RVA = 0x1BED80u;
// The instance name is a SharedString at +0x40. SharedString::CString
// (0x141B3A040) reads it as two dereferences, as _Exec does before PreExec.
inline constexpr uintptr_t NAME_OFFSET = 0x40u;
inline constexpr size_t MAX_DEPTH = 16u;
inline constexpr std::array<uint8_t, 20> EXEC_BYTES = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10,
                                                      0x48, 0x89, 0x7c, 0x24, 0x18, 0x4c, 0x89, 0x74, 0x24, 0x20};
using Exec = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t);
static Exec exec = nullptr;
static std::shared_mutex install_mutex;
static std::string status = "Plugin scope hooks unavailable";
static bool installed = false;

struct Frame {
  const char* name = nullptr;
  uintptr_t plugin = 0u;
  uintptr_t viewport = 0u;
};
static thread_local std::array<Frame, MAX_DEPTH> stack = {};
static thread_local size_t depth = 0u;

// One enter or exit of a plugin, ordered with the ownership events.
struct Mark {
  uint64_t sequence = 0u;
  // QueryPerformanceCounter at the mark: CPU time inside a plugin on its thread.
  int64_t tick = 0;
  uint32_t thread = 0u;
  bool enter = false;
  std::string name;
  size_t depth = 0u;
  uintptr_t plugin = 0u;
  uintptr_t viewport = 0u;
  // Timing only: a native job event (branch, worker, end_worker) with its
  // objects, and the plugin running on the thread that emitted it.
  const char* event = nullptr;
  uintptr_t subject = 0u;
  uintptr_t related = 0u;
};
// Marks belong to the ownership session they were recorded in.
struct Marks {
  std::mutex mutex;
  uint64_t capture = 0u;
  std::vector<Mark> marks;
};
static Marks marks;

// Lightweight CPU timing: plugin and Present marks only, with no ownership
// capture or inventory, so per-plugin build time is close to the real cost.
struct Timing {
  std::mutex mutex;
  bool requested = false;
  uint32_t frames = 0u;
  uint32_t presents = 0u;
  uint64_t sequence = 0u;
  std::vector<Mark> marks;
  std::filesystem::path directory;
  std::string status = "Idle";
  std::string path;
  bool job_events = false;
};
static Timing timing;
static std::atomic<bool> timing_active = false;

// Worker jobs record most light and shadow draws off the build thread. Their
// begin and end, joined to the plugin that branched them, give that plugin's
// recording time on workers.
inline void OnTimingEvent(const views::Event& event) {
  if (event.kind != views::Kind::BRANCH && event.kind != views::Kind::WORKER_BRANCH && event.kind != views::Kind::WORKER
      && event.kind != views::Kind::END_WORKER) return;
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  const char* plugin = depth != 0u && stack[depth - 1u].name != nullptr ? stack[depth - 1u].name : "";
  const std::unique_lock lock(timing.mutex);
  if (!timing_active.load(std::memory_order_relaxed) || timing.marks.size() >= 1u << 20u) return;
  timing.marks.push_back({.sequence = ++timing.sequence, .tick = now.QuadPart, .thread = GetCurrentThreadId(), .name = plugin, .event = views::KIND_NAMES[static_cast<size_t>(event.kind)], .subject = event.subject, .related = event.related});
}

inline void RecordTiming(bool enter, const char* name, size_t level) {
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  const std::unique_lock lock(timing.mutex);
  if (!timing_active.load(std::memory_order_relaxed) || timing.marks.size() >= 1u << 20u) return;
  timing.marks.push_back({.sequence = ++timing.sequence, .tick = now.QuadPart, .thread = GetCurrentThreadId(), .enter = enter, .name = name != nullptr ? name : "", .depth = level});
}

inline bool RequestTiming(uint32_t frames, const std::filesystem::path& directory) {
  const std::unique_lock lock(timing.mutex);
  if (timing.requested || timing_active.load(std::memory_order_relaxed)) return false;
  timing.requested = true;
  timing.frames = frames;
  timing.presents = 0u;
  timing.sequence = 0u;
  timing.marks.clear();
  timing.directory = directory;
  timing.path.clear();
  timing.status = "Waiting for the next Present";
  return true;
}

// Called at every Present: starts a requested window, marks each Present
// inside it, and writes the marks after the requested number of frames.
inline void PresentTiming() {
  if (!timing_active.load(std::memory_order_acquire)) {
    {
      const std::unique_lock lock(timing.mutex);
      if (!timing.requested) return;
      timing.requested = false;
      timing.status = "Recording plugin marks";
      timing_active.store(true, std::memory_order_release);
    }
    // Outside the timing lock, like removal below. Only Present reads this flag.
    timing.job_events = views::SetObserver(nullptr, OnTimingEvent);
  }
  RecordTiming(true, "PRESENT", 0u);
  std::vector<Mark> marks;
  std::filesystem::path directory;
  {
    const std::unique_lock lock(timing.mutex);
    if (++timing.presents <= timing.frames) return;
    timing_active.store(false, std::memory_order_release);
    marks.swap(timing.marks);
    directory = timing.directory;
  }
  // Outside the timing lock: removal waits for callbacks, which take that lock.
  const bool job_events = timing.job_events && views::SetObserver(OnTimingEvent, nullptr);
  LARGE_INTEGER frequency = {};
  QueryPerformanceFrequency(&frequency);
  nlohmann::json report = {{"process", GetCurrentProcessId()}, {"frames", marks.empty() ? 0u : static_cast<uint32_t>(std::ranges::count_if(marks, [](const Mark& mark) { return mark.name == "PRESENT"; })) - 1u},
                           {"note", "Plugin enter and exit marks on every thread, a PRESENT mark at each Present, and native job events (branch, worker_branch, worker, end_worker) with the plugin running on the emitting thread; times are microseconds from the first mark."},
                           {"job_events", job_events}, {"settings", lighting_controls::Settings()}, {"marks", nlohmann::json::array()}};
  const int64_t first = marks.empty() ? 0 : marks.front().tick;
  for (const auto& mark : marks) {
    nlohmann::json entry = {{"kind", mark.event != nullptr ? mark.event : (mark.name == "PRESENT" ? "present" : (mark.enter ? "enter" : "exit"))}, {"sequence", mark.sequence}, {"thread", mark.thread}, {"name", mark.name}, {"depth", mark.depth},
                            {"time_us", frequency.QuadPart != 0 ? static_cast<double>(mark.tick - first) * 1e6 / static_cast<double>(frequency.QuadPart) : 0.0}};
    if (mark.event != nullptr) {
      entry["subject"] = mark.subject;
      entry["related"] = mark.related;
    }
    report["marks"].push_back(std::move(entry));
  }
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  const auto path = directory / ("plugins_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()) + ".json");
  std::ofstream file(path);
  file << report.dump(1);
  const std::unique_lock lock(timing.mutex);
  timing.path = path.string();
  timing.status = file.good() ? "Plugin timing complete" : "Cannot write plugin timing";
}

inline nlohmann::json TimingStatus() {
  const std::unique_lock lock(timing.mutex);
  return {{"active", timing.requested || timing_active.load(std::memory_order_relaxed)}, {"status", timing.status}, {"path", timing.path}};
}

inline const char* NameOf(uintptr_t plugin) {
  const auto* entry = *reinterpret_cast<const char* const* const*>(plugin + NAME_OFFSET);  // NOLINT(performance-no-int-to-ptr)
  return entry != nullptr ? *entry : nullptr;
}

// The running plugins on this thread, outermost first; empty off the build thread.
inline std::string CurrentPath() {
  std::string path;
  for (size_t index = 0u; index < depth; ++index) {
    if (!path.empty()) path += " > ";
    path += stack[index].name != nullptr ? stack[index].name : "?";
  }
  return path;
}

inline void Record(bool enter, const Frame& frame, size_t level) {
  if (timing_active.load(std::memory_order_acquire)) RecordTiming(enter, frame.name, level);
  const auto session = native::current.load(std::memory_order_relaxed);
  if (session == nullptr) return;
  native::Observe(session, [&] {
    uint64_t sequence = 0u;
    {
      // Share the ownership sequence so marks interleave with branch and recording events.
      const std::unique_lock lock(session->mutex);
      if (session->closed) return;
      sequence = ++session->next_id;
    }
    const std::unique_lock lock(marks.mutex);
    if (marks.capture != session->id) {
      marks.capture = session->id;
      marks.marks.clear();
    }
    if (marks.marks.size() >= native::MAX_EVENTS) return;
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    marks.marks.push_back({.sequence = sequence, .tick = now.QuadPart, .thread = GetCurrentThreadId(), .enter = enter, .name = frame.name != nullptr ? frame.name : "", .depth = level, .plugin = frame.plugin, .viewport = frame.viewport});
  });
}

inline void __fastcall ExecHook(uintptr_t plugin, uintptr_t render, uintptr_t viewport) {
  const Frame frame = {.name = NameOf(plugin), .plugin = plugin, .viewport = viewport};
  const bool tracked = depth < MAX_DEPTH;
  if (tracked) stack[depth++] = frame;
  const size_t level = depth;
  Record(true, frame, level);
  exec(plugin, render, viewport);
  Record(false, frame, level);
  if (tracked) --depth;
}

// Copies the marks of one finished ownership capture.
inline std::vector<Mark> Take(uint64_t capture) {
  const std::unique_lock lock(marks.mutex);
  if (marks.capture != capture) return {};
  auto result = std::move(marks.marks);
  marks.marks.clear();
  return result;
}

inline bool Install() {
  const std::unique_lock lock(install_mutex);
  if (installed) return true;
  const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  if (base == nullptr) return false;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (pe->FileHeader.TimeDateStamp != mgsv::engine::IMAGE_TIMESTAMP || pe->OptionalHeader.SizeOfImage != mgsv::engine::IMAGE_SIZE
      || std::memcmp(base + EXEC_RVA, EXEC_BYTES.data(), EXEC_BYTES.size()) != 0) {
    status = "RenderPlugin::_Exec could not be verified";
    return false;
  }
  HMODULE pinned = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&Install), &pinned)
      == FALSE) return false;
  exec = reinterpret_cast<Exec>(reinterpret_cast<uintptr_t>(base) + EXEC_RVA);  // NOLINT(performance-no-int-to-ptr)
  try {
    renodx::utils::detour::Install(std::vector<renodx::utils::detour::Function>{{&exec, ExecHook}});
    installed = true;
    status = "Plugin scope hooks ready";
    return true;
  } catch (const std::exception& error) {
    status = error.what();
    return false;
  }
}

inline std::string ReadStatus() {
  const std::shared_lock lock(install_mutex);
  return status;
}

}  // namespace mgsv_probe::plugin_scope
#endif
