// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_SUN_STEPS_HPP_
#define RENODX_GAMES_MGSV_ENGINE_SUN_STEPS_HPP_

#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// The controller holds the light surfaces and shadows use at 29 degrees of
// elevation or more while the sky follows the true sun and moon; Enhanced
// shadows lower that hold so the light follows them. Weathers can also move the
// light in steps: Continuous movement clears the controller's steps bit for each
// direction update and, in every weather, asks the engine to keep the cascades'
// texel snapping, which it otherwise turns off while the light moves.
namespace mgsv::engine::sun_steps {

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION};
inline constexpr std::array REQUIRED_FIELDS = {Field::DIRECTIONAL_LIGHT_FLAGS, Field::DIRECTIONAL_LIGHT_FLAG_STEPS_SHIFT, Field::DIRECTIONAL_LIGHT_HELD_DIRECTIONS,
                                               Field::DIRECTIONAL_LIGHT_SUN_HOLD_ANGLE, Field::DIRECTIONAL_LIGHT_MOON_HOLD_ANGLE};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "True and continuous sun and moon light", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// Set from the settings each Present; call Install when either turns on.
static std::atomic<bool> continuous = false;
static std::atomic<bool> true_elevation = false;

namespace internal {

// The sun stays lit to about 8 degrees below the horizon, so the light is still
// held, at true azimuth, this high: it never comes from under the ground.
inline constexpr float TRUE_ELEVATION_FLOOR_DEGREES = 2.f;

// The third argument false lets the engine turn off the cascades' snapping
// while the light moves.
using UpdateLightDirection = void(__fastcall*)(void* controller, void* parameters, bool keep_snapping);

struct HookState {
  std::shared_mutex mutex;
  UpdateLightDirection update_light_direction = nullptr;
  bool installed = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;

static void __fastcall HookUpdateLightDirection(void* controller, void* parameters, bool keep_snapping) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  const bool moving = continuous.load(std::memory_order_relaxed);
  const bool lowered = true_elevation.load(std::memory_order_relaxed);
  if (!moving && !lowered) {
    hooks.update_light_direction(controller, parameters, keep_snapping);
  } else {
    // The caller holds the atmosphere job's lock, which the weather's setter of
    // this bit also takes.
    auto* base = static_cast<uint8_t*>(controller);
    constexpr uint32_t steps_bit = 1u << Value(Field::DIRECTIONAL_LIGHT_FLAG_STEPS_SHIFT);
    auto* flags = reinterpret_cast<uint32_t*>(base + Value(Field::DIRECTIONAL_LIGHT_FLAGS));
    const bool stepped = moving && (*flags & steps_bit) != 0u;
    if (stepped) {
      *flags &= ~steps_bit;
      static std::atomic_flag reported;
      if (!reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::info, "MgsvShadows: the weather moves the sun and moon in steps; they move continuously instead.");
      }
    }
    // Below its hold angle a body lights from its true azimuth at the held
    // direction's height, so the angles and the four held heights change together.
    // The engine computes those heights once from its hold angles.
    auto* sun_hold = reinterpret_cast<float*>(base + Value(Field::DIRECTIONAL_LIGHT_SUN_HOLD_ANGLE));
    auto* moon_hold = reinterpret_cast<float*>(base + Value(Field::DIRECTIONAL_LIGHT_MOON_HOLD_ANGLE));
    auto* held = reinterpret_cast<std::array<float, 4>*>(base + Value(Field::DIRECTIONAL_LIGHT_HELD_DIRECTIONS));
    const std::array<float, 2> saved_holds = {*sun_hold, *moon_hold};
    std::array<float, 4> saved_heights = {};
    if (lowered) {
      *sun_hold = TRUE_ELEVATION_FLOOR_DEGREES;
      *moon_hold = TRUE_ELEVATION_FLOOR_DEGREES;
      for (size_t i = 0u; i < saved_heights.size(); ++i) {
        saved_heights[i] = held[i][1];
        held[i][1] = -std::sin(TRUE_ELEVATION_FLOOR_DEGREES * 0.017453292f);
      }
    }
    hooks.update_light_direction(controller, parameters, moving || keep_snapping);
    if (lowered) {
      *sun_hold = saved_holds[0];
      *moon_hold = saved_holds[1];
      for (size_t i = 0u; i < saved_heights.size(); ++i) {
        held[i][1] = saved_heights[i];
      }
    }
    if (stepped) {
      *flags |= steps_bit;
    }
  }
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: the sun direction entry or controller fields did not verify; the sun and moon keep the engine's held height and the weather's steps.");
    return false;
  }
  internal::hooks.update_light_direction = reinterpret_cast<internal::UpdateLightDirection>(engine::Address(engine::Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.update_light_direction, internal::HookUpdateLightDirection)});
  } catch (const std::system_error&) {
    internal::hooks.update_light_direction = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: native sun direction hook installation failed; the sun and moon keep the engine's held height and the weather's steps.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvShadows: installed the native sun direction hook.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hooks.update_light_direction, internal::HookUpdateLightDirection)});
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: native sun direction hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.update_light_direction = nullptr;
  return true;
}

}  // namespace mgsv::engine::sun_steps

#endif  // RENODX_GAMES_MGSV_ENGINE_SUN_STEPS_HPP_
