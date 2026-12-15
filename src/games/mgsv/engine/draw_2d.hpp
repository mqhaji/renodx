// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_DRAW_2D_HPP_
#define RENODX_GAMES_MGSV_ENGINE_DRAW_2D_HPP_

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// The 2D renderer draws each 2D object in Draw2DRenderer::DrawObject and
// records the object's draws inside that call, on the thread that records the
// command list. Its plugins that draw into the finished image (DRAW2D and
// DRAW2D_FRONTMOST) run after the tone map and FXAA; the half-size plugin draws
// into its own buffer. The hook tells a draw which object issued it, and
// whether that object is the screen fade's (fox::gk::FadeIo).
namespace mgsv::engine::draw_2d {

inline constexpr std::array REQUIRED_ENTRIES = {Entry::DRAW_2D_RENDERER_DRAW_OBJECT, Entry::FADE_IO_GET_INSTANCE, Entry::FADE_IO_SINGLETON};
inline constexpr std::array REQUIRED_FIELDS = {Field::FADE_IO_DRAW_OBJECT};
inline constexpr Requirement REQUIREMENT = {.feature = "UI layer and UI Visibility", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

enum class Source : uint8_t {
  // Not drawn by a 2D object, or the hook is not installed.
  NONE,
  SCREEN_FADE,
  OBJECT,
};

namespace internal {

using DrawObject = void(__fastcall*)(void* renderer, void* object);

struct HookState {
  std::shared_mutex mutex;
  DrawObject draw_object = nullptr;
  const uint8_t* const* fade = nullptr;
  bool installed = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;
static thread_local Source current = Source::NONE;

static void __fastcall HookDrawObject(void* renderer, void* object) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  // The fade's object lives as long as the fade, which the game keeps for its whole run.
  const uint8_t* fade = *hooks.fade;
  const uint8_t* fade_object = nullptr;
  if (fade != nullptr) {
    std::memcpy(&fade_object, fade + Value(Field::FADE_IO_DRAW_OBJECT), sizeof(fade_object));
  }
  const auto previous = current;
  current = object == fade_object ? Source::SCREEN_FADE : Source::OBJECT;
  hooks.draw_object(renderer, object);
  current = previous;
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

// The source of the draw being recorded on this thread.
inline Source Current() {
  return internal::current;
}

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvUi: the 2D renderer entries did not verify; the UI stays in the image and UI Visibility hides nothing.");
    return false;
  }
  internal::hooks.fade = reinterpret_cast<const uint8_t* const*>(Address(Entry::FADE_IO_SINGLETON));
  internal::hooks.draw_object = reinterpret_cast<internal::DrawObject>(Address(Entry::DRAW_2D_RENDERER_DRAW_OBJECT));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.draw_object, internal::HookDrawObject)});
  } catch (const std::system_error&) {
    internal::hooks.draw_object = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvUi: native 2D renderer hook installation failed; the UI stays in the image and UI Visibility hides nothing.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvUi: installed the native 2D renderer hook.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hooks.draw_object, internal::HookDrawObject)});
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvUi: native 2D renderer hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.draw_object = nullptr;
  return true;
}

}  // namespace mgsv::engine::draw_2d

#endif  // RENODX_GAMES_MGSV_ENGINE_DRAW_2D_HPP_
