// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_SHADOW_RANGE_HPP_
#define RENODX_GAMES_MGSV_ENGINE_SHADOW_RANGE_HPP_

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

// How far from the camera the sun's and moon's cascades reach. The weather sets
// the reach, and a limit on it for zoomed views, every frame; both are scaled on
// their way in. The width of the first cascade is a separate value, so the added
// reach goes to the far cascades and shadows near the camera keep their detail.
namespace mgsv::engine::shadow_range {

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::DIRECTIONAL_LIGHT_SET_SHADOW_RANGE, engine::Entry::SHADOW_SET_RANGE_LIMIT};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Shadow Distance", .entries = REQUIRED_ENTRIES, .fields = {}};

// Set from the settings each Present; call Install when it leaves 1.
static std::atomic<float> distance_scale = 1.f;

namespace internal {

using SetShadowRange = void(__fastcall*)(void* light, float range);
using SetRangeLimit = void(__fastcall*)(void* plugin, float limit);

struct HookState {
  std::shared_mutex mutex;
  SetShadowRange set_shadow_range = nullptr;
  SetRangeLimit set_range_limit = nullptr;
  bool installed = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;

static void __fastcall HookSetShadowRange(void* light, float range) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  hooks.set_shadow_range(light, range * distance_scale.load(std::memory_order_relaxed));
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

static void __fastcall HookSetRangeLimit(void* plugin, float limit) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  hooks.set_range_limit(plugin, limit * distance_scale.load(std::memory_order_relaxed));
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: the shadow range entries did not verify; the sun's and moon's shadows keep the game's reach.");
    return false;
  }
  internal::hooks.set_shadow_range = reinterpret_cast<internal::SetShadowRange>(engine::Address(engine::Entry::DIRECTIONAL_LIGHT_SET_SHADOW_RANGE));
  internal::hooks.set_range_limit = reinterpret_cast<internal::SetRangeLimit>(engine::Address(engine::Entry::SHADOW_SET_RANGE_LIMIT));
  try {
    renodx::utils::detour::Install(std::array{
        renodx::utils::detour::Function(&internal::hooks.set_shadow_range, internal::HookSetShadowRange),
        renodx::utils::detour::Function(&internal::hooks.set_range_limit, internal::HookSetRangeLimit),
    });
  } catch (const std::system_error&) {
    internal::hooks.set_shadow_range = nullptr;
    internal::hooks.set_range_limit = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: shadow range hook installation failed; the sun's and moon's shadows keep the game's reach.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvShadows: installed the shadow range hooks.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{
        renodx::utils::detour::Function(&internal::hooks.set_shadow_range, internal::HookSetShadowRange),
        renodx::utils::detour::Function(&internal::hooks.set_range_limit, internal::HookSetRangeLimit),
    });
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: shadow range hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.set_shadow_range = nullptr;
  internal::hooks.set_range_limit = nullptr;
  return true;
}

}  // namespace mgsv::engine::shadow_range

#endif  // RENODX_GAMES_MGSV_ENGINE_SHADOW_RANGE_HPP_
