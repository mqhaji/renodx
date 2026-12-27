// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_DRAW_DISTANCE_SETTINGS_HPP_
#define RENODX_GAMES_MGSV_DRAW_DISTANCE_SETTINGS_HPP_

#include <algorithm>

#include <include/reshade.hpp>

#include "../../../utils/settings.hpp"

namespace mgsv::draw_distance {

// Multiples of the game's distances: for shadows of the reach it sets in each
// area, for objects of the distances at Extra High. The sliders put the
// defaults in the middle.
struct State {
  float shadow_distance = 3.f;
  float object_distance = 2.f;
};

inline void AppendSettings(renodx::utils::settings::Settings* registry, State* settings_state) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "DrawDistanceShadows"; })) return;
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Options"; }),
      {
          new renodx::utils::settings::Setting{
              .key = "DrawDistanceShadows",
              .binding = &settings_state->shadow_distance,
              .default_value = 3.f,
              .label = "Shadow Distance",
              .section = "Draw Distance",
              .tooltip = "How far from the camera objects cast shadows in sunlight and moonlight, as a multiple of the game's distance. 1.0x is the game's. Shadows close to the camera stay as sharp; the rest get coarser as the distance grows. Uses more CPU time.",
              .min = 1.f,
              .max = 5.f,
              .format = "%.1fx",
          },
          new renodx::utils::settings::Setting{
              .key = "DrawDistanceObjects",
              .binding = &settings_state->object_distance,
              .default_value = 2.f,
              .label = "Object Distance",
              .section = "Draw Distance",
              .tooltip = "How far from the camera objects, plants and lights stay visible and keep their detailed models. 1.0x is the game's distance at Extra High. Replaces what the game's options or another mod set. Uses more CPU time.",
              .min = 1.f,
              .max = 3.f,
              .format = "%.1fx",
          },
      });
}

}  // namespace mgsv::draw_distance

#endif  // RENODX_GAMES_MGSV_DRAW_DISTANCE_SETTINGS_HPP_
