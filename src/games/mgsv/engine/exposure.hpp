// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_EXPOSURE_HPP_
#define RENODX_GAMES_MGSV_ENGINE_EXPOSURE_HPP_

#include <intrin.h>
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
#include "views.hpp"

// Post-scene exposure: keeps scene rendering at a constant FP16 scale
// (SCENE_SCALE) so temporal history and mid-frame passes never shift with eye
// adaptation, then applies true_exposure / SCENE_SCALE inside Reconstruction.
namespace mgsv::engine::exposure {

inline constexpr float SCENE_SCALE = 1.f / 256.f;

inline constexpr std::array REQUIRED_ENTRIES = {
    Entry::VIEWPORT_GET_EXPOSURE_PARAM,
    Entry::BUILD_RENDERING_EXPOSURE_RETURN,
    Entry::GET_MAIN_VIEWPORT,
};
inline constexpr Requirement REQUIREMENT = {
    .feature = "Post-scene exposure",
    .entries = REQUIRED_ENTRIES,
    .fields = {},
};

struct Record {
  uint64_t scene = 0u;
  uint64_t owner_generation = 0u;
  float true_exposure = 0.f;
  float scene_scale = 1.f;
  float post_scale = 1.f;
  bool active = false;
};

using OnRecordCallback = void (*)(const Record&);

// Host gate set once per Present; probe_enabled lets the probe A/B toggle it.
inline std::atomic<bool> enabled = false;
inline std::atomic<bool> probe_enabled = true;
inline std::atomic<OnRecordCallback> on_record = nullptr;

namespace internal {

using GetExposureParam = float*(__fastcall*)(void* viewport, float* result);
using GetMainViewport = void*(__fastcall*)();

struct HookState {
  std::shared_mutex mutex;
  GetExposureParam get_exposure_param = nullptr;
  GetMainViewport get_main_viewport = nullptr;
  const void* build_rendering_return = nullptr;
  std::atomic<bool> installed = false;
};

struct History {
  std::shared_mutex mutex;
  std::array<Record, 16> records = {};
  size_t next_index = 0u;
  Record latest = {};
};

static HookState hooks;
static History history;
static std::atomic<uint32_t> calls_in_flight = 0u;

struct CallScope {
  CallScope() { calls_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
  ~CallScope() { calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel); }
  CallScope(const CallScope&) = delete;
  CallScope& operator=(const CallScope&) = delete;
};

static float* __fastcall HookGetExposureParam(void* viewport, float* result) {
  const CallScope call_scope;
  float* const returned = hooks.get_exposure_param(viewport, result);
  if (returned == nullptr || viewport == nullptr || _ReturnAddress() != hooks.build_rendering_return) {
    return returned;
  }
  if (hooks.get_main_viewport == nullptr || viewport != hooks.get_main_viewport()) {
    return returned;
  }

  const float lighting_scale = returned[1];
  const float true_exposure = returned[2];
  if (!std::isfinite(true_exposure) || true_exposure <= 0.f || !std::isfinite(lighting_scale) || lighting_scale <= 0.f) {
    return returned;
  }

  const bool active = enabled.load(std::memory_order_acquire);
  const auto owner = views::GetScope().owner;
  const Record record = {
      .scene = owner.scene,
      .owner_generation = owner.generation,
      .true_exposure = true_exposure,
      .scene_scale = (active ? SCENE_SCALE : true_exposure),
      .post_scale = (active ? (true_exposure / SCENE_SCALE) : 1.f),
      .active = active,
  };
  if (active) {
    returned[0] = SCENE_SCALE / lighting_scale;
    returned[2] = SCENE_SCALE;
  }
  {
    const std::unique_lock lock(history.mutex);
    history.latest = record;
    history.records[history.next_index] = record;
    history.next_index = (history.next_index + 1u) % history.records.size();
  }
  if (const auto callback = on_record.load(std::memory_order_acquire); callback != nullptr) {
    callback(record);
  }
  return returned;
}

static auto Detours() {
  return std::array{
      renodx::utils::detour::Function(&hooks.get_exposure_param, HookGetExposureParam),
  };
}

}  // namespace internal

inline bool IsInstalled() {
  return internal::hooks.installed.load(std::memory_order_acquire);
}

inline Record Latest() {
  const std::shared_lock lock(internal::history.mutex);
  return internal::history.latest;
}

inline Record Find(uint64_t scene, uint64_t owner_generation) {
  const std::shared_lock lock(internal::history.mutex);
  if (scene != 0u) {
    for (size_t offset = 1u; offset <= internal::history.records.size(); ++offset) {
      const size_t index = (internal::history.next_index + internal::history.records.size() - offset) % internal::history.records.size();
      const auto& candidate = internal::history.records[index];
      if (candidate.scene == scene && candidate.owner_generation == owner_generation && candidate.true_exposure > 0.f) {
        return candidate;
      }
    }
  }
  return internal::history.latest;
}

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed.load(std::memory_order_relaxed)) return true;
  if (!Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvExposure: exposure entries did not verify; post-scene exposure stays off.");
    return false;
  }
  internal::hooks.get_exposure_param = reinterpret_cast<internal::GetExposureParam>(Address(Entry::VIEWPORT_GET_EXPOSURE_PARAM));
  internal::hooks.get_main_viewport = reinterpret_cast<internal::GetMainViewport>(Address(Entry::GET_MAIN_VIEWPORT));
  internal::hooks.build_rendering_return = Address(Entry::BUILD_RENDERING_EXPOSURE_RETURN);
  try {
    renodx::utils::detour::Install(internal::Detours());
  } catch (const std::system_error&) {
    internal::hooks.get_exposure_param = nullptr;
    internal::hooks.get_main_viewport = nullptr;
    internal::hooks.build_rendering_return = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvExposure: exposure hook failed to install; post-scene exposure stays off.");
    return false;
  }
  internal::hooks.installed.store(true, std::memory_order_release);
  reshade::log::message(reshade::log::level::info, "MgsvExposure: installed post-scene exposure hook.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed.load(std::memory_order_relaxed)) return true;
  enabled.store(false, std::memory_order_release);
  try {
    renodx::utils::detour::Uninstall(internal::Detours());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvExposure: exposure hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed.store(false, std::memory_order_release);
  internal::hooks.get_exposure_param = nullptr;
  internal::hooks.get_main_viewport = nullptr;
  internal::hooks.build_rendering_return = nullptr;
  const std::unique_lock history_lock(internal::history.mutex);
  internal::history.records = {};
  internal::history.next_index = 0u;
  internal::history.latest = {};
  return true;
}

}  // namespace mgsv::engine::exposure

#endif  // RENODX_GAMES_MGSV_ENGINE_EXPOSURE_HPP_
