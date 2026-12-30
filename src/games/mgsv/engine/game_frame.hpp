// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_GAME_FRAME_HPP_
#define RENODX_GAMES_MGSV_ENGINE_GAME_FRAME_HPP_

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

// The stages of the engine's frames, numbered for NVIDIA Reflex and Streamline.
// The main thread runs one frame per pass of the main loop: GameFrame::EnterFrame
// reads input and the clock, then the frame's jobs simulate the game, and
// Render::BuildRenderingALL records the frame's command lists. DgDx11::Kick
// executes those lists on the immediate context early in the next frame,
// before that frame's build, and then wakes the thread that presents. So a
// Kick and the Present after it belong to the frame built before.
namespace mgsv::engine::game_frame {

enum class Stage : uint8_t {
  // On the main thread, before EnterFrame reads input.
  START,
  // As BuildRenderingALL starts: the frame's simulation is done.
  BUILD,
  // As BuildRenderingALL returns: command lists are recorded.
  BUILD_END,
  // As DgDx11::Kick starts: immediate-context execution and GPU submission begin.
  KICK,
};

// Runs at each stage with the number of the frame it belongs to. It must not
// throw.
using StageCallback = void (*)(Stage stage, uint32_t frame);

inline constexpr std::array REQUIRED_ENTRIES = {engine::Entry::GAME_FRAME_ENTER_FRAME, engine::Entry::RENDER_BUILD_RENDERING_ALL, engine::Entry::DG_KICK};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "NVIDIA Reflex and DLSS Frame Generation", .entries = REQUIRED_ENTRIES};

namespace internal {

using EnterFrame = void(__fastcall*)(void* game_frame, void* parameters);
using BuildRenderingAll = void(__fastcall*)(void* context, uint32_t parameter);
using Kick = void(__fastcall*)(void* dg);

struct HookState {
  std::shared_mutex mutex;
  EnterFrame enter_frame = nullptr;
  BuildRenderingAll build_rendering_all = nullptr;
  Kick kick = nullptr;
  bool installed = false;
  bool logged_failure = false;
};
static HookState hooks;
static std::atomic<StageCallback> stage_callback = nullptr;
static std::atomic<uint32_t> calls_in_flight = 0u;

// The frame the main thread simulates, the last one it built, and the one
// whose lists the last Kick executed. 0 before the first.
static std::atomic<uint32_t> simulated = 0u;
static std::atomic<uint32_t> built = 0u;
static std::atomic<uint32_t> submitted = 0u;

inline void Report(Stage stage, uint32_t frame) {
  if (const auto callback = stage_callback.load(std::memory_order_acquire); callback != nullptr) {
    callback(stage, frame);
  }
}

static void __fastcall HookEnterFrame(void* game_frame, void* parameters) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  // Only the main thread writes the number.
  const uint32_t frame = simulated.load(std::memory_order_relaxed) + 1u;
  simulated.store(frame, std::memory_order_release);
  Report(Stage::START, frame);
  hooks.enter_frame(game_frame, parameters);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

static void __fastcall HookBuildRenderingAll(void* context, uint32_t parameter) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  const uint32_t frame = simulated.load(std::memory_order_acquire);
  Report(Stage::BUILD, frame);
  hooks.build_rendering_all(context, parameter);
  // Also when the engine built nothing: the next Kick still presents for
  // this frame.
  built.store(frame, std::memory_order_release);
  Report(Stage::BUILD_END, frame);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

static void __fastcall HookKick(void* dg) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  // Set before the lists run: reconstruction's work runs inside them.
  const uint32_t frame = built.load(std::memory_order_acquire);
  submitted.store(frame, std::memory_order_release);
  Report(Stage::KICK, frame);
  hooks.kick(dg);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

// The frame whose lists the last Kick executed: the one reconstruction works
// on inside them and the next Present shows. 0 before the first, or without
// the hooks.
inline uint32_t Submitted() {
  return internal::submitted.load(std::memory_order_acquire);
}

inline bool Installed() {
  const std::shared_lock lock(internal::hooks.mutex);
  return internal::hooks.installed;
}

// Repeated calls are harmless. Balance with Detach.
inline bool Install(StageCallback on_stage) {
  const std::unique_lock lock(internal::hooks.mutex);
  internal::stage_callback.store(on_stage, std::memory_order_release);
  if (internal::hooks.installed) return true;
  const auto fail = [](const char* message) {
    if (!internal::hooks.logged_failure) {
      reshade::log::message(reshade::log::level::warning, message);
      internal::hooks.logged_failure = true;
    }
    return false;
  };
  if (!engine::Verified(REQUIREMENT)) {
    return fail("MgsvEngine: the frame stage entries did not verify; NVIDIA Reflex and DLSS Frame Generation are unavailable.");
  }
  internal::hooks.enter_frame = reinterpret_cast<internal::EnterFrame>(engine::Address(engine::Entry::GAME_FRAME_ENTER_FRAME));
  internal::hooks.build_rendering_all = reinterpret_cast<internal::BuildRenderingAll>(engine::Address(engine::Entry::RENDER_BUILD_RENDERING_ALL));
  internal::hooks.kick = reinterpret_cast<internal::Kick>(engine::Address(engine::Entry::DG_KICK));
  try {
    renodx::utils::detour::Install(std::array{
        renodx::utils::detour::Function(&internal::hooks.enter_frame, internal::HookEnterFrame),
        renodx::utils::detour::Function(&internal::hooks.build_rendering_all, internal::HookBuildRenderingAll),
        renodx::utils::detour::Function(&internal::hooks.kick, internal::HookKick),
    });
  } catch (const std::system_error&) {
    internal::hooks.enter_frame = nullptr;
    internal::hooks.build_rendering_all = nullptr;
    internal::hooks.kick = nullptr;
    return fail("MgsvEngine: the frame stage hooks failed to install; NVIDIA Reflex and DLSS Frame Generation are unavailable.");
  }
  internal::hooks.installed = true;
  internal::hooks.logged_failure = false;
  reshade::log::message(reshade::log::level::info, "MgsvEngine: installed the frame stage hooks.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  internal::stage_callback.store(nullptr, std::memory_order_release);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{
        renodx::utils::detour::Function(&internal::hooks.enter_frame, internal::HookEnterFrame),
        renodx::utils::detour::Function(&internal::hooks.build_rendering_all, internal::HookBuildRenderingAll),
        renodx::utils::detour::Function(&internal::hooks.kick, internal::HookKick),
    });
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvEngine: removing the frame stage hooks failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.enter_frame = nullptr;
  internal::hooks.build_rendering_all = nullptr;
  internal::hooks.kick = nullptr;
  return true;
}

}  // namespace mgsv::engine::game_frame

#endif  // RENODX_GAMES_MGSV_ENGINE_GAME_FRAME_HPP_
