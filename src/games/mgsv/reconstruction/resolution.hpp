/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_RESOLUTION_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_RESOLUTION_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>

#include <detours.h>
#include <include/reshade.hpp>

#include "../engine/build.hpp"
#include "../engine/frame_state.hpp"
#include "../engine/image.hpp"
#include "../engine/level_of_detail.hpp"
#include "../engine/views.hpp"
#include "../postprocess/depth_of_field/enhanced.hpp"
#include "logging.hpp"
#include "state.hpp"

// Upscaling for FSR and DLSS: the engine renders the scene below output size.
// The output size is the render size the game requests, which follows its
// resolution setting. In the game's borderless mode the window stays at
// desktop size and the game's last pass scales the image to fit it, so the
// output can be smaller than the window. Present picks a size plan (MakePlan).
// The hook on DgDx11::Start, which runs before the engine builds the next
// frame's views, writes the planned render size into the backend's resize
// request, so the engine resizes through its normal update. The
// depth-of-field hooks make the native scatter depth of field work at output
// size, since it runs after reconstruction. The main view keeps the level of
// detail of a native view at output size (engine/level_of_detail.hpp).
namespace mgsv::reconstruction::resolution {

enum class Quality : uint8_t {
  AUTO,
  NATIVE_AA,
  QUALITY,
  BALANCED,
  PERFORMANCE,
  ULTRA_PERFORMANCE,
};

inline constexpr std::array QUALITY_LABELS = {"Auto", "Native", "Quality", "Balance", "Performance", "Ultra Performance"};

struct Size {
  uint32_t width = 0u;
  uint32_t height = 0u;
  bool operator==(const Size&) const = default;
};
static_assert(sizeof(Size) == 8u);

struct Plan {
  Size render;
  Size output;
  Quality quality = Quality::NATIVE_AA;
  state::TemporalMode mode = state::TemporalMode::OFF;
  bool operator==(const Plan&) const = default;
  [[nodiscard]] bool IsScaled() const { return render.width != 0u && output.width != 0u && render != output; }
  [[nodiscard]] float MipBias(Size actual) const {
    if (!state::SupportsUpscaling(mode) || actual.width == 0u || output.width == 0u) return 0.f;
    return std::log2(static_cast<float>(actual.width) / static_cast<float>(output.width)) - 1.f;
  }
  [[nodiscard]] uint32_t JitterPhaseCount(Size actual) const {
    if (!IsScaled() || actual.width == 0u) return state::BASE_JITTER_PHASE_COUNT;
    const double ratio = static_cast<double>(output.width) / static_cast<double>(actual.width);
    // Each render pixel covers more output pixels. Round up to give that area enough samples.
    return std::max(state::BASE_JITTER_PHASE_COUNT,
                    static_cast<uint32_t>(std::ceil(static_cast<double>(state::BASE_JITTER_PHASE_COUNT) * ratio * ratio)));
  }
};

struct State {
  std::shared_mutex mutex;
  // `requested` is chosen at Present. `actual` is what the backend reports
  // after its Start call, and `generation` advances when it changes.
  Plan requested;
  Size actual;
  uint64_t generation = 0u;
  uintptr_t backend = 0u;  // The backend this mod sizes; compared, never dereferenced.
  uint64_t presentation_generation = 0u;
  // The render size the game last requested, which is the output size, and
  // the size this mod last left in the request. A request that differs from
  // the second was written by the game.
  Size engine_wanted;
  Size last_written;
};
inline State sizing_state;
inline std::atomic<Quality> quality = Quality::AUTO;
inline std::atomic<bool> installed = false;
// Set by Fail. Cleared when the user selects a different quality.
inline std::atomic<bool> failed = false;
inline std::atomic<float> mip_bias = 0.f;

inline Plan Read() {
  const std::shared_lock lock(sizing_state.mutex);
  return sizing_state.requested;
}

inline Size ReadActual() {
  const std::shared_lock lock(sizing_state.mutex);
  return sizing_state.actual;
}

inline Plan MakePlan(Size output, state::TemporalMode mode, Quality selected) {
  Plan result = {.render = output, .output = output, .mode = mode};
  if (!state::SupportsUpscaling(mode) || selected == Quality::NATIVE_AA || output.width == 0u || output.height == 0u) return result;
  if (selected == Quality::AUTO) {
    // NVIDIA's UI guidelines choose a preset by total output pixels, not frame rate.
    // Resolve it here so backend queries and resource caches receive a concrete mode.
    const uint64_t pixels = static_cast<uint64_t>(output.width) * output.height;
    if (pixels < 1920u * 1080u) return result;
    if (pixels <= 2560u * 1440u) {
      selected = Quality::QUALITY;
    } else if (pixels <= 3840u * 2160u) {
      selected = Quality::PERFORMANCE;
    } else {
      selected = Quality::ULTRA_PERFORMANCE;
    }
  }
  constexpr std::array divisors = {1.f, 1.f, 1.5f, 1.7f, 2.f, 3.f};
  const auto index = static_cast<size_t>(selected);
  if (index >= divisors.size()) return result;
  result.quality = selected;
  result.render.width = std::min(output.width, (static_cast<uint32_t>(static_cast<float>(output.width) / divisors[index]) + 1u) & ~1u);
  result.render.height = std::min(output.height, (static_cast<uint32_t>(static_cast<float>(output.height) / divisors[index]) + 1u) & ~1u);
  return result;
}

// Ends upscaling: the next Present plans native size, and the backend's next
// Start applies it. Nothing is rebuilt inside a draw or a settings callback.
inline void Fail(const char* reason) {
  if (!failed.exchange(true, std::memory_order_acq_rel)) {
    logging::Warn("upscaling disabled: ", reason);
  }
}

using BackendStep = void(__fastcall*)(uint8_t* backend);
using DofMainExecFn = void(__fastcall*)(void* plugin, void* renderer, void* viewport);
using DofDraw = void(__fastcall*)(void* effect, const float* parameters);
using DofDimensions = void(__fastcall*)(void* resources, uint32_t width, uint32_t height);
using DofSprites = void(__fastcall*)(void* effect, uint32_t width, uint32_t height, uint8_t level, char near_layer,
                                     float parameter6, float parameter7, float parameter8, float parameter9,
                                     float parameter10, float parameter11);
inline BackendStep backend_step = nullptr;
inline DofMainExecFn dof_main_exec = nullptr;
inline DofDraw dof_draw = nullptr;
inline DofDimensions dof_dimensions = nullptr;
inline DofSprites dof_sprites = nullptr;
inline int32_t* dof_settings_enable_filter = nullptr;
inline int32_t* dof_settings_quality_type = nullptr;
inline uintptr_t backend_step_entry = 0u;
// The hooked functions, and the depth-of-field scatter constants the
// output-size rescaling depends on.
inline constexpr std::array REQUIRED_ENTRIES = {
    engine::Entry::DG_START,
    engine::Entry::DEPTH_OF_FIELD_MAIN_EXEC,
    engine::Entry::DEPTH_OF_FIELD_DRAW,
    engine::Entry::DEPTH_OF_FIELD_SET_RENDER_AREA,
    engine::Entry::DEPTH_OF_FIELD_DRAW_SPRITE_SUB,
    engine::Entry::DEPTH_OF_FIELD_NEAR_RADIUS_CAP,
    engine::Entry::DEPTH_OF_FIELD_SCATTER_SCALE,
    engine::Entry::DEPTH_OF_FIELD_REFERENCE_WIDTH,
    engine::Entry::DEPTH_OF_FIELD_SETTINGS_ENABLE_FILTER,
    engine::Entry::DEPTH_OF_FIELD_SETTINGS_QUALITY_TYPE,
};
inline constexpr std::array REQUIRED_FIELDS = {
    engine::Field::BACKEND_WANTED_SIZE,
    engine::Field::BACKEND_FLAGS,
    engine::Field::BACKEND_FLAG_RESIZE,
    engine::Field::BACKEND_FLAG_VIDEO_SETTINGS,
    engine::Field::BACKEND_RENDER_SIZE,
};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Upscaling (DLSS and FSR below native resolution)", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// Start's slot in the Dg backend's virtual table. Start applies size requests
// before the game begins building views for the next render.
inline constexpr size_t BACKEND_START_SLOT = 6u;

struct DofDrawState {
  Plan plan;
  uintptr_t effect = 0u;
  uint64_t invocation = 0u;
  uint64_t scene = 0u;
  uint64_t generation = 0u;

  [[nodiscard]] bool IsScaled() const { return plan.IsScaled(); }
  [[nodiscard]] bool Matches(const engine::views::Owner& owner) const {
    return IsScaled() && scene != 0u && scene == owner.scene && generation == owner.generation;
  }
};
// The scaled depth-of-field draw running on this thread, which tells the
// nested size calls to use output size. Each draw restores its caller's value.
static thread_local DofDrawState active_dof;

inline void __fastcall HookBackendStep(uint8_t* backend) {
  const auto presentation = engine::views::GetPresentationOwner();
  const auto backend_address = reinterpret_cast<uintptr_t>(backend);
  auto* wanted = reinterpret_cast<Size*>(backend + engine::Value(engine::Field::BACKEND_WANTED_SIZE));
  auto* flags = reinterpret_cast<uint32_t*>(backend + engine::Value(engine::Field::BACKEND_FLAGS));
  const auto* table = *reinterpret_cast<const uintptr_t* const*>(backend);
  // Set while changed video settings wait: this Start then copies their
  // render size into the wanted size and clears the bit.
  const bool game_request = (*flags & engine::Value(engine::Field::BACKEND_FLAG_VIDEO_SETTINGS)) != 0u;
  bool managed = false;
  bool acquired = false;
  {
    const std::unique_lock lock(sizing_state.mutex);
    const auto& plan = sizing_state.requested;
    // This backend is selected once a main view has been matched to the
    // presented swapchain, which can happen at native size during startup.
    // The next Start then applies the plan without any settings change.
    const bool selected = presentation.backend == backend_address && presentation.generation != 0u
                          && table != nullptr && table[BACKEND_START_SLOT] == backend_step_entry;
    if (selected && sizing_state.backend != backend_address) {
      sizing_state.backend = backend_address;
      sizing_state.engine_wanted = *wanted;
      sizing_state.last_written = *wanted;
    }
    managed = sizing_state.backend == backend_address;
    if (managed) {
      acquired = selected && sizing_state.presentation_generation != presentation.generation;
      sizing_state.presentation_generation = (selected ? presentation.generation : 0u);
      // The game also writes the wanted size outside Start: in its
      // FlexibleWindowed mode, InitRender sets it to the window's size.
      if (*wanted != sizing_state.last_written) {
        sizing_state.engine_wanted = *wanted;
      }
      // A plan made for an earlier request is not applied.
      const bool scaled = selected && installed.load(std::memory_order_acquire) && !failed.load(std::memory_order_acquire)
                          && state::IsEnabled() && plan.IsScaled() && plan.output == sizing_state.engine_wanted;
      // When not scaling, write back the game's last request, so a resize,
      // a recovery or a lost swapchain match returns to it. Only a backend
      // selected earlier is changed.
      const auto desired = (scaled ? plan.render : sizing_state.engine_wanted);
      // With changed video settings pending, Start replaces the wanted size.
      if (!game_request && desired.width != 0u && desired.height != 0u && *wanted != desired) {
        *wanted = desired;
        *flags |= engine::Value(engine::Field::BACKEND_FLAG_RESIZE);
      }
      sizing_state.last_written = *wanted;
    }
  }
  if (acquired) {
    logging::Info("native scaling backend matched presentation generation=", presentation.generation,
                  " render=", presentation.render_id, " view=", presentation.view_id);
  }
  backend_step(backend);
  if (!managed) return;
  const auto actual = *reinterpret_cast<const Size*>(backend + engine::Value(engine::Field::BACKEND_RENDER_SIZE));
  const std::unique_lock lock(sizing_state.mutex);
  if (sizing_state.backend != backend_address) return;
  if (game_request) {
    // Recorded here because the request can equal the size this mod wrote.
    sizing_state.engine_wanted = *wanted;
    sizing_state.last_written = *wanted;
  }
  if (sizing_state.actual != actual) {
    sizing_state.actual = actual;
    ++sizing_state.generation;
  }
  mip_bias.store(failed.load(std::memory_order_acquire) ? 0.f : sizing_state.requested.MipBias(actual), std::memory_order_release);
  const uint32_t output_width = sizing_state.requested.output.width;
  engine::level_of_detail::width_scale.store((actual.width != 0u && actual.width < output_width ? static_cast<float>(output_width) / static_cast<float>(actual.width) : 1.f), std::memory_order_relaxed);
  // Publish the new phase count before camera setup uses the resized scene.
  state::runtime_jitter_phases.store(sizing_state.requested.JitterPhaseCount(actual), std::memory_order_release);
}

inline void __fastcall HookDofMainExec(void* plugin, void* renderer, void* viewport) {
  const auto owner = engine::views::GetScope().owner;
  const bool promote = dof_settings_enable_filter != nullptr && dof_settings_quality_type != nullptr
                       && owner.main_view && owner.active_member && owner.presentation_matches
                       && owner.renderer == reinterpret_cast<uintptr_t>(renderer)
                       && owner.viewport == reinterpret_cast<uintptr_t>(viewport)
                       && !failed.load(std::memory_order_acquire)
                       && postprocess::depth_of_field::enhanced::HasRegisteredScene(owner.scene, owner.generation);
  struct PromoteGuard {
    int32_t* enable_filter = nullptr;
    int32_t* quality_type = nullptr;
    int32_t prev_enable_filter = 0;
    int32_t prev_quality_type = 0;
    explicit PromoteGuard(bool active) {
      if (!active) return;
      enable_filter = dof_settings_enable_filter;
      quality_type = dof_settings_quality_type;
      prev_enable_filter = *enable_filter;
      prev_quality_type = *quality_type;
      // Retail Extra High Post Processing sets EnableFilter=1 and QualityType=1,
      // preserving gameplay's 0x18 Limited Scatter adaptive aperture and CoC
      // limits while leaving g_enableScatterDof (cutscene/camera full scatter)
      // and UserEnable (+0x74, in-game DoF Off) untouched.
      *enable_filter = 1;
      *quality_type = 1;
    }
    ~PromoteGuard() {
      if (enable_filter != nullptr) {
        *enable_filter = prev_enable_filter;
      }
      if (quality_type != nullptr) {
        *quality_type = prev_quality_type;
      }
    }
    PromoteGuard(const PromoteGuard&) = delete;
    PromoteGuard& operator=(const PromoteGuard&) = delete;
  };
  const PromoteGuard guard(promote);
  dof_main_exec(plugin, renderer, viewport);
}

inline void __fastcall HookDofDraw(void* effect, const float* parameters) {
  const auto scope = engine::views::GetDofScope();
  const auto& owner = scope.scope.owner;
  Plan plan;
  bool main_view_match = false;
  {
    const std::shared_lock lock(sizing_state.mutex);
    // The depth-of-field scope identifies the view. The size checks confirm
    // its scene was built with the plan this backend currently applies.
    main_view_match = scope.matches_view && scope.effect == reinterpret_cast<uintptr_t>(effect)
                      && owner.main_view && owner.active_member && owner.presentation_matches;
    if (main_view_match && owner.backend == sizing_state.backend && owner.generation == sizing_state.presentation_generation
        && sizing_state.requested.render == sizing_state.actual
        && owner.render_size == std::array{sizing_state.actual.width, sizing_state.actual.height}) {
      plan = sizing_state.requested;
    }
  }
  const auto previous = active_dof;
  active_dof = {};
  std::array<float, 9> copied;
  const float* draw_parameters = parameters;
  constexpr size_t FLAGS_INDEX = 8u;
  constexpr uint32_t SCATTER_FLAG = 8u;
  constexpr uint32_t NEAR_RADIUS_CAP_FLAG = 1u;
  constexpr float NEAR_RADIUS_CAP = 6.f;
  const auto flags = std::bit_cast<uint32_t>(parameters[FLAGS_INDEX]);
  if (main_view_match
      && postprocess::depth_of_field::enhanced::TryBypassNativeDof(
          owner.scene, owner.generation, parameters, !failed.load(std::memory_order_acquire))) {
    active_dof = previous;
    return;
  }
  if (plan.IsScaled() && !failed.load(std::memory_order_acquire)) {
    if ((flags & SCATTER_FLAG) != 0u) {
      active_dof = {.plan = plan, .effect = scope.effect, .invocation = scope.invocation, .scene = owner.scene, .generation = owner.generation};
      std::memcpy(copied.data(), parameters, sizeof(copied));
      const float scale = static_cast<float>(plan.output.width) / static_cast<float>(plan.render.width);
      // The scatter converts these blur terms to pixels using the render
      // width. Scale them so they come out in output pixels.
      copied[0] *= scale;
      copied[5] *= scale;
      copied[6] *= scale;
      if ((flags & NEAR_RADIUS_CAP_FLAG) != 0u) {
        // The near-radius flag enables the native cap of width/1280*6.
        // Apply that cap in output units and prevent a second render-size cap.
        copied[5] = std::min(parameters[5], NEAR_RADIUS_CAP) * scale;
        copied[FLAGS_INDEX] = std::bit_cast<float>(flags & ~NEAR_RADIUS_CAP_FLAG);
      }
      draw_parameters = copied.data();
    } else {
      Fail("unsupported native depth-of-field path");
    }
  }
  dof_draw(effect, draw_parameters);
  active_dof = previous;
}

inline void __fastcall HookDofDimensions(void* resources, uint32_t width, uint32_t height) {
  // The scatter path passes its shared DgResources here. active_dof, set by
  // the enclosing HookDofDraw, says whether these rectangles need output size.
  if (active_dof.IsScaled() && Size{.width = width, .height = height} == active_dof.plan.render) {
    width = active_dof.plan.output.width;
    height = active_dof.plan.output.height;
  }
  dof_dimensions(resources, width, height);
}

inline void __fastcall HookDofSprites(void* effect, uint32_t width, uint32_t height, uint8_t level, char near_layer,
                                      float parameter6, float parameter7, float parameter8, float parameter9,
                                      float parameter10, float parameter11) {
  if (active_dof.IsScaled() && active_dof.effect == reinterpret_cast<uintptr_t>(effect)
      && Size{.width = width, .height = height} == active_dof.plan.render) {
    width = active_dof.plan.output.width;
    height = active_dof.plan.output.height;
  }
  dof_sprites(effect, width, height, level, near_layer, parameter6, parameter7, parameter8, parameter9, parameter10, parameter11);
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  engine::level_of_detail::Install();
  if (installed.load(std::memory_order_acquire)) return;
  if (!engine::Verified(REQUIREMENT)) {
    logging::Warn("the upscaling entries or structure fields did not verify; upscaling is off");
    return;
  }
  backend_step = reinterpret_cast<BackendStep>(engine::Address(engine::Entry::DG_START));
  backend_step_entry = reinterpret_cast<uintptr_t>(engine::Address(engine::Entry::DG_START));
  dof_main_exec = reinterpret_cast<DofMainExecFn>(engine::Address(engine::Entry::DEPTH_OF_FIELD_MAIN_EXEC));
  dof_draw = reinterpret_cast<DofDraw>(engine::Address(engine::Entry::DEPTH_OF_FIELD_DRAW));
  dof_dimensions = reinterpret_cast<DofDimensions>(engine::Address(engine::Entry::DEPTH_OF_FIELD_SET_RENDER_AREA));
  dof_sprites = reinterpret_cast<DofSprites>(engine::Address(engine::Entry::DEPTH_OF_FIELD_DRAW_SPRITE_SUB));
  dof_settings_enable_filter = reinterpret_cast<int32_t*>(engine::Address(engine::Entry::DEPTH_OF_FIELD_SETTINGS_ENABLE_FILTER));
  dof_settings_quality_type = reinterpret_cast<int32_t*>(engine::Address(engine::Entry::DEPTH_OF_FIELD_SETTINGS_QUALITY_TYPE));
  HMODULE pinned = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&HookBackendStep), &pinned)
      == FALSE) return;
  if (DetourTransactionBegin() != NO_ERROR) return;
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR
      || DetourAttach(reinterpret_cast<void**>(&backend_step), reinterpret_cast<void*>(HookBackendStep)) != NO_ERROR
      || DetourAttach(reinterpret_cast<void**>(&dof_main_exec), reinterpret_cast<void*>(HookDofMainExec)) != NO_ERROR
      || DetourAttach(reinterpret_cast<void**>(&dof_draw), reinterpret_cast<void*>(HookDofDraw)) != NO_ERROR
      || DetourAttach(reinterpret_cast<void**>(&dof_dimensions), reinterpret_cast<void*>(HookDofDimensions)) != NO_ERROR
      || DetourAttach(reinterpret_cast<void**>(&dof_sprites), reinterpret_cast<void*>(HookDofSprites)) != NO_ERROR) {
    DetourTransactionAbort();
    return;
  }
  if (DetourTransactionCommit() != NO_ERROR) return;
  installed.store(true, std::memory_order_release);
  logging::Info("installed native render-size and output-size DoF hooks");
}

inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  } else if (reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
    // The hooks stay installed. The module is pinned, so their code and
    // trampolines stay valid until the process exits.
  }
}

}  // namespace mgsv::reconstruction::resolution

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_RESOLUTION_HPP_
