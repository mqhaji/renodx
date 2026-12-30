/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_PCL_STATS_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_PCL_STATS_HPP_

#include <windows.h>

#include <evntrace.h>
#include <TraceLoggingProvider.h>

#include <atomic>
#include <cstdint>
#include <random>

// NVIDIA's PC Latency Stats, for the frames Reflex runs through NVAPI. Tools
// that measure the time from input to display (FrameView, NVIDIA's overlay,
// the Reflex Test Utility) read these events on any GPU: the frames' markers,
// and pings, each standing for an input that the next frame to start reads.
// Through Streamline, its PCL plugin writes the same events.
namespace mgsv::presentation::pcl_stats {

// The provider the tools listen to, under the name and GUID they expect.
TRACELOGGING_DEFINE_PROVIDER_STORAGE(provider_storage, "PCLStatsTraceLoggingProvider", (0x0d216f06, 0x82a6, 0x4d49, 0xbc, 0x4f, 0x8f, 0x38, 0xae, 0x56, 0xef, 0xab));
inline const TraceLoggingHProvider PROVIDER = &provider_storage;

// Whether a ping came since the last frame's start; also set by the thread
// that receives Streamline's pings.
inline std::atomic<bool> pinged = false;
inline std::atomic<uint64_t> pings_received = 0u;
inline std::atomic<uint64_t> pings_marked = 0u;

// The thread that reads the input a ping stands for: the engine's main thread.
inline std::atomic<DWORD> input_thread = 0u;

namespace internal {

struct State {
  std::atomic<bool> listened = false;
  HANDLE quit = nullptr;
  HANDLE thread = nullptr;
};
static State state;

static void WINAPI OnControl(LPCGUID /*source*/, ULONG code, UCHAR /*level*/, ULONGLONG /*any*/, ULONGLONG /*all*/, PEVENT_FILTER_DESCRIPTOR /*filter*/, PVOID /*context*/) {
  if (code == EVENT_CONTROL_CODE_ENABLE_PROVIDER) {
    state.listened.store(true, std::memory_order_relaxed);
  } else if (code == EVENT_CONTROL_CODE_DISABLE_PROVIDER) {
    state.listened.store(false, std::memory_order_relaxed);
  } else if (code == EVENT_CONTROL_CODE_CAPTURE_STATE) {
    TraceLoggingWrite(PROVIDER, "PCLStatsFlags", TraceLoggingUInt32(0u, "Flags"));
  }
}

// A ping every 100 to 300 ms while a tool listens and the game is in front.
static DWORD WINAPI SendPings(void* /*parameter*/) {
  std::minstd_rand random(GetCurrentThreadId());
  std::uniform_int_distribution<DWORD> interval(100u, 300u);
  while (WaitForSingleObject(state.quit, interval(random)) == WAIT_TIMEOUT) {
    if (!state.listened.load(std::memory_order_relaxed)) continue;
    DWORD process = 0u;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    if (process != GetCurrentProcessId()) continue;
    TraceLoggingWrite(PROVIDER, "PCLStatsInput", TraceLoggingUInt32(input_thread.load(std::memory_order_relaxed), "IdThread"));
    pings_received.fetch_add(1u, std::memory_order_relaxed);
    pinged.store(true, std::memory_order_relaxed);
  }
  return 0u;
}

}  // namespace internal

// Repeated calls are harmless.
inline void Start() {
  if (internal::state.quit != nullptr) return;
  internal::state.quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (internal::state.quit == nullptr) return;
  TraceLoggingRegisterEx(PROVIDER, internal::OnControl, nullptr);
  TraceLoggingWrite(PROVIDER, "PCLStatsInit");
  internal::state.thread = CreateThread(nullptr, 0u, internal::SendPings, nullptr, 0u, nullptr);
}

inline void Mark(uint32_t marker, uint64_t frame) {
  if (internal::state.quit == nullptr) return;
  TraceLoggingWrite(PROVIDER, "PCLStatsEvent", TraceLoggingUInt32(marker, "Marker"), TraceLoggingUInt64(frame, "FrameID"));
}

inline void Stop() {
  if (internal::state.quit == nullptr) return;
  SetEvent(internal::state.quit);
  if (internal::state.thread != nullptr) {
    WaitForSingleObject(internal::state.thread, INFINITE);
    CloseHandle(internal::state.thread);
    internal::state.thread = nullptr;
  }
  TraceLoggingWrite(PROVIDER, "PCLStatsShutdown");
  TraceLoggingUnregister(PROVIDER);
  CloseHandle(internal::state.quit);
  internal::state.quit = nullptr;
  internal::state.listened.store(false, std::memory_order_relaxed);
}

}  // namespace mgsv::presentation::pcl_stats

#endif  // RENODX_GAMES_MGSV_PRESENTATION_PCL_STATS_HPP_
