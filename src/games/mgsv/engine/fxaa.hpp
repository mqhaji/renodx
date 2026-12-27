// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_FXAA_HPP_
#define RENODX_GAMES_MGSV_ENGINE_FXAA_HPP_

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

// The FXAA plugin copies the finished scene and draws it back filtered. With
// temporal reconstruction it has nothing to filter, so the hook returns before
// both, as the engine itself does when its FXAA setting is off.
namespace mgsv::engine::fxaa {

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::FXAA_MAIN_EXEC};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Skipping FXAA under temporal reconstruction", .entries = REQUIRED_ENTRIES, .fields = {}};

// Set from the settings each Present.
static std::atomic<bool> skipped = false;

namespace internal {

using MainExec = void(__fastcall*)(void* plugin, void* job, void* view);

struct HookState {
  std::shared_mutex mutex;
  MainExec main_exec = nullptr;
  bool installed = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;

static void __fastcall HookMainExec(void* plugin, void* job, void* view) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  if (!skipped.load(std::memory_order_relaxed)) {
    hooks.main_exec(plugin, job, view);
  }
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvTaa: the FXAA entry did not verify; the FXAA pass copies its input under temporal reconstruction.");
    return false;
  }
  internal::hooks.main_exec = reinterpret_cast<internal::MainExec>(engine::Address(engine::Entry::FXAA_MAIN_EXEC));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.main_exec, internal::HookMainExec)});
  } catch (const std::system_error&) {
    internal::hooks.main_exec = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvTaa: FXAA hook installation failed; the FXAA pass copies its input under temporal reconstruction.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvTaa: installed the FXAA hook.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hooks.main_exec, internal::HookMainExec)});
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvTaa: FXAA hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.main_exec = nullptr;
  return true;
}

}  // namespace mgsv::engine::fxaa

#endif  // RENODX_GAMES_MGSV_ENGINE_FXAA_HPP_
