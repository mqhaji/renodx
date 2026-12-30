/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_REFLEX_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_REFLEX_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>

#include <d3d11.h>

#include <include/reshade.hpp>

#include "../engine/game_frame.hpp"
#include "../reconstruction/dlss/sdk/streamline/include/sl.h"
#include "../reconstruction/dlss/sdk/streamline/include/sl_pcl.h"
#include "../reconstruction/dlss/sdk/streamline/include/sl_reflex.h"
#include "../reconstruction/dlss/streamline.hpp"
#include "generation.hpp"
#include "pacing.hpp"
#include "pcl_stats.hpp"

// NVIDIA Reflex. Its sleep holds the main thread back before each frame reads
// input, so the GPU's queue stays short, and markers tell the driver when each
// frame is simulated, recorded, submitted and presented (engine/game_frame.hpp).
// The engine submits and presents a frame early in the next one, so those
// markers carry the number of the frame before. Reflex runs on the device that
// presents: through NVAPI on the game's D3D11 device when the game starts
// without frame generation, and through Streamline when it starts with DLSS
// Frame Generation, which needs Reflex on while it generates. As NVIDIA's
// guides ask, the sleep and markers run also while Reflex is off, and the
// frames answer PC Latency Stats' pings (pcl_stats.hpp without Streamline).
// While Reflex is on, pacing.hpp holds each frame's start for the GPU work the
// driver's sleep does not see.
namespace mgsv::presentation::reflex {

// What the setting asks for: 0 Off, 1 On, 2 On + Boost. Read at each frame's
// start.
inline std::atomic<uint32_t> wanted = 1u;

// Why Reflex does not run on other GPUs; the menu then hides the setting.
inline constexpr const char* NO_NVIDIA = "NVIDIA Reflex needs an NVIDIA GPU and driver.";

// Whether DLSS Frame Generation keeps Reflex on now, which grays the setting:
// Streamline's generator needs it.
inline bool KeptOn() {
  return startup_provider.load(std::memory_order_acquire) == Provider::NVIDIA_DLSS && generate.load(std::memory_order_relaxed)
         && unavailable_reason.load(std::memory_order_acquire) == nullptr;
}

namespace internal {

namespace streamline = reconstruction::dlss::streamline;

// NVAPI's Reflex structures as NVIDIA's nvapi.h (MIT) declares them, under its
// 8-byte packing. Its marker types have the values of sl::PCLMarker.
struct SleepModeParameters {
  uint32_t version = sizeof(SleepModeParameters) | (1u << 16u);
  uint8_t low_latency = 0u;
  uint8_t boost = 0u;
  uint32_t minimum_interval_us = 0u;
  uint8_t use_markers_to_optimize = 0u;
  uint8_t use_minimum_queue_time = 0u;
  std::array<uint8_t, 30> reserved = {};
};
static_assert(sizeof(SleepModeParameters) == 44u);
struct MarkerParameters {
  uint32_t version = sizeof(MarkerParameters) | (1u << 16u);
  uint64_t frame = 0u;
  uint32_t marker = 0u;
  uint64_t reserved0 = 0u;
  std::array<uint8_t, 56> reserved = {};
};
static_assert(sizeof(MarkerParameters) == 88u);

// nvapi_interface.h's identifiers.
inline constexpr uint32_t NVAPI_INITIALIZE = 0x0150E828u;
inline constexpr uint32_t NVAPI_D3D_SET_SLEEP_MODE = 0xAC1CA9E0u;
inline constexpr uint32_t NVAPI_D3D_SLEEP = 0x852CD1D2u;
inline constexpr uint32_t NVAPI_D3D_SET_LATENCY_MARKER = 0xD9984C05u;
using QueryInterface = void*(__cdecl*)(uint32_t id);
using Initialize = int(__cdecl*)();
using SetSleepMode = int(__cdecl*)(IUnknown* device, SleepModeParameters* parameters);
using Sleep = int(__cdecl*)(IUnknown* device);
using SetLatencyMarker = int(__cdecl*)(IUnknown* device, MarkerParameters* parameters);

enum class Backend : uint8_t {
  NONE,
  NVAPI,
  STREAMLINE,
};

inline constexpr uint32_t NO_MODE = ~0u;

struct State {
  std::shared_mutex mutex;
  Backend backend = Backend::NONE;
  // NVAPI's: the game's D3D11 device.
  ID3D11Device* device = nullptr;
  SetSleepMode set_sleep_mode = nullptr;
  Sleep sleep = nullptr;
  SetLatencyMarker set_latency_marker = nullptr;
  // Streamline's.
  PFun_slReflexSetOptions* set_options = nullptr;
  PFun_slReflexSleep* streamline_sleep = nullptr;
  PFun_slPCLSetMarker* set_marker = nullptr;
  PFun_slPCLSetOptions* set_pcl_options = nullptr;
  bool low_latency_available = true;
  // The thread that receives PC Latency Stats' pings, which Streamline posts
  // to it.
  HANDLE ping_thread = nullptr;
  DWORD ping_thread_id = 0u;
};
static State state;
// Streamline's ping message.
static std::atomic<UINT> ping_message = 0u;
// The mode the backend runs, written only at a frame's start; NO_MODE until
// set.
static std::atomic<uint32_t> mode = NO_MODE;
// The frame from which Reflex has run without a break; 0 while it is off.
static std::atomic<uint32_t> on_since = 0u;
// Why Reflex stopped for the session, for the menu.
static std::atomic<const char*> failure = nullptr;

inline void Fail(const char* reason, const std::string& detail, reshade::log::level level = reshade::log::level::error) {
  const char* none = nullptr;
  if (failure.compare_exchange_strong(none, reason, std::memory_order_acq_rel)) {
    reshade::log::message(level, ("MgsvReflex: Reflex is off until the game restarts: " + detail).c_str());
  }
}

// Under the shared lock.
inline void Mark(sl::PCLMarker marker, uint32_t frame) {
  if (frame == 0u) return;
  if (state.backend == Backend::NVAPI) {
    // PC Latency Stats run on any GPU, also where Reflex does not. NVAPI
    // loads at the first frame's start.
    pcl_stats::Mark(static_cast<uint32_t>(marker), frame);
    if (state.set_latency_marker == nullptr || failure.load(std::memory_order_relaxed) != nullptr) return;
    MarkerParameters parameters;
    parameters.frame = frame;
    parameters.marker = static_cast<uint32_t>(marker);
    if (const int status = state.set_latency_marker(state.device, &parameters); status != 0) {
      Fail("The NVIDIA driver refused a Reflex marker. Check ReShade.log for the reason.", "NvAPI_D3D_SetLatencyMarker returned " + std::to_string(status) + ".");
    }
  } else if (state.backend == Backend::STREAMLINE && failure.load(std::memory_order_relaxed) == nullptr) {
    streamline::Check(state.set_marker(marker, streamline::Frame(frame)), "Mark a frame's stage for Reflex");
  }
}

// Under the shared lock, around the Present that shows `frame`. The frame's
// submission ends where that Present starts: Kick wakes the presenting thread
// before it returns.
inline void MarkPresent(sl::PCLMarker marker, uint32_t frame) {
  if (marker == sl::PCLMarker::ePresentStart) {
    Mark(sl::PCLMarker::eRenderSubmitEnd, frame);
  }
  Mark(marker, frame);
}

// On the main thread, before the frame reads input.
inline void Start(uint32_t frame) {
  const uint32_t requested = std::min(wanted.load(std::memory_order_relaxed), 2u);
  const uint32_t next = (KeptOn() ? std::max(1u, requested) : requested);
  if (const uint32_t previous = mode.load(std::memory_order_relaxed); next != previous) {
    // Streamline's slReflexSetOptions is not thread safe.
    const std::unique_lock lock(state.mutex);
    if (state.backend == Backend::NVAPI && state.set_sleep_mode == nullptr && failure.load(std::memory_order_relaxed) == nullptr) {
      HMODULE module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      auto* query = (module != nullptr ? reinterpret_cast<QueryInterface>(GetProcAddress(module, "nvapi_QueryInterface")) : nullptr);
      const auto find = [query](uint32_t id) { return (query != nullptr ? query(id) : nullptr); };
      auto* initialize = reinterpret_cast<Initialize>(find(NVAPI_INITIALIZE));
      state.set_sleep_mode = reinterpret_cast<SetSleepMode>(find(NVAPI_D3D_SET_SLEEP_MODE));
      state.sleep = reinterpret_cast<Sleep>(find(NVAPI_D3D_SLEEP));
      state.set_latency_marker = reinterpret_cast<SetLatencyMarker>(find(NVAPI_D3D_SET_LATENCY_MARKER));
      if (initialize == nullptr || state.set_sleep_mode == nullptr || state.sleep == nullptr || state.set_latency_marker == nullptr) {
        // Expected on other GPUs, so not an error.
        Fail(NO_NVIDIA, "nvapi64.dll or its Reflex functions were not found.", reshade::log::level::info);
      } else if (const int status = initialize(); status != 0) {
        Fail("The NVIDIA driver did not start NVAPI. Check ReShade.log for the reason.", "NvAPI_Initialize returned " + std::to_string(status) + ".");
      }
    }
    if (failure.load(std::memory_order_relaxed) == nullptr) {
      if (state.backend == Backend::NVAPI && state.set_sleep_mode != nullptr) {
        SleepModeParameters parameters;
        parameters.low_latency = (next != 0u ? 1u : 0u);
        parameters.boost = (next == 2u ? 1u : 0u);
        if (const int status = state.set_sleep_mode(state.device, &parameters); status != 0) {
          Fail("The NVIDIA driver refused Reflex. Check ReShade.log for the reason.", "NvAPI_D3D_SetSleepMode returned " + std::to_string(status) + ".");
        }
      } else if (state.backend == Backend::STREAMLINE) {
        static constexpr std::array<sl::ReflexMode, 3> MODES = {sl::ReflexMode::eOff, sl::ReflexMode::eLowLatency, sl::ReflexMode::eLowLatencyWithBoost};
        sl::ReflexOptions options;
        options.mode = MODES[next];
        // Streamline forwards ReflexOptions::idThread to PCL, so preserve the
        // ping thread ID set during UseStreamline() instead of zeroing it.
        options.idThread = state.ping_thread_id;
        if (const sl::Result result = state.set_options(options); result != sl::Result::eOk) {
          Fail("Streamline refused Reflex. Check ReShade.log for the reason.", "slReflexSetOptions returned " + std::to_string(static_cast<int>(result)) + ".");
        }
      }
    }
    mode.store(next, std::memory_order_relaxed);
    if (next == 0u) {
      on_since.store(0u, std::memory_order_release);
    } else if (previous == 0u || previous == NO_MODE) {
      on_since.store(frame, std::memory_order_release);
    }
  }
  {
    const std::shared_lock lock(state.mutex);
    if (state.backend == Backend::NONE) return;
  }
  // Outside the lock: the wait can be long.
  pacing::Wait(frame, next != 0u && failure.load(std::memory_order_relaxed) == nullptr);
  const std::shared_lock lock(state.mutex);
  // NVIDIA's guides ask for the sleep once in every frame, also while Reflex
  // is off.
  if (failure.load(std::memory_order_relaxed) == nullptr) {
    if (state.backend == Backend::NVAPI) {
      if (const int status = state.sleep(state.device); status != 0) {
        Fail("The NVIDIA driver refused Reflex's sleep. Check ReShade.log for the reason.", "NvAPI_D3D_Sleep returned " + std::to_string(status) + ".");
      }
    } else if (state.backend == Backend::STREAMLINE) {
      streamline::Check(state.streamline_sleep(streamline::Frame(frame)), "Reflex's sleep");
    }
  }
  // A ping before this frame reads input belongs to this frame.
  pcl_stats::input_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  if (pcl_stats::pinged.exchange(false, std::memory_order_relaxed)) {
    pcl_stats::pings_marked.fetch_add(1u, std::memory_order_relaxed);
    Mark(sl::PCLMarker::ePCLatencyPing, frame);
  }
  Mark(sl::PCLMarker::eSimulationStart, frame);
  // NVIDIA's guide asks for the flash marker at each left click in the game,
  // whether or not the driver shows its flash.
  static bool was_down = false;
  DWORD foreground = 0u;
  GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
  const bool down = foreground == GetCurrentProcessId() && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
  if (down && !was_down) {
    Mark(sl::PCLMarker::eTriggerFlash, frame);
  }
  was_down = down;
}

static DWORD WINAPI ReceivePings(void* /*parameter*/) {
  MSG message;
  while (GetMessageW(&message, nullptr, 0u, 0u) > 0) {
    if (message.message == ping_message.load(std::memory_order_relaxed)) {
      pcl_stats::pings_received.fetch_add(1u, std::memory_order_relaxed);
      pcl_stats::pinged.store(true, std::memory_order_relaxed);
    }
  }
  return 0u;
}

// Runs the call; a failure ends Reflex for the session.
template <typename Call>
void Guard(const Call& call) {
  try {
    call();
  } catch (const std::exception& error) {
    Fail("Reflex stopped after an error. Check ReShade.log for the reason, then restart the game.", error.what());
  }
}

// The game's own Present, when Reflex runs through NVAPI. Snapshot the
// submitted frame across PresentStart and PresentEnd so a concurrent Kick
// cannot advance the frame ID between the two markers.
inline thread_local uint32_t nvapi_present_frame = 0u;

static void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* swapchain, const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const std::shared_lock lock(state.mutex);
  if (state.backend != Backend::NVAPI || reinterpret_cast<ID3D11Device*>(swapchain->get_device()->get_native()) != state.device) return;  // NOLINT(performance-no-int-to-ptr)
  nvapi_present_frame = engine::game_frame::Submitted();
  ID3D11DeviceContext* immediate = nullptr;
  state.device->GetImmediateContext(&immediate);
  pacing::Signal(immediate, nvapi_present_frame);
  immediate->Release();
  MarkPresent(sl::PCLMarker::ePresentStart, nvapi_present_frame);
}

static void OnFinishPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* swapchain) {
  const std::shared_lock lock(state.mutex);
  if (state.backend != Backend::NVAPI || reinterpret_cast<ID3D11Device*>(swapchain->get_device()->get_native()) != state.device) return;  // NOLINT(performance-no-int-to-ptr)
  MarkPresent(sl::PCLMarker::ePresentEnd, nvapi_present_frame);
}

}  // namespace internal

// Whether Reflex ran from the start of `frame` on. DLSS Frame Generation
// reports an error for a frame that started without it.
inline bool RanFor(uint32_t frame) {
  const uint32_t since = internal::on_since.load(std::memory_order_acquire);
  return since != 0u && frame >= since && internal::failure.load(std::memory_order_acquire) == nullptr;
}

// Why the setting has no effect, for the menu; nullptr while it has.
inline const char* UnavailableReason() {
  if (const char* reason = internal::failure.load(std::memory_order_acquire); reason != nullptr) return reason;
  const Provider started = startup_provider.load(std::memory_order_acquire);
  if (started == Provider::AMD_FSR) return "NVIDIA Reflex does not run with AMD FSR frame generation. Set Frame Generation to Off or NVIDIA DLSS, then restart the game.";
  if (started == Provider::INTEL_XESS) return "NVIDIA Reflex does not run with Intel XeSS frame generation (Intel XeLL is used instead). Set Frame Generation to Off or NVIDIA DLSS, then restart the game.";
  if (!engine::game_frame::Installed()) return "NVIDIA Reflex needs the engine's frame hooks, which are not installed. Check ReShade.log for the reason.";
  const std::shared_lock lock(internal::state.mutex);
  if (started == Provider::NVIDIA_DLSS && internal::state.backend != internal::Backend::STREAMLINE) return "NVIDIA Reflex runs through Streamline, which is not running. Check ReShade.log for the reason.";
  if (!internal::state.low_latency_available) return "This GPU or driver does not run NVIDIA Reflex.";
  return nullptr;
}

// engine::game_frame's callback.
inline void OnStage(engine::game_frame::Stage stage, uint32_t frame) {
  internal::Guard([stage, frame] {
    if (stage == engine::game_frame::Stage::START) {
      internal::Start(frame);
      return;
    }
    const std::shared_lock lock(internal::state.mutex);
    if (stage == engine::game_frame::Stage::BUILD_END) {
      internal::Mark(sl::PCLMarker::eSimulationEnd, frame);
    } else if (stage == engine::game_frame::Stage::KICK) {
      internal::Mark(sl::PCLMarker::eRenderSubmitStart, frame);
    }
  });
}

// Around the Present of Streamline's swap chain.
inline void MarkPresent(sl::PCLMarker marker, uint32_t frame) {
  internal::Guard([marker, frame] {
    const std::shared_lock lock(internal::state.mutex);
    if (internal::state.backend == internal::Backend::STREAMLINE) {
      internal::MarkPresent(marker, frame);
    }
  });
}

// When the game presents through its D3D11 device, which happens when it
// starts without frame generation. Repeated calls are harmless.
inline void UseDevice(ID3D11Device* device) {
  if (startup_provider.load(std::memory_order_acquire) != Provider::OFF) return;
  const std::unique_lock lock(internal::state.mutex);
  if (internal::state.backend != internal::Backend::NONE) return;
  internal::state.backend = internal::Backend::NVAPI;
  internal::state.device = device;
  internal::mode.store(internal::NO_MODE, std::memory_order_relaxed);
  pcl_stats::Start();
}

// After Streamline has started with Reflex and PCL. Throws when Streamline
// lacks their functions.
inline void UseStreamline() {
  const std::unique_lock lock(internal::state.mutex);
  PFun_slReflexGetState* get_state = nullptr;
  PFun_slPCLGetState* get_pcl_state = nullptr;
  internal::streamline::FindFeatureFunction(&get_state, sl::kFeatureReflex, "slReflexGetState");
  internal::streamline::FindFeatureFunction(&internal::state.set_options, sl::kFeatureReflex, "slReflexSetOptions");
  internal::streamline::FindFeatureFunction(&internal::state.streamline_sleep, sl::kFeatureReflex, "slReflexSleep");
  internal::streamline::FindFeatureFunction(&get_pcl_state, sl::kFeaturePCL, "slPCLGetState");
  internal::streamline::FindFeatureFunction(&internal::state.set_pcl_options, sl::kFeaturePCL, "slPCLSetOptions");
  internal::streamline::FindFeatureFunction(&internal::state.set_marker, sl::kFeaturePCL, "slPCLSetMarker");
  // NVIDIA's guide asks to disable the setting where Reflex is unavailable,
  // and to make the same calls there.
  sl::ReflexState reflex_state;
  internal::streamline::Check(get_state(reflex_state), "Get Reflex's state");
  internal::state.low_latency_available = reflex_state.lowLatencyAvailable;
  sl::PCLState pcl_state;
  internal::streamline::Check(get_pcl_state(pcl_state), "Get PC Latency Stats' state");
  internal::ping_message.store(pcl_state.statsWindowMessage, std::memory_order_relaxed);
  if (internal::state.ping_thread == nullptr) {
    internal::state.ping_thread = CreateThread(nullptr, 0u, internal::ReceivePings, nullptr, 0u, &internal::state.ping_thread_id);
    if (internal::state.ping_thread == nullptr) throw std::runtime_error("The thread for PC Latency Stats' pings could not start");
  }
  sl::PCLOptions pcl_options;
  pcl_options.idThread = internal::state.ping_thread_id;
  internal::streamline::Check(internal::state.set_pcl_options(pcl_options), "Set PC Latency Stats' options");
  internal::state.backend = internal::Backend::STREAMLINE;
  internal::mode.store(internal::NO_MODE, std::memory_order_relaxed);
  internal::on_since.store(0u, std::memory_order_release);
}

// Before the device that presents, or Streamline, is released.
inline void Stop() {
  const std::unique_lock lock(internal::state.mutex);
  if (internal::state.ping_thread != nullptr) {
    if (internal::state.set_pcl_options != nullptr) {
      static_cast<void>(internal::state.set_pcl_options(sl::PCLOptions()));
    }
    // The post fails until the thread's first GetMessageW makes its queue.
    while (PostThreadMessageW(internal::state.ping_thread_id, WM_QUIT, 0u, 0u) == FALSE && WaitForSingleObject(internal::state.ping_thread, 1u) == WAIT_TIMEOUT) {
    }
    WaitForSingleObject(internal::state.ping_thread, INFINITE);
    CloseHandle(internal::state.ping_thread);
    internal::state.ping_thread = nullptr;
    internal::state.ping_thread_id = 0u;
  }
  if (internal::state.backend == internal::Backend::NVAPI) {
    pcl_stats::Stop();
  }
  pacing::Stop();
  internal::state.backend = internal::Backend::NONE;
  internal::state.device = nullptr;
  internal::state.set_options = nullptr;
  internal::state.streamline_sleep = nullptr;
  internal::state.set_marker = nullptr;
  internal::state.set_pcl_options = nullptr;
  internal::state.low_latency_available = true;
  pcl_stats::pinged.store(false, std::memory_order_relaxed);
  internal::mode.store(internal::NO_MODE, std::memory_order_relaxed);
  internal::on_since.store(0u, std::memory_order_release);
}

inline void ReadTelemetry(uint32_t* backend, uint32_t* active_mode, bool* low_latency_available, uint32_t* on_since) {
  const std::shared_lock lock(internal::state.mutex);
  if (backend != nullptr) *backend = static_cast<uint32_t>(internal::state.backend);
  if (active_mode != nullptr) *active_mode = internal::mode.load(std::memory_order_relaxed);
  if (low_latency_available != nullptr) *low_latency_available = internal::state.low_latency_available;
  if (on_since != nullptr) *on_since = internal::on_since.load(std::memory_order_relaxed);
}

inline void Use(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
      reshade::register_event<reshade::addon_event::finish_present>(internal::OnFinishPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
      reshade::unregister_event<reshade::addon_event::finish_present>(internal::OnFinishPresent);
      break;
    default:
      break;
  }
}

}  // namespace mgsv::presentation::reflex

#endif  // RENODX_GAMES_MGSV_PRESENTATION_REFLEX_HPP_
