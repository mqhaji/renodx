// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_FRAME_STATE_HPP_
#define RENODX_GAMES_MGSV_ENGINE_FRAME_STATE_HPP_

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <system_error>
#include <utility>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// Unified engine cut and frame state sampled from the game's own camera cut,
// active camera, loading, title, cutscene, fade, pause, location and mission
// fields. Drives temporal history resets across reconstruction, NRD, frame
// generation, volumetric fog and the water panorama.
namespace mgsv::engine::frame_state {

inline constexpr std::array REQUIRED_ENTRIES = {
    Entry::GET_MAIN_VIEWPORT,
    Entry::VIEWPORT_COMPUTE_PERSPECTIVE_PROJECTION,
    Entry::CAMERA_SELECTOR_ACT,
    Entry::CAMERA_SELECTOR_GET_LATEST_ACTIVE_CAMERA,
    Entry::GAME_STATUS_CHECK,
    Entry::GAME_STATUS_TABLE,
    Entry::PAUSE_SYSTEM_GET,
    Entry::PAUSE_SYSTEM,
    Entry::PAUSE_SYSTEM_REBUILD,
    Entry::FADE_IO_GET_INSTANCE,
    Entry::FADE_IO_SINGLETON,
    Entry::FADE_IO_UPDATE,
    Entry::SCRIPT_VARS_GET,
    Entry::SCRIPT_VARS,
    Entry::SEND_LOCATION_AND_MISSION_CODE,
};
inline constexpr std::array REQUIRED_FIELDS = {
    Field::VIEWPORT_CAMERA,
    Field::CAMERA_FLAGS,
    Field::CAMERA_FLAG_CUT,
    Field::CAMERA_SELECTOR_ACTIVE_CAMERA,
    Field::GAME_STATUS_STRIDE,
    Field::PAUSE_SYSTEM_MASK,
    Field::FADE_IO_STATE,
    Field::SCRIPT_VARS_LOCATION,
    Field::SCRIPT_VARS_MISSION,
};
inline constexpr Requirement REQUIREMENT = {
    .feature = "Unified engine cut and frame state",
    .entries = REQUIRED_ENTRIES,
    .fields = REQUIRED_FIELDS,
};

inline constexpr uint32_t STATUS_BLACK_LOADING = 0x18u;
inline constexpr uint32_t STATUS_STAGE_LOAD_LATE = 0x19u;
inline constexpr uint32_t STATUS_TITLE_SCREEN = 0x1Du;
inline constexpr uint32_t STATUS_DEMO_CAMERA = 0x1Eu;
inline constexpr uint32_t STATUS_STOP_FOR_DEMO = 0x20u;
inline constexpr uint8_t FADE_HELD_BLACK = 3u;

struct Snapshot {
  bool valid = false;
  bool camera_cut = false;
  bool loading = false;
  bool title_screen = false;
  bool demo_camera = false;
  bool faded_out = false;
  uint8_t fade_state = 0u;
  uint32_t pause_mask = 0u;
  uint16_t location = 0u;
  uint16_t mission = 0u;
  uintptr_t active_camera = 0u;
  uint64_t cut_generation = 0u;
  const char* last_cut_reason = nullptr;
};

namespace internal {

using ComputePerspectiveProjection = void(__fastcall*)(void* viewport, uint8_t update_previous);
using CameraSelectorAct = void(__fastcall*)(void* selector);
using GetMainViewport = void*(__fastcall*)();

struct State {
  std::shared_mutex mutex;
  Snapshot snapshot;
  bool camera_cut_pending = false;
  bool camera_cut_seen_this_frame = false;
  uintptr_t latest_active_camera = 0u;
};

struct HookState {
  std::shared_mutex mutex;
  ComputePerspectiveProjection compute_perspective_projection = nullptr;
  CameraSelectorAct camera_selector_act = nullptr;
  GetMainViewport get_main_viewport = nullptr;
  const uint8_t* game_status_table = nullptr;
  const uint8_t* pause_system = nullptr;
  const uint8_t* const* fade_singleton = nullptr;
  const uint8_t* const* script_vars = nullptr;
  bool installed = false;
  bool logged_failure = false;
};

static State state;
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;

struct CallScope {
  CallScope() { calls_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
  ~CallScope() { calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel); }
  CallScope(const CallScope&) = delete;
  CallScope& operator=(const CallScope&) = delete;
};

static void __fastcall HookComputePerspectiveProjection(void* viewport, uint8_t update_previous) {
  const CallScope scope;
  if (viewport != nullptr && hooks.get_main_viewport != nullptr && viewport == hooks.get_main_viewport()) {
    const uint8_t* camera = nullptr;
    std::memcpy(&camera, static_cast<const uint8_t*>(viewport) + Value(Field::VIEWPORT_CAMERA), sizeof(camera));
    if (camera != nullptr) {
      uint32_t flags = 0u;
      std::memcpy(&flags, camera + Value(Field::CAMERA_FLAGS), sizeof(flags));
      if ((flags & Value(Field::CAMERA_FLAG_CUT)) != 0u) {
        const std::unique_lock lock(state.mutex);
        // Apply immediately so consumers inside this frame's build reset on
        // the cut frame itself instead of one frame late.
        if (state.snapshot.valid && !state.camera_cut_seen_this_frame) {
          ++state.snapshot.cut_generation;
          state.snapshot.camera_cut = true;
          state.snapshot.last_cut_reason = "camera cut";
          state.camera_cut_seen_this_frame = true;
        } else if (!state.snapshot.valid) {
          state.camera_cut_pending = true;
        }
      }
    }
  }
  hooks.compute_perspective_projection(viewport, update_previous);
}

static void __fastcall HookCameraSelectorAct(void* selector) {
  const CallScope scope;
  hooks.camera_selector_act(selector);
  if (selector != nullptr) {
    uintptr_t active = 0u;
    std::memcpy(&active, static_cast<const uint8_t*>(selector) + Value(Field::CAMERA_SELECTOR_ACTIVE_CAMERA), sizeof(active));
    const std::unique_lock lock(state.mutex);
    state.latest_active_camera = active;
  }
}

}  // namespace internal

// Samples the engine's status globals and consumes the latest camera cut flag.
// Call once per frame on the main thread before BuildRenderingALL builds views.
inline void Update() {
  const uint8_t* game_status_table = nullptr;
  const uint8_t* pause_system = nullptr;
  const uint8_t* const* fade_singleton = nullptr;
  const uint8_t* const* script_vars = nullptr;
  {
    const std::shared_lock lock(internal::hooks.mutex);
    if (!internal::hooks.installed) return;
    game_status_table = internal::hooks.game_status_table;
    pause_system = internal::hooks.pause_system;
    fade_singleton = internal::hooks.fade_singleton;
    script_vars = internal::hooks.script_vars;
  }
  const auto status_set = [game_status_table](uint32_t index) {
    return game_status_table[index * Value(Field::GAME_STATUS_STRIDE)] != 0u;
  };
  const bool loading = status_set(STATUS_BLACK_LOADING) || status_set(STATUS_STAGE_LOAD_LATE);
  const bool title_screen = status_set(STATUS_TITLE_SCREEN);
  const bool demo_camera = status_set(STATUS_DEMO_CAMERA) || status_set(STATUS_STOP_FOR_DEMO);
  uint32_t pause_mask = 0u;
  std::memcpy(&pause_mask, pause_system + Value(Field::PAUSE_SYSTEM_MASK), sizeof(pause_mask));
  uint8_t fade_state = 0u;
  if (fade_singleton != nullptr) {
    if (const uint8_t* fade = *fade_singleton; fade != nullptr) {
      fade_state = fade[Value(Field::FADE_IO_STATE)];
    }
  }
  const bool faded_out = (fade_state == FADE_HELD_BLACK);
  uint16_t location = 0u;
  uint16_t mission = 0u;
  if (script_vars != nullptr) {
    if (const uint8_t* vars = *script_vars; vars != nullptr) {
      std::memcpy(&location, vars + Value(Field::SCRIPT_VARS_LOCATION), sizeof(location));
      std::memcpy(&mission, vars + Value(Field::SCRIPT_VARS_MISSION), sizeof(mission));
    }
  }

  const std::unique_lock lock(internal::state.mutex);
  const bool camera_cut = std::exchange(internal::state.camera_cut_pending, false);
  const bool camera_cut_seen = std::exchange(internal::state.camera_cut_seen_this_frame, false);
  const uintptr_t active_camera = internal::state.latest_active_camera;
  uint64_t cut_generation = internal::state.snapshot.cut_generation;
  const char* last_cut_reason = internal::state.snapshot.last_cut_reason;
  if (internal::state.snapshot.valid) {
    const Snapshot& previous = internal::state.snapshot;
    const char* cut_reason = nullptr;
    if (camera_cut) {
      cut_reason = "camera cut";
    } else if (!camera_cut_seen && previous.location != 0u && location != 0u && (location != previous.location || mission != previous.mission)) {
      cut_reason = "location or mission changed";
    } else if (loading != previous.loading) {
      cut_reason = "loading transition";
    } else if (previous.faded_out && !faded_out) {
      cut_reason = "faded in from black";
    } else if (title_screen != previous.title_screen) {
      cut_reason = "title screen transition";
    } else if (demo_camera != previous.demo_camera) {
      cut_reason = "cutscene camera transition";
    } else if (previous.active_camera != 0u && active_camera != 0u && active_camera != previous.active_camera) {
      cut_reason = "active camera changed";
    }
    if (cut_reason != nullptr) {
      ++cut_generation;
      last_cut_reason = cut_reason;
    }
  }
  internal::state.snapshot = {
      .valid = true,
      .camera_cut = camera_cut,
      .loading = loading,
      .title_screen = title_screen,
      .demo_camera = demo_camera,
      .faded_out = faded_out,
      .fade_state = fade_state,
      .pause_mask = pause_mask,
      .location = location,
      .mission = mission,
      .active_camera = active_camera,
      .cut_generation = cut_generation,
      .last_cut_reason = last_cut_reason,
  };
}

inline Snapshot Get() {
  const std::shared_lock lock(internal::state.mutex);
  return internal::state.snapshot;
}

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  const auto fail = [](const char* message) {
    if (!internal::hooks.logged_failure) {
      reshade::log::message(reshade::log::level::warning, message);
      internal::hooks.logged_failure = true;
    }
    return false;
  };
  if (!Verified(REQUIREMENT)) {
    return fail("MgsvEngine: the frame state entries or fields did not verify; history resets rely on camera heuristics only.");
  }
  internal::hooks.get_main_viewport = reinterpret_cast<internal::GetMainViewport>(Address(Entry::GET_MAIN_VIEWPORT));
  internal::hooks.compute_perspective_projection =
      reinterpret_cast<internal::ComputePerspectiveProjection>(Address(Entry::VIEWPORT_COMPUTE_PERSPECTIVE_PROJECTION));
  internal::hooks.camera_selector_act = reinterpret_cast<internal::CameraSelectorAct>(Address(Entry::CAMERA_SELECTOR_ACT));
  internal::hooks.game_status_table = Address(Entry::GAME_STATUS_TABLE);
  internal::hooks.pause_system = Address(Entry::PAUSE_SYSTEM);
  internal::hooks.fade_singleton = reinterpret_cast<const uint8_t* const*>(Address(Entry::FADE_IO_SINGLETON));
  internal::hooks.script_vars = reinterpret_cast<const uint8_t* const*>(Address(Entry::SCRIPT_VARS));
  try {
    renodx::utils::detour::Install(std::array{
        renodx::utils::detour::Function(&internal::hooks.compute_perspective_projection, internal::HookComputePerspectiveProjection),
        renodx::utils::detour::Function(&internal::hooks.camera_selector_act, internal::HookCameraSelectorAct),
    });
  } catch (const std::system_error&) {
    internal::hooks.compute_perspective_projection = nullptr;
    internal::hooks.camera_selector_act = nullptr;
    internal::hooks.get_main_viewport = nullptr;
    internal::hooks.game_status_table = nullptr;
    internal::hooks.pause_system = nullptr;
    internal::hooks.fade_singleton = nullptr;
    internal::hooks.script_vars = nullptr;
    return fail("MgsvEngine: the frame state hooks failed to install; history resets rely on camera heuristics only.");
  }
  internal::hooks.installed = true;
  internal::hooks.logged_failure = false;
  reshade::log::message(reshade::log::level::info, "MgsvEngine: installed unified cut and frame state hooks.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{
        renodx::utils::detour::Function(&internal::hooks.compute_perspective_projection, internal::HookComputePerspectiveProjection),
        renodx::utils::detour::Function(&internal::hooks.camera_selector_act, internal::HookCameraSelectorAct),
    });
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvEngine: removing the frame state hooks failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  {
    const std::unique_lock state_lock(internal::state.mutex);
    internal::state.snapshot = {};
    internal::state.camera_cut_pending = false;
    internal::state.latest_active_camera = 0u;
  }
  internal::hooks.installed = false;
  internal::hooks.compute_perspective_projection = nullptr;
  internal::hooks.camera_selector_act = nullptr;
  internal::hooks.get_main_viewport = nullptr;
  internal::hooks.game_status_table = nullptr;
  internal::hooks.pause_system = nullptr;
  internal::hooks.fade_singleton = nullptr;
  internal::hooks.script_vars = nullptr;
  return true;
}

}  // namespace mgsv::engine::frame_state

#endif  // RENODX_GAMES_MGSV_ENGINE_FRAME_STATE_HPP_
