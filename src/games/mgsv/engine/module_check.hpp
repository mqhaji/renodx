// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_MODULE_CHECK_HPP_
#define RENODX_GAMES_MGSV_ENGINE_MODULE_CHECK_HPP_

#include <windows.h>

#include <array>
#include <mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// Right after creating its device, the engine checks that the functions of the
// immediate context lie inside d3d11.dll, and does not start otherwise. ReShade
// wraps the context, so the game starts with it only if its executable is
// edited to skip the check. The hook answers the check instead, so the original
// executable works too. It changes only the function's entry: an edited
// executable, or another mod that edits or hooks the function, does not
// conflict with it.
namespace mgsv::engine::module_check {

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::DG_CHECK_MODULE_HOOK};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Starting the original game executable with ReShade", .entries = REQUIRED_ENTRIES, .fields = {}};

namespace internal {

using CheckModuleHook = bool(__fastcall*)();

struct HookState {
  std::mutex mutex;
  CheckModuleHook check_module_hook = nullptr;
  bool installed = false;
};
static HookState hooks;

static bool __fastcall HookCheckModuleHook() {
  return true;
}

}  // namespace internal

// The check comes after the game's device is created, and this event runs
// inside that creation call.
inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvEngine: the module check did not verify; with ReShade the game starts only if its executable is edited to skip that check.");
    return;
  }
  internal::hooks.check_module_hook = reinterpret_cast<internal::CheckModuleHook>(engine::Address(engine::Entry::DG_CHECK_MODULE_HOOK));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.check_module_hook, internal::HookCheckModuleHook)});
  } catch (const std::system_error&) {
    internal::hooks.check_module_hook = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvEngine: module check hook installation failed; with ReShade the game starts only if its executable is edited to skip that check.");
    return;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvEngine: installed the module check hook.");
}

inline void Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hooks.check_module_hook, internal::HookCheckModuleHook)});
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvEngine: module check hook removal failed.");
    return;
  }
  internal::hooks.installed = false;
  internal::hooks.check_module_hook = nullptr;
}

}  // namespace mgsv::engine::module_check

#endif  // RENODX_GAMES_MGSV_ENGINE_MODULE_CHECK_HPP_
