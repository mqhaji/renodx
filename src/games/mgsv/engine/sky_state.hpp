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
#include "exposure.hpp"
#include "image.hpp"

// What the physical sky takes from the engine. Each time the engine turns the
// main sky draw's context into shader values, the hook keeps the sun's
// direction, the sun's and moon's lux, the weather's cloudiness and the loaded
// location from the game's script variables. A second hook keeps the weather's
// sky color sun scale, the factor the engine puts on the sky's level next to
// pi and the body's lux. A third keeps the exposure the engine gives the fog,
// for the fog's passes and the sky environment map. Two more keep the
// weather's cloudiness as it is set and, while the physical sky is drawn, the
// share of the sun's and moon's light it leaves on surfaces. Three give
// the light's deferred pass and the draws lit forward that share, and one
// keeps the light and its color, so the sky can pass on what was taken
// (WithheldLight). The last makes the ambient light the engine finds for
// each object drawn forward follow the physical sky (AmbientChange).
namespace mgsv::engine::sky_state {

inline constexpr std::array REQUIRED_ENTRIES = {
    Entry::SKY_DRAW_CONTEXT_PARAMETERS,
    Entry::SKY_DRAW_CONTEXT_PARAMETERS_RETURN,
    Entry::SKY_RAYLEIGH_HEIGHT,
    Entry::SKY_COLOR_SUN_SCALE_SET,
    Entry::SKY_CLOUDINESS_SET,
    Entry::SKY_LIGHT_SUN_SCALE_SET,
    Entry::DIRECTIONAL_LIGHT_UPDATE_COLOR,
    Entry::DIRECTIONAL_LIGHT_DEFERRED_PARAMETERS,
    Entry::DIRECTIONAL_LIGHT_FORWARD_PARAMETERS,
    Entry::DIRECTIONAL_LIGHT_PRIMITIVE_PARAMETERS,
    Entry::APPROXIMATED_LIGHT_SET_SEARCH_RESULT,
    Entry::FOG_EXTERNAL_PARAMETERS,
    Entry::SCRIPT_VARS_GET,
    Entry::SCRIPT_VARS,
    Entry::SEND_LOCATION_AND_MISSION_CODE,
};
inline constexpr std::array REQUIRED_FIELDS = {Field::SKY_DRAW_CONTEXT_LIGHT_DIRECTION, Field::SKY_DRAW_CONTEXT_CLOUDINESS, Field::SKY_DRAW_CONTEXT_INTENSITY,
                                               Field::DIRECTIONAL_LIGHT_SOURCE, Field::LIGHT_PARAMETERS, Field::LIGHT_COLOR, Field::LIGHT_DIRECTIONAL_LAST_READ, Field::APPROXIMATED_LIGHT_AMBIENT_MEAN,
                                               Field::FOG_EXTERNAL_PARAMETERS_EXPOSURE, Field::SCRIPT_VARS_LOCATION, Field::VIEWPORT_VIEW};
inline constexpr Requirement REQUIREMENT = {.feature = "Sky", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// The sunLux and moonLux of Mother Base's atmosphere, read from the running
// game, used until the hook has seen a body at its full lux.
inline constexpr float DEFAULT_SUN_LUX = 100000.f;
inline constexpr float DEFAULT_MOON_LUX = 50.f;

struct State {
  // Toward the sun, y up. The engine places the moon opposite.
  std::array<float, 3> toward_sun = {0.f, 1.f, 0.f};
  // The bodies' lux without the fades the engine gives the sky around the
  // hand-over from the sun to the moon.
  float sun_lux = DEFAULT_SUN_LUX;
  float moon_lux = DEFAULT_MOON_LUX;
  // The weight of the context's cloudy medium: 0 in sunny weather, 1 in any other.
  float cloudiness = 0.f;
  // The level the sky draw gets is pi x lux x this; 1 is the entity default.
  float sky_color_sun_scale = 1.f;
  // The sun's or moon's light on surfaces before the weather's scale, in lux.
  std::array<float, 3> directional_light_color = {};
  // The share of that light its deferred pass gets
  // (HookDeferredLightParameters), and the part of the weather's scale that
  // is kept off surfaces.
  float beam_share = 1.f;
  float withheld_light_scale = 0.f;
  // TppDefine.LOCATION_ID: 10 Afghanistan, 20 Africa, 30 Cyprus, 50 Mother
  // Base; 0 before the script variables exist.
  uint16_t location = 0u;
  // The main view's camera height in meters, in CAMERA_HEIGHT_STEP steps.
  float camera_height = 0.f;
  uint64_t updates = 0u;
};

// Set by the sky's host while its tables are published, so the sky draws show
// the physical sky.
inline std::atomic<bool> physical_sky_drawn = false;
// Set at Present while the ambient light follows the physical sky (Global
// Illumination on Enhanced), which then carries the light taken off surfaces.
inline std::atomic<bool> ambient_follows_sky = false;

// What a closed sky leaves of the sun's or moon's beam on surfaces. Not 0,
// which BEAM_SHARE_STEP's factor could not raise again.
inline constexpr float DECK_BEAM_SHARE = 1.f / 256.f;
// The most the share changes in one call, so a setting or a sky that stops
// being drawn does not snap the light on surfaces.
inline constexpr float BEAM_SHARE_STEP = 1.0625f;

// The share of the sun's or moon's light in the draws lit forward, set once
// per Present with shader_injection.sun_beam_share, so the ports that need the
// whole light (clouds, river reflections) can undo it.
inline std::atomic<float> forward_beam_share = 1.f;

// Per channel, the physical sky's light over the game's sky light on a surface
// that faces up and on one that faces down.
struct AmbientChange {
  std::array<float, 3> up = {1.f, 1.f, 1.f};
  std::array<float, 3> down = {1.f, 1.f, 1.f};

  bool operator==(const AmbientChange&) const = default;
};

// Small enough not to show, large enough that walking does not recompute the
// sky's tables every frame.
inline constexpr float CAMERA_HEIGHT_STEP = 25.f;

namespace internal {

using SkyDrawParameters = uint32_t*(__fastcall*)(void* plugin, uint32_t* result, void* context, void* parameters);
using WeatherSetter = void(__fastcall*)(void* job, float value, void* name, void* extra);
using UpdateLightColor = bool(__fastcall*)(void* controller, void* context);
using LightParameters = void(__fastcall*)(void* dg, void* viewport, const uint8_t* light);
using ForwardLightParameters = void(__fastcall*)(void* dg, const uint8_t* light, void* viewport);
using SetLightSearchResult = void(__fastcall*)(float* approximated_light, const void* found);
using FogParameters = void(__fastcall*)(void* viewport, void* fog, float light_scale, uint8_t* external);

// The hooked functions.
struct Originals {
  SkyDrawParameters sky_draw_parameters = nullptr;
  WeatherSetter set_sky_color_sun_scale = nullptr;
  WeatherSetter set_cloudiness = nullptr;
  WeatherSetter set_sky_light_sun_scale = nullptr;
  UpdateLightColor update_light_color = nullptr;
  LightParameters deferred_light_parameters = nullptr;
  ForwardLightParameters forward_light_parameters = nullptr;
  ForwardLightParameters primitive_light_parameters = nullptr;
  SetLightSearchResult set_light_search_result = nullptr;
  FogParameters fog_parameters = nullptr;
};

struct HookState {
  std::shared_mutex mutex;
  Originals originals;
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
static AmbientChange ambient_change;
static std::atomic<float> sky_color_sun_scale = 1.f;
static std::atomic<float> fog_exposure = 0.f;
static std::atomic<float> weather_cloudiness = 0.f;
// The sun's and moon's light's parameter block; compared, never read.
static std::atomic<const uint8_t*> weather_light = nullptr;

// Called by the weather and by cutscenes.
static void __fastcall HookSetSkyColorSunScale(void* job, float scale, void* name, void* extra) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  sky_color_sun_scale.store(scale, std::memory_order_relaxed);
  hooks.originals.set_sky_color_sun_scale(job, scale, name, extra);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// The weather calls this just ahead of HookSetSkyLightSunScale.
static void __fastcall HookSetCloudiness(void* job, float cloudiness, void* name, void* extra) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  weather_cloudiness.store(cloudiness, std::memory_order_relaxed);
  hooks.originals.set_cloudiness(job, cloudiness, name, extra);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// Called by the weather and by cutscenes with the weather's scale of the
// sun's or moon's light on surfaces. A closed sky passes no beam: the share
// left for the deferred pass falls with the cloudiness, the rest is withheld.
static void __fastcall HookSetSkyLightSunScale(void* job, float scale, void* name, void* extra) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  float wanted_share = 1.f;
  if (physical_sky_drawn.load(std::memory_order_acquire) && ambient_follows_sky.load(std::memory_order_acquire)) {
    wanted_share = std::lerp(1.f, DECK_BEAM_SHARE, std::clamp(weather_cloudiness.load(std::memory_order_relaxed), 0.f, 1.f));
  }
  float share = 1.f;
  {
    const std::scoped_lock lock(state_mutex);
    share = std::clamp(wanted_share, state.beam_share / BEAM_SHARE_STEP, state.beam_share * BEAM_SHARE_STEP);
    state.beam_share = share;
    state.withheld_light_scale = scale * (1.f - share);
  }
  hooks.originals.set_sky_light_sun_scale(job, scale, name, extra);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// As much of a directional light's parameter block as the engine reads, with
// aligned loads.
struct alignas(16) LightBlock {
  std::array<uint8_t, Value(Field::LIGHT_DIRECTIONAL_LAST_READ) + sizeof(float)> bytes;
};

// The sun's and moon's light with a share of its color, copied to scaled; any
// other light as it is.
static const uint8_t* ScaleWeatherLight(const uint8_t* light, float share, LightBlock* scaled) {
  if (light != weather_light.load(std::memory_order_relaxed)) return light;
  std::memcpy(scaled->bytes.data(), light, scaled->bytes.size());
  std::array<float, 3> color;
  std::memcpy(color.data(), light + Value(Field::LIGHT_COLOR), sizeof(color));
  for (float& channel : color) {
    channel *= share;
  }
  std::memcpy(scaled->bytes.data() + Value(Field::LIGHT_COLOR), color.data(), sizeof(color));
  return scaled->bytes.data();
}

// Called ahead of each directional light's deferred pass.
static void __fastcall HookDeferredLightParameters(void* dg, void* viewport, const uint8_t* light) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  float share;
  {
    const std::scoped_lock lock(state_mutex);
    share = state.beam_share;
  }
  LightBlock scaled;
  hooks.originals.deferred_light_parameters(dg, viewport, ScaleWeatherLight(light, share, &scaled));
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// Called once per view ahead of the models drawn forward (glass, clouds).
static void __fastcall HookForwardLightParameters(void* dg, const uint8_t* light, void* viewport) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  LightBlock scaled;
  hooks.originals.forward_light_parameters(dg, ScaleWeatherLight(light, forward_beam_share.load(std::memory_order_relaxed), &scaled), viewport);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// Likewise ahead of the particles, liquids and rivers.
static void __fastcall HookPrimitiveLightParameters(void* dg, const uint8_t* light, void* viewport) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  LightBlock scaled;
  hooks.originals.primitive_light_parameters(dg, ScaleWeatherLight(light, forward_beam_share.load(std::memory_order_relaxed), &scaled), viewport);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// Called from jobs for each object drawn forward, with the light found where it
// is. Its ambient light is two colors, from above and from below, stored as
// half their difference and their mean. The game takes them from its light
// probes there, or from its sky; both follow the sky's change.
static void __fastcall HookSetLightSearchResult(float* approximated_light, const void* found) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  hooks.originals.set_light_search_result(approximated_light, found);
  AmbientChange change;
  {
    const std::scoped_lock lock(state_mutex);
    change = ambient_change;
  }
  // Without a change the game's values stay as they are, unrounded.
  if (change != AmbientChange{}) {
    float* const half_difference = approximated_light;
    float* const mean = approximated_light + (Value(Field::APPROXIMATED_LIGHT_AMBIENT_MEAN) / sizeof(float));
    for (size_t channel = 0u; channel < 3u; ++channel) {
      const float up = (mean[channel] + half_difference[channel]) * change.up[channel];
      const float down = (mean[channel] - half_difference[channel]) * change.down[channel];
      half_difference[channel] = (up - down) * 0.5f;
      mean[channel] = (up + down) * 0.5f;
    }
  }
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

// Called each frame for the sun's and moon's light on surfaces. The engine
// leaves the light's color before the weather's scale at the controller's
// start.
static bool __fastcall HookUpdateLightColor(void* controller, void* context) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  const bool updated = hooks.originals.update_light_color(controller, context);
  // The light whose deferred pass HookDeferredLightParameters dims.
  const uint8_t* light;
  std::memcpy(&light, static_cast<const uint8_t*>(controller) + Value(Field::DIRECTIONAL_LIGHT_SOURCE), sizeof(light));
  const uint8_t* parameters;
  std::memcpy(&parameters, light + Value(Field::LIGHT_PARAMETERS), sizeof(parameters));
  weather_light.store(parameters, std::memory_order_relaxed);
  {
    const std::scoped_lock lock(state_mutex);
    std::memcpy(state.directional_light_color.data(), controller, sizeof(state.directional_light_color));
  }
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
  return updated;
}

// Called once a frame for the main view while the map has a volumetric fog.
static void __fastcall HookFogParameters(void* viewport, void* fog, float light_scale, uint8_t* external) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  hooks.originals.fog_parameters(viewport, fog, light_scale, external);
  float exposure;
  std::memcpy(&exposure, external + Value(Field::FOG_EXTERNAL_PARAMETERS_EXPOSURE), sizeof(exposure));
  const auto scene_exposure = exposure::Latest();
  if (scene_exposure.active && scene_exposure.post_scale > 0.f) {
    exposure /= scene_exposure.post_scale;
    std::memcpy(external + Value(Field::FOG_EXTERNAL_PARAMETERS_EXPOSURE), &exposure, sizeof(exposure));
  }
  fog_exposure.store(exposure, std::memory_order_relaxed);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

static uint32_t* __fastcall HookSkyDrawParameters(void* plugin, uint32_t* result, void* context, void* parameters) {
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
      // The sine of the light's height over the horizon.
      const float light_height = -travel[1] / length;
      // The sky's light is the sun until the sun is 8.2 degrees down, then
      // the moon, which is then as high up and never has 1000 lux.
      const bool light_is_moon = light_height >= 0.14f && lux <= 1000.f;
      // The sun is where the light comes from, or opposite the moon.
      const float toward_sun_scale = (light_is_moon ? 1.f : -1.f) / length;
      next.toward_sun = {toward_sun_scale * travel[0], toward_sun_scale * travel[1], toward_sun_scale * travel[2]};
      // The engine fades the sun out from 7.9 degrees down and the moon in up
      // to 8.8 degrees up; away from those the lux is the body's.
      if (light_is_moon) {
        if (light_height > 0.16f) {
          next.moon_lux = lux;
        }
      } else if (light_height > -0.13f) {
        next.sun_lux = lux;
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
                                        next.location, next.cloudiness, next.sky_color_sun_scale, next.toward_sun[0], next.toward_sun[1], next.toward_sun[2], next.sun_lux, next.moon_lux)
                                .c_str());
    }
  }
  auto* const returned = hooks.originals.sky_draw_parameters(plugin, result, context, parameters);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
  return returned;
}

// The hooks, for installing and removing them together.
static auto Detours() {
  return std::array{renodx::utils::detour::Function(&hooks.originals.sky_draw_parameters, HookSkyDrawParameters),
                    renodx::utils::detour::Function(&hooks.originals.set_sky_color_sun_scale, HookSetSkyColorSunScale),
                    renodx::utils::detour::Function(&hooks.originals.set_cloudiness, HookSetCloudiness),
                    renodx::utils::detour::Function(&hooks.originals.set_sky_light_sun_scale, HookSetSkyLightSunScale),
                    renodx::utils::detour::Function(&hooks.originals.update_light_color, HookUpdateLightColor),
                    renodx::utils::detour::Function(&hooks.originals.deferred_light_parameters, HookDeferredLightParameters),
                    renodx::utils::detour::Function(&hooks.originals.forward_light_parameters, HookForwardLightParameters),
                    renodx::utils::detour::Function(&hooks.originals.primitive_light_parameters, HookPrimitiveLightParameters),
                    renodx::utils::detour::Function(&hooks.originals.set_light_search_result, HookSetLightSearchResult),
                    renodx::utils::detour::Function(&hooks.originals.fog_parameters, HookFogParameters)};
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

// For the objects drawn forward from now on.
inline void SetAmbientChange(const AmbientChange& change) {
  const std::scoped_lock lock(internal::state_mutex);
  internal::ambient_change = change;
}

// What the engine multiplies the fog's light by where it multiplies a
// surface's by the scene's exposure: the scene's exposure times an authored
// offset that holds the fog near one level while the view adapts. 0 until
// the fog has updated, and the last value while the engine does not update
// it.
inline float FogExposure() {
  return internal::fog_exposure.load(std::memory_order_relaxed);
}

// The sun's or moon's light that a closed sky keeps off surfaces, on level
// ground under the body's true height, in lux (the engine's light can be held
// higher). The sky's deck passes it on (atmosphere/sky/runtime.hpp), and where
// no sky map is drawn the ambient light adds it
// (lighting/indirect/chain.hpp). The body above the horizon is as high as the
// sun is far from it.
inline std::array<float, 3> WithheldLight(const State& state) {
  const float level = state.withheld_light_scale * std::abs(state.toward_sun[1]);
  return {state.directional_light_color[0] * level, state.directional_light_color[1] * level, state.directional_light_color[2] * level};
}

inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return true;
  if (!Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvSky: the sky draw context entries did not verify; the game's sky stays.");
    return false;
  }
  internal::hooks.originals = {
      .sky_draw_parameters = reinterpret_cast<internal::SkyDrawParameters>(Address(Entry::SKY_DRAW_CONTEXT_PARAMETERS)),
      .set_sky_color_sun_scale = reinterpret_cast<internal::WeatherSetter>(Address(Entry::SKY_COLOR_SUN_SCALE_SET)),
      .set_cloudiness = reinterpret_cast<internal::WeatherSetter>(Address(Entry::SKY_CLOUDINESS_SET)),
      .set_sky_light_sun_scale = reinterpret_cast<internal::WeatherSetter>(Address(Entry::SKY_LIGHT_SUN_SCALE_SET)),
      .update_light_color = reinterpret_cast<internal::UpdateLightColor>(Address(Entry::DIRECTIONAL_LIGHT_UPDATE_COLOR)),
      .deferred_light_parameters = reinterpret_cast<internal::LightParameters>(Address(Entry::DIRECTIONAL_LIGHT_DEFERRED_PARAMETERS)),
      .forward_light_parameters = reinterpret_cast<internal::ForwardLightParameters>(Address(Entry::DIRECTIONAL_LIGHT_FORWARD_PARAMETERS)),
      .primitive_light_parameters = reinterpret_cast<internal::ForwardLightParameters>(Address(Entry::DIRECTIONAL_LIGHT_PRIMITIVE_PARAMETERS)),
      .set_light_search_result = reinterpret_cast<internal::SetLightSearchResult>(Address(Entry::APPROXIMATED_LIGHT_SET_SEARCH_RESULT)),
      .fog_parameters = reinterpret_cast<internal::FogParameters>(Address(Entry::FOG_EXTERNAL_PARAMETERS)),
  };
  internal::hooks.main_return = Address(Entry::SKY_DRAW_CONTEXT_PARAMETERS_RETURN);
  internal::hooks.script_vars = reinterpret_cast<const uint8_t* const*>(Address(Entry::SCRIPT_VARS));
  try {
    renodx::utils::detour::Install(internal::Detours());
  } catch (const std::system_error&) {
    internal::hooks.originals = {};
    reshade::log::message(reshade::log::level::warning, "MgsvSky: the sky state hooks failed to install; the game's sky stays.");
    return false;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvSky: installed the sky draw context, sky color sun scale, cloudiness, sky light sun scale, light color, deferred and forward light, forward ambient light and fog exposure hooks.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return true;
  try {
    renodx::utils::detour::Uninstall(internal::Detours());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvSky: the sky state hooks' removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
  internal::hooks.originals = {};
  return true;
}

}  // namespace mgsv::engine::sky_state

#endif  // RENODX_GAMES_MGSV_ENGINE_SKY_STATE_HPP_
