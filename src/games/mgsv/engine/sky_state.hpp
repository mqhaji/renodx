// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_SKY_STATE_HPP_
#define RENODX_GAMES_MGSV_ENGINE_SKY_STATE_HPP_

#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <numbers>
#include <shared_mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"

// What the physical sky takes from the engine. Each time the engine turns the
// main sky draw's context into shader values, the hook keeps the sun's
// direction, the sun's and moon's lux, the weather's cloudiness and the loaded
// location from the game's script variables. A second hook keeps the weather's
// sky color sun scale, the factor the engine puts on the sky's level next to
// pi and the body's lux. A third keeps the exposure the engine gives the fog,
// for the fog's passes and the sky environment map.
namespace mgsv::engine::sky_state {

inline constexpr std::array REQUIRED_ENTRIES = {
    Entry::SKY_DRAW_CONTEXT_PARAMETERS,
    Entry::SKY_DRAW_CONTEXT_PARAMETERS_RETURN,
    Entry::SKY_RAYLEIGH_HEIGHT,
    Entry::SKY_COLOR_SUN_SCALE_SET,
    Entry::FOG_EXTERNAL_PARAMETERS,
    Entry::SCRIPT_VARS_GET,
    Entry::SCRIPT_VARS,
    Entry::SEND_LOCATION_AND_MISSION_CODE,
};
inline constexpr std::array REQUIRED_FIELDS = {Field::SKY_DRAW_CONTEXT_LIGHT_DIRECTION, Field::SKY_DRAW_CONTEXT_CLOUDINESS, Field::SKY_DRAW_CONTEXT_INTENSITY,
                                               Field::FOG_EXTERNAL_PARAMETERS_EXPOSURE, Field::SCRIPT_VARS_LOCATION, Field::VIEWPORT_VIEW};
inline constexpr Requirement REQUIREMENT = {.feature = "Sky", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// The sunLux and moonLux of Mother Base's atmosphere, read from the running
// game, used until the hook has seen a body at its full lux.
inline constexpr float DEFAULT_SUN_LUX = 100000.f;
inline constexpr float DEFAULT_MOON_LUX = 50.f;

struct State {
  // Toward the sun, y up. The engine places the moon opposite.
  std::array<float, 3> sun = {0.f, 1.f, 0.f};
  // The bodies' lux without the fades the engine gives the sky around the
  // hand-over from the sun to the moon.
  float sun_lux = DEFAULT_SUN_LUX;
  float moon_lux = DEFAULT_MOON_LUX;
  // The weight of the context's cloudy medium: 0 in sunny weather, 1 in any other.
  float cloudiness = 0.f;
  // The level the sky draw gets is pi x lux x this; 1 is the entity default.
  float sky_color_sun_scale = 1.f;
  // TppDefine.LOCATION_ID: 10 Afghanistan, 20 Africa, 30 Cyprus, 50 Mother
  // Base; 0 before the script variables exist.
  uint16_t location = 0u;
  // The main view's camera height in meters, in CAMERA_HEIGHT_STEP steps.
  float camera_height = 0.f;
  uint64_t updates = 0u;
};

// Small enough not to show, large enough that walking does not recompute the
// sky's tables every frame.
inline constexpr float CAMERA_HEIGHT_STEP = 25.f;

namespace internal {

using Parameters = uint32_t*(__fastcall*)(void* plugin, uint32_t* result, void* context, void* parameters);
using SetScale = void(__fastcall*)(void* job, float scale, void* name, void* extra);
using FogParameters = void(__fastcall*)(void* viewport, void* fog, float light_scale, uint8_t* external);

struct HookState {
  std::shared_mutex mutex;
  Parameters parameters = nullptr;
  SetScale set_scale = nullptr;
  FogParameters fog_parameters = nullptr;
  // The call from the main sky draw. The atmosphere's sky drawer also calls
  // the hooked function, with a light it blends between the sun and the moon.
  const void* main_return = nullptr;
  const uint8_t* const* script_vars = nullptr;
  bool installed = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;

static std::mutex state_mutex;
static State state;
static std::atomic<float> sky_color_sun_scale = 1.f;
static std::atomic<float> fog_exposure = 0.f;

// Called by the weather and by cutscenes.
static void __fastcall HookSetScale(void* job, float scale, void* name, void* extra) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  sky_color_sun_scale.store(scale, std::memory_order_relaxed);
  hooks.set_scale(job, scale, name, extra);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// Called once a frame for the main view while the map has a volumetric fog.
static void __fastcall HookFogParameters(void* viewport, void* fog, float light_scale, uint8_t* external) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  hooks.fog_parameters(viewport, fog, light_scale, external);
  float exposure;
  std::memcpy(&exposure, external + Value(Field::FOG_EXTERNAL_PARAMETERS_EXPOSURE), sizeof(exposure));
  fog_exposure.store(exposure, std::memory_order_relaxed);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

static uint32_t* __fastcall HookParameters(void* plugin, uint32_t* result, void* context, void* parameters) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  if (context != nullptr && _ReturnAddress() == hooks.main_return) {
    const auto* const bytes = static_cast<const uint8_t*>(context);
    const float scale = sky_color_sun_scale.load(std::memory_order_relaxed);
    float cloudiness;
    float intensity;
    std::memcpy(&cloudiness, bytes + Value(Field::SKY_DRAW_CONTEXT_CLOUDINESS), sizeof(cloudiness));
    std::memcpy(&intensity, bytes + Value(Field::SKY_DRAW_CONTEXT_INTENSITY), sizeof(intensity));
    // The context holds the direction the light travels.
    std::array<float, 3> travel;
    std::memcpy(travel.data(), bytes + Value(Field::SKY_DRAW_CONTEXT_LIGHT_DIRECTION), sizeof(travel));
    const float length = std::sqrt((travel[0] * travel[0]) + (travel[1] * travel[1]) + (travel[2] * travel[2]));
    uint16_t location = 0u;
    if (const uint8_t* vars = *hooks.script_vars; vars != nullptr) {
      std::memcpy(&location, vars + Value(Field::SCRIPT_VARS_LOCATION), sizeof(location));
    }
    const std::scoped_lock lock(state_mutex);
    State next = state;
    if (location != state.location) {
      next.sun_lux = DEFAULT_SUN_LUX;
      next.moon_lux = DEFAULT_MOON_LUX;
    }
    next.location = location;
    next.cloudiness = cloudiness;
    next.sky_color_sun_scale = scale;
    // A scale of 0 leaves no lux to tell the sun from the moon by.
    if (length > 0.f && intensity > 0.f) {
      const float lux = intensity / (std::numbers::pi_v<float> * std::max(scale, 1e-4f));
      const float up = -travel[1] / length;
      // The sky's light is the sun until the sun is 8.2 degrees down, then
      // the moon, which is then as high up and never has 1000 lux.
      const float sign = up < 0.14f || lux > 1000.f ? -1.f : 1.f;
      next.sun = {sign * travel[0] / length, sign * travel[1] / length, sign * travel[2] / length};
      // The engine fades the sun out from 7.9 degrees down and the moon in up
      // to 8.8 degrees up; away from those the lux is the body's own.
      if (sign < 0.f && up > -0.13f) {
        next.sun_lux = lux;
      } else if (sign > 0.f && up > 0.16f) {
        next.moon_lux = lux;
      }
    }
    ++next.updates;
    state = next;
    // The weather moves these slowly; log when one has moved by 2% since the
    // last log, and every location change.
    static State logged;
    static uint32_t logs = 0u;
    const auto moved = [](float a, float b) { return std::abs(a - b) > 0.02f * std::max(std::abs(a), std::abs(b)); };
    if (next.location != logged.location
        || (logs < 32u && (logs == 0u || std::abs(next.cloudiness - logged.cloudiness) > 0.02f || moved(next.sky_color_sun_scale, logged.sky_color_sun_scale) || moved(next.sun_lux, logged.sun_lux) || moved(next.moon_lux, logged.moon_lux)))) {
      ++logs;
      logged = next;
      reshade::log::message(reshade::log::level::info,
                            std::format("MgsvSky: location {}, cloudiness {:.3g}, sky color sun scale {:.4g}, sun ({:.3f}, {:.3f}, {:.3f}), sun lux {:.4g}, moon lux {:.4g}",
                                        next.location, next.cloudiness, next.sky_color_sun_scale, next.sun[0], next.sun[1], next.sun[2], next.sun_lux, next.moon_lux)
                                .c_str());
    }
  }
  auto* const returned = hooks.parameters(plugin, result, context, parameters);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
  return returned;
}

}  // namespace internal

// From the main view's sky draw: the height of its eye, from its viewport's
// (a fox::gr::Viewport) view matrix.
inline void ReadCameraHeight(uintptr_t viewport) {
  if (viewport == 0u) return;
  {
    const std::shared_lock lock(internal::hooks.mutex);
    if (!internal::hooks.installed) return;
  }
  std::array<float, 16> view;
  std::memcpy(view.data(), reinterpret_cast<const uint8_t*>(viewport) + Value(Field::VIEWPORT_VIEW), sizeof(view));  // NOLINT(performance-no-int-to-ptr)
  const float height = -((view[12] * view[4]) + (view[13] * view[5]) + (view[14] * view[6]));
  if (!std::isfinite(height)) return;
  const std::scoped_lock lock(internal::state_mutex);
  internal::state.camera_height = std::round(height / CAMERA_HEIGHT_STEP) * CAMERA_HEIGHT_STEP;
}

// The last state the engine gave; updates is 0 until the first.
inline State Get() {
  const std::scoped_lock lock(internal::state_mutex);
  return internal::state;
}

// What the engine multiplies the fog's light by where it multiplies a
// surface's by the scene's exposure: the scene's exposure times an authored
// offset that holds the fog near one level while the view adapts. 0 until
// the fog has updated, and the last value while the engine does not update
// it.
inline float FogExposure() {
  return internal::fog_exposure.load(std::memory_order_relaxed);
}

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvSky: the sky draw context entries did not verify; the game's sky stays.");
    return false;
  }
  internal::hooks.parameters = reinterpret_cast<internal::Parameters>(Address(Entry::SKY_DRAW_CONTEXT_PARAMETERS));
  internal::hooks.set_scale = reinterpret_cast<internal::SetScale>(Address(Entry::SKY_COLOR_SUN_SCALE_SET));
  internal::hooks.fog_parameters = reinterpret_cast<internal::FogParameters>(Address(Entry::FOG_EXTERNAL_PARAMETERS));
  internal::hooks.main_return = Address(Entry::SKY_DRAW_CONTEXT_PARAMETERS_RETURN);
  internal::hooks.script_vars = reinterpret_cast<const uint8_t* const*>(Address(Entry::SCRIPT_VARS));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.parameters, internal::HookParameters),
                                              renodx::utils::detour::Function(&internal::hooks.set_scale, internal::HookSetScale),
                                              renodx::utils::detour::Function(&internal::hooks.fog_parameters, internal::HookFogParameters)});
  } catch (const std::system_error&) {
    internal::hooks.parameters = nullptr;
    internal::hooks.set_scale = nullptr;
    internal::hooks.fog_parameters = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvSky: the sky draw context hook failed to install; the game's sky stays.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvSky: installed the sky draw context, sky color sun scale and fog exposure hooks.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hooks.parameters, internal::HookParameters),
                                                renodx::utils::detour::Function(&internal::hooks.set_scale, internal::HookSetScale),
                                                renodx::utils::detour::Function(&internal::hooks.fog_parameters, internal::HookFogParameters)});
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvSky: the sky draw context hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.parameters = nullptr;
  internal::hooks.set_scale = nullptr;
  internal::hooks.fog_parameters = nullptr;
  return true;
}

}  // namespace mgsv::engine::sky_state

#endif  // RENODX_GAMES_MGSV_ENGINE_SKY_STATE_HPP_
