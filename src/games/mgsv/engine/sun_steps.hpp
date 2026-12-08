// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_SUN_STEPS_HPP_
#define RENODX_GAMES_MGSV_ENGINE_SUN_STEPS_HPP_

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// Weathers can move the sun and moon in steps: the controller holds the
// direction until the clock has carried it far enough. Continuous movement
// clears the controller's steps bit for each direction update and, in every
// weather, asks the engine to keep the cascades' texel snapping, which it
// otherwise turns off while the light moves.
namespace mgsv::engine::sun_steps {

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION};
inline constexpr std::array REQUIRED_FIELDS = {Field::DIRECTIONAL_LIGHT_FLAGS, Field::DIRECTIONAL_LIGHT_FLAG_STEPS_SHIFT};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Continuous sun and moon movement", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// Set from the settings each Present; call Install when it turns on.
static std::atomic<bool> continuous = false;

namespace internal {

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
  if (!continuous.load(std::memory_order_relaxed)) {
    hooks.update_light_direction(controller, parameters, keep_snapping);
  } else {
    // The caller holds the atmosphere job's lock, which the weather's setter of
    // this bit also takes.
    constexpr uint32_t steps_bit = 1u << Value(Field::DIRECTIONAL_LIGHT_FLAG_STEPS_SHIFT);
    auto* flags = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(controller) + Value(Field::DIRECTIONAL_LIGHT_FLAGS));
    const bool stepped = (*flags & steps_bit) != 0u;
    *flags &= ~steps_bit;
    if (stepped) {
      static std::atomic_flag reported;
      if (!reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::info, "MgsvShadows: the weather moves the sun and moon in steps; they move continuously instead.");
      }
    }
    hooks.update_light_direction(controller, parameters, true);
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
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: the sun direction entry or controller fields did not verify; the sun and moon keep the weather's steps.");
    return false;
  }
  internal::hooks.update_light_direction = reinterpret_cast<internal::UpdateLightDirection>(engine::Address(engine::Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.update_light_direction, internal::HookUpdateLightDirection)});
  } catch (const std::system_error&) {
    internal::hooks.update_light_direction = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: native sun direction hook installation failed; the sun and moon keep the weather's steps.");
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
