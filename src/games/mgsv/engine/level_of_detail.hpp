// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_LEVEL_OF_DETAIL_HPP_
#define RENODX_GAMES_MGSV_ENGINE_LEVEL_OF_DETAIL_HPP_

#include <windows.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"
#include "views.hpp"

// How far away the engine draws objects, plants and lights, and where it
// changes to simpler models. An object shows while (distance - bias) * pixels
// <= size * width term, and models change at distances in proportion to the
// width term, so scaling the width term and the biases by one number scales
// every distance by it. The width term follows the view's width: under
// upscaling the main view gets that of a native view at output size.
namespace mgsv::engine::level_of_detail {

inline constexpr std::array REQUIRED_ENTRIES = {
    engine::Entry::VIEWPORT_CALC_LOD_PARAMETER,
    engine::Entry::VIEWPORT_GET_DRAW_LOD_PARAMETER,
    engine::Entry::VIEWPORT_GET_MODEL_LOD_PARAMETER,
    engine::Entry::VIEWPORT_GET_SHADOW_LOD_PARAMETER,
    engine::Entry::VIEWPORT_GET_REJECT_WIDTH,
    engine::Entry::LOD_REJECTION_WIDTH,
    engine::Entry::MODEL_REJECTION_BIAS,
    engine::Entry::CLONE_REJECTION_BIAS,
    engine::Entry::TREE_LOD_LENGTH_SCALE,
    engine::Entry::LOCAL_LIGHT_REJECTION_BIAS,
};
inline constexpr std::array REQUIRED_FIELDS = {
    engine::Field::VIEWPORT_LOD_SCALE_1,
    engine::Field::VIEWPORT_LOD_SCALE_2,
    engine::Field::VIEWPORT_LOD_SCALE_3,
};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Object Distance and level of detail under upscaling", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// Set from the settings each Present: a multiple of the distances at Extra
// High, or 0 to leave the engine's alone.
static std::atomic<float> distance_scale = 0.f;
// Output width over render width, set when the backend applies a size.
static std::atomic<float> width_scale = 1.f;

namespace internal {

using CalcLod = void(__fastcall*)(uint8_t* viewport);
// The getters return four floats; the first is the width term.
using GetLodParameters = float*(__fastcall*)(const uint8_t* viewport, float* parameters);
using GetRejectWidth = float(__fastcall*)(const uint8_t* viewport);
static CalcLod calc_lod = nullptr;
static GetLodParameters get_draw_lod = nullptr;
static GetLodParameters get_model_lod = nullptr;
static GetLodParameters get_shadow_lod = nullptr;
static GetRejectWidth get_reject_width = nullptr;

// The main view and its scale, set by HookCalcLod on the build thread before
// the view's jobs start, and read by the getters those jobs call.
static std::atomic<uintptr_t> main_viewport = 0u;
static std::atomic<float> main_scale = 1.f;

// What the engine keeps for all views: a fixed width for their width terms, 0
// to follow each view; the biases of models, plants and lights; and the scale
// of the trees' model changes. The game changes them only with its graphics
// options, to the same values in every area. Object Distance replaces what the
// options or another tool set with multiples of the values at Extra High: 128,
// 250, 2 and 200 for the last four. These are a hair above, so that a value
// the options set is told from one written here.
struct Distance {
  engine::Entry entry = engine::Entry::COUNT;
  float extra_high = 0.f;
  // Bits, since the width is an integer. No distance has every bit set, so the
  // first frame records what is there.
  uint32_t replaced = 0u;
  uint32_t written = ~0u;
};
static std::array distances = {
    Distance{.entry = engine::Entry::LOD_REJECTION_WIDTH, .extra_high = 0.f},
    Distance{.entry = engine::Entry::MODEL_REJECTION_BIAS, .extra_high = 128.01f},
    Distance{.entry = engine::Entry::CLONE_REJECTION_BIAS, .extra_high = 250.01f},
    Distance{.entry = engine::Entry::TREE_LOD_LENGTH_SCALE, .extra_high = 2.0001f},
    Distance{.entry = engine::Entry::LOCAL_LIGHT_REJECTION_BIAS, .extra_high = 200.01f},
};

// CalcLodParameter stores three scales in the view, from its width or from one
// fixed width for every view when that global is set; four getters compute one
// more term from the same width each time. buildRendering calls
// CalcLodParameter just before InitViewport, so the main view is the one view
// tracking matched in the previous frame. Other views keep their width terms.
static void __fastcall HookCalcLod(uint8_t* viewport) {
  const auto address = reinterpret_cast<uintptr_t>(viewport);
  if (engine::views::GetPresentationOwner().viewport != address) {
    calc_lod(viewport);
    // A view that is no longer the main view gets its own level of detail.
    auto expected = address;
    main_viewport.compare_exchange_strong(expected, 0u, std::memory_order_acq_rel);
    return;
  }
  const float distance = distance_scale.load(std::memory_order_relaxed);
  for (auto& [entry, extra_high, replaced, written] : distances) {
    auto* value = reinterpret_cast<uint32_t*>(engine::Address(entry));
    // A value not written here is the game's or another tool's.
    if (*value != written) {
      replaced = *value;
    }
    written = (distance == 0.f ? replaced : std::bit_cast<uint32_t>(extra_high * distance));
    if (*value != written) {
      *value = written;
    }
  }
  calc_lod(viewport);
  // The fixed width does not depend on the render size.
  const bool follows_view = *reinterpret_cast<const int32_t*>(engine::Address(engine::Entry::LOD_REJECTION_WIDTH)) == 0;
  const float scale = (distance == 0.f ? 1.f : distance) * (follows_view ? width_scale.load(std::memory_order_relaxed) : 1.f);
  main_scale.store(scale, std::memory_order_relaxed);
  main_viewport.store(address, std::memory_order_release);
  for (const auto field : REQUIRED_FIELDS) {
    *reinterpret_cast<float*>(viewport + engine::Value(field)) *= scale;
  }
}

static float GetViewScale(const uint8_t* viewport) {
  return (reinterpret_cast<uintptr_t>(viewport) == main_viewport.load(std::memory_order_acquire) ? main_scale.load(std::memory_order_relaxed) : 1.f);
}

template <GetLodParameters* ORIGINAL>
static float* __fastcall HookGetLodParameters(const uint8_t* viewport, float* parameters) {
  (*ORIGINAL)(viewport, parameters);
  parameters[0] *= GetViewScale(viewport);
  return parameters;
}

static float __fastcall HookGetRejectWidth(const uint8_t* viewport) {
  return get_reject_width(viewport) * GetViewScale(viewport);
}

}  // namespace internal

// Runs when the game's device is created. The hooks stay for the life of the
// process, so this DLL is pinned.
inline bool Install() {
  static std::mutex mutex;
  static bool installed = false;
  const std::scoped_lock lock(mutex);
  if (installed) return true;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvLod: the level-of-detail entries or view fields did not verify; objects keep the game's distances.");
    return false;
  }
  HMODULE pinned = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&internal::HookCalcLod), &pinned)
      == FALSE) return false;
  internal::calc_lod = reinterpret_cast<internal::CalcLod>(engine::Address(engine::Entry::VIEWPORT_CALC_LOD_PARAMETER));
  internal::get_draw_lod = reinterpret_cast<internal::GetLodParameters>(engine::Address(engine::Entry::VIEWPORT_GET_DRAW_LOD_PARAMETER));
  internal::get_model_lod = reinterpret_cast<internal::GetLodParameters>(engine::Address(engine::Entry::VIEWPORT_GET_MODEL_LOD_PARAMETER));
  internal::get_shadow_lod = reinterpret_cast<internal::GetLodParameters>(engine::Address(engine::Entry::VIEWPORT_GET_SHADOW_LOD_PARAMETER));
  internal::get_reject_width = reinterpret_cast<internal::GetRejectWidth>(engine::Address(engine::Entry::VIEWPORT_GET_REJECT_WIDTH));
  try {
    renodx::utils::detour::Install(std::array{
        renodx::utils::detour::Function(&internal::calc_lod, internal::HookCalcLod),
        renodx::utils::detour::Function(&internal::get_draw_lod, internal::HookGetLodParameters<&internal::get_draw_lod>),
        renodx::utils::detour::Function(&internal::get_model_lod, internal::HookGetLodParameters<&internal::get_model_lod>),
        renodx::utils::detour::Function(&internal::get_shadow_lod, internal::HookGetLodParameters<&internal::get_shadow_lod>),
        renodx::utils::detour::Function(&internal::get_reject_width, internal::HookGetRejectWidth),
    });
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvLod: level-of-detail hook installation failed; objects keep the game's distances.");
    return false;
  }
  installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvLod: installed the level-of-detail hooks.");
  return true;
}

}  // namespace mgsv::engine::level_of_detail

#endif  // RENODX_GAMES_MGSV_ENGINE_LEVEL_OF_DETAIL_HPP_
