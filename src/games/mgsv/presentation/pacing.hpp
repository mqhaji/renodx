/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_PACING_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_PACING_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>

#include <d3d11_4.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

// While Reflex is on, holds each frame's start from when the GPU finishes the
// frames before, on both devices; the driver's sleep sees only one of them
// (presentation/README.md). At frame N's start, N-2 is on the GPU and N-1 is
// still to be submitted, so the hold runs from N-3's completion.
namespace mgsv::presentation::pacing {

inline std::atomic<double> last_gpu_frame_us = 0.0;
inline std::atomic<double> last_to_present_us = 0.0;

namespace internal {

inline int64_t Now() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A frame's fence point, when its Present started and when the GPU finished it.
struct Record {
  uint32_t frame = 0u;
  uint64_t value = 0u;
  int64_t present = 0;
  int64_t completed = 0;
};

struct State {
  std::shared_mutex mutex;
  ID3D11Device* device = nullptr;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context;
  Microsoft::WRL::ComPtr<ID3D11Fence> fence;
  uint64_t value = 0u;
  bool failed = false;
  // By frame number.
  std::array<Record, 8> records = {};
  // The thread that times completions, woken once for each signal.
  HANDLE signaled = nullptr;
  HANDLE quit = nullptr;
  HANDLE thread = nullptr;
};
static State state;

// The main thread's: the frames' starts, its wait handles and the estimates.
struct Hold {
  std::array<std::pair<uint32_t, int64_t>, 8> starts = {};
  HANDLE completion = nullptr;
  HANDLE timer = nullptr;
  double gpu_frame = 0.0;
  double to_present = 0.0;
};
static Hold hold;

// Times each fence point's completion, in order, so that the main thread
// knows when a frame finished also when it was not waiting for it.
static DWORD WINAPI TimeCompletions(void* /*parameter*/) {
  HANDLE completion = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Microsoft::WRL::ComPtr<ID3D11Fence> timed;
  uint64_t timed_value = 0u;
  const std::array<HANDLE, 2> wake = {state.quit, state.signaled};
  bool running = completion != nullptr;
  while (running && WaitForMultipleObjects(2u, wake.data(), FALSE, INFINITE) == WAIT_OBJECT_0 + 1u) {
    Microsoft::WRL::ComPtr<ID3D11Fence> fence;
    uint64_t value = 0u;
    {
      const std::shared_lock lock(state.mutex);
      fence = state.fence;
      value = state.value;
    }
    if (fence != timed) {
      timed = fence;
      timed_value = 0u;
    }
    while (running && timed != nullptr && timed_value < value) {
      ++timed_value;
      if (FAILED(timed->SetEventOnCompletion(timed_value, completion))) break;
      const std::array<HANDLE, 2> done = {state.quit, completion};
      running = WaitForMultipleObjects(2u, done.data(), FALSE, INFINITE) == WAIT_OBJECT_0 + 1u;
      const int64_t completed = Now();
      const std::unique_lock lock(state.mutex);
      for (auto& record : state.records) {
        if (state.fence == timed && record.value == timed_value) {
          record.completed = completed;
        }
      }
    }
  }
  if (completion != nullptr) {
    CloseHandle(completion);
  }
  return 0u;
}

}  // namespace internal

// On the presenting thread, as the frame's last D3D11 work is submitted.
inline void Signal(ID3D11DeviceContext* immediate, uint32_t frame) {
  if (frame == 0u) return;
  auto& state = internal::state;
  const std::unique_lock lock(state.mutex);
  if (state.failed) return;
  ID3D11Device* device = nullptr;
  immediate->GetDevice(&device);
  device->Release();
  if (state.fence == nullptr || state.device != device) {
    Microsoft::WRL::ComPtr<ID3D11Device5> device5;
    state.context.Reset();
    state.fence.Reset();
    HRESULT result = device->QueryInterface(IID_PPV_ARGS(&device5));
    if (SUCCEEDED(result)) {
      result = immediate->QueryInterface(IID_PPV_ARGS(&state.context));
    }
    if (SUCCEEDED(result)) {
      result = device5->CreateFence(0u, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&state.fence));
    }
    if (SUCCEEDED(result) && state.thread == nullptr) {
      state.signaled = CreateSemaphoreW(nullptr, 0, std::numeric_limits<LONG>::max(), nullptr);
      state.quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (state.signaled != nullptr && state.quit != nullptr) {
        state.thread = CreateThread(nullptr, 0u, internal::TimeCompletions, nullptr, 0u, nullptr);
      }
      if (state.thread == nullptr) {
        result = HRESULT_FROM_WIN32(GetLastError());
      }
    }
    if (FAILED(result)) {
      state.failed = true;
      state.fence.Reset();
      reshade::log::message(reshade::log::level::warning, ("MgsvPacing: Reflex sees only one device's work: no D3D11 fence or timing thread, HRESULT " + std::to_string(result)).c_str());
      return;
    }
    state.device = device;
    state.value = 0u;
    state.records = {};
  }
  if (FAILED(state.context->Signal(state.fence.Get(), state.value + 1u))) return;
  ++state.value;
  state.records[frame % state.records.size()] = {.frame = frame, .value = state.value, .present = internal::Now()};
  ReleaseSemaphore(state.signaled, 1, nullptr);
}

// On the main thread at frame `frame`'s start, before Reflex's sleep.
inline void Wait(uint32_t frame, bool on) {
  auto& hold = internal::hold;
  const auto slot = [](uint32_t frame) { return frame % internal::state.records.size(); };
  if (on && hold.completion == nullptr) {
    hold.completion = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    hold.timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  }
  if (!on || frame < 4u || hold.completion == nullptr || hold.timer == nullptr) {
    hold.gpu_frame = 0.0;
    hold.to_present = 0.0;
    if (!on && hold.completion != nullptr) {
      CloseHandle(std::exchange(hold.completion, nullptr));
    }
    if (!on && hold.timer != nullptr) {
      CloseHandle(std::exchange(hold.timer, nullptr));
    }
  } else {
    Microsoft::WRL::ComPtr<ID3D11Fence> fence;
    internal::Record done;
    internal::Record before;
    internal::Record last;
    {
      const std::shared_lock lock(internal::state.mutex);
      fence = internal::state.fence;
      done = internal::state.records[slot(frame - 3u)];
      before = internal::state.records[slot(frame - 4u)];
      last = internal::state.records[slot(frame - 2u)];
    }
    // Where the GPU is the limit, frame - 3 is still running.
    if (fence != nullptr && done.frame == frame - 3u && done.completed == 0 && fence->GetCompletedValue() < done.value
        && SUCCEEDED(fence->SetEventOnCompletion(done.value, hold.completion)) && WaitForSingleObject(hold.completion, 200u) == WAIT_OBJECT_0) {
      done.completed = internal::Now();
    }
    if (done.frame == frame - 3u && done.completed != 0) {
      const auto blend = [](double* estimate, int64_t sample) {
        *estimate = (*estimate == 0.0 ? static_cast<double>(sample) : (*estimate * 0.8) + (static_cast<double>(sample) * 0.2));
      };
      if (before.frame == frame - 4u && before.completed != 0 && done.completed > before.completed) {
        blend(&hold.gpu_frame, done.completed - before.completed);
      }
      // From the last frame's start to the Present it led to.
      if (const auto& start = hold.starts[slot(frame - 1u)]; last.frame == frame - 2u && start.first == frame - 1u && last.present > start.second) {
        blend(&hold.to_present, last.present - start.second);
      }
      // N-1 reaches the GPU a margin before N-2 finishes, so the GPU does not
      // idle when a frame comes early.
      const double margin = 1000.0 + (hold.gpu_frame * 0.05);
      const double wait = std::min(static_cast<double>(done.completed - internal::Now()) + hold.gpu_frame - hold.to_present - margin, 100000.0);
      if (hold.gpu_frame > 0.0 && hold.to_present > 0.0 && wait > 0.0) {
        const LARGE_INTEGER due = {.QuadPart = -static_cast<LONGLONG>(wait * 10.0)};
        if (SetWaitableTimer(hold.timer, &due, 0, nullptr, nullptr, FALSE) != FALSE) {
          WaitForSingleObject(hold.timer, INFINITE);
        }
      }
      last_gpu_frame_us.store(hold.gpu_frame, std::memory_order_relaxed);
      last_to_present_us.store(hold.to_present, std::memory_order_relaxed);
    }
  }
  hold.starts[slot(frame)] = {frame, internal::Now()};
}

// Before the device that presents is released.
inline void Stop() {
  auto& state = internal::state;
  HANDLE thread = nullptr;
  {
    const std::unique_lock lock(state.mutex);
    thread = std::exchange(state.thread, nullptr);
    if (state.quit != nullptr) {
      SetEvent(state.quit);
    }
  }
  if (thread != nullptr) {
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
  }
  const std::unique_lock lock(state.mutex);
  for (HANDLE* handle : {&state.quit, &state.signaled}) {
    if (*handle != nullptr) {
      CloseHandle(std::exchange(*handle, nullptr));
    }
  }
  state.fence.Reset();
  state.context.Reset();
  state.device = nullptr;
  state.value = 0u;
  state.failed = false;
  state.records = {};
}

}  // namespace mgsv::presentation::pacing

#endif  // RENODX_GAMES_MGSV_PRESENTATION_PACING_HPP_
