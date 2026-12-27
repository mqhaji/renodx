// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_RIVER_SCROLL_HPP_
#define RENODX_GAMES_MGSV_ENGINE_RIVER_SCROLL_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// Rivers, ponds and puddles flow by scrolling their textures: once a frame the
// engine moves each river material's four texture offsets (two taps, in tiles)
// by its velocities, through one function for every river kind, and binds the
// offsets as the material's first constant. The hook keeps the latest updates,
// so a river draw can find how far its offsets moved this frame. With them it
// keeps the rain's strength, which it asks the engine for on the same thread,
// and a clock that stops when the rivers do.
namespace mgsv::engine::river_scroll {

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::RIVER_SCROLL_UPDATE, engine::Entry::WEATHER_RAIN_STRENGTH};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Motion vectors that follow flowing water, and rain on rivers", .entries = REQUIRED_ENTRIES, .fields = {}};

// One update: the offsets it left and how far it moved them.
struct Step {
  std::array<float, 4> offsets = {};
  std::array<float, 4> change = {};
};

// The latest updates; the newest is before `next`, which wraps. Several
// frames of them at the Afghan canyon river, where a frame brings 14.
inline constexpr size_t STEPS = 128u;
struct History {
  std::shared_mutex mutex;
  std::array<Step, STEPS> steps = {};
  size_t next = 0u;
  // Updates so far: unchanged while the engine scrolls nothing.
  uint64_t updates = 0u;
  // The latest update's time step, and the rain then, from 0 to 1.
  float step_seconds = 0.f;
  float rain_strength = 0.f;
  // The time the rivers have flowed, and the updates it counts.
  float seconds = 0.f;
  uint64_t counted_updates = 0u;
};
static History history;
// The clock starts over after this long, so that it stays precise.
inline constexpr float CLOCK_SECONDS = 4096.f;

// Called at each Present: a frame brings an update per material, all of them
// with the same time step.
inline void AdvanceClock() {
  const std::unique_lock lock(history.mutex);
  if (history.counted_updates == history.updates) return;
  history.counted_updates = history.updates;
  history.seconds = std::fmod(history.seconds + history.step_seconds, CLOCK_SECONDS);
}

namespace internal {

using Update = void(__fastcall*)(float* scroll, float seconds);
using RainStrength = float(__fastcall*)();

struct HookState {
  std::shared_mutex mutex;
  Update update = nullptr;
  RainStrength rain_strength = nullptr;
  bool installed = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;

static void __fastcall HookUpdate(float* scroll, float seconds) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  std::array<float, 4> before = {};
  std::memcpy(before.data(), scroll, sizeof(before));
  hooks.update(scroll, seconds);
  Step step;
  std::memcpy(step.offsets.data(), scroll, sizeof(step.offsets));
  for (size_t index = 0u; index < step.change.size(); ++index) {
    // The engine wraps the offsets to one tile.
    const float change = step.offsets[index] - before[index];
    step.change[index] = change - (change > 0.5f ? 1.f : 0.f) + (change < -0.5f ? 1.f : 0.f);
  }
  const float rain_strength = std::clamp(hooks.rain_strength(), 0.f, 1.f);
  {
    const std::unique_lock lock(history.mutex);
    history.steps[history.next] = step;
    history.next = (history.next + 1u) % STEPS;
    ++history.updates;
    history.step_seconds = seconds;
    history.rain_strength = rain_strength;
  }
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvWater: the river scroll or rain entry did not verify; flowing water keeps motion vectors that say it is still, and rain leaves no rings.");
    return false;
  }
  internal::hooks.update = reinterpret_cast<internal::Update>(engine::Address(engine::Entry::RIVER_SCROLL_UPDATE));
  internal::hooks.rain_strength = reinterpret_cast<internal::RainStrength>(engine::Address(engine::Entry::WEATHER_RAIN_STRENGTH));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.update, internal::HookUpdate)});
  } catch (const std::system_error&) {
    internal::hooks.update = nullptr;
    internal::hooks.rain_strength = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvWater: native river scroll hook installation failed; flowing water keeps motion vectors that say it is still, and rain leaves no rings.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvWater: installed the native river scroll hook.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hooks.update, internal::HookUpdate)});
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvWater: native river scroll hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.update = nullptr;
  internal::hooks.rain_strength = nullptr;
  return true;
}

}  // namespace mgsv::engine::river_scroll

#endif  // RENODX_GAMES_MGSV_ENGINE_RIVER_SCROLL_HPP_
