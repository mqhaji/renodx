// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_SETTINGS_HPP_
#define RENODX_GAMES_MGSV_WATER_SETTINGS_HPP_

#include <algorithm>

#include "../../../utils/settings.hpp"
#include "../shared.h"

namespace mgsv::water {

// Water on Enhanced needs the RenoDX tone mapper (CUSTOM_MGSV_ENHANCED_WATER):
// under the Vanilla tone mapper the scene copy holds the game's tone curve.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "WaterMode"; })) return;
  const auto is_enabled = [shader_injection] { return shader_injection->tone_map_type != 0.f; };
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Options"; }),
      {
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::TEXT,
              .label = "Water needs the RenoDX tone mapper. Set Tone Mapper to RenoDX to use these settings.",
              .section = "Water",
              .tint = 0xFF0000,
              .is_visible = [shader_injection] { return shader_injection->tone_map_type == 0.f; },
          },
          new renodx::utils::settings::Setting{
              .key = "WaterMode",
              .binding = &shader_injection->water_mode,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Water",
              .section = "Water",
              .tooltip = "Enhanced makes rivers, ponds and puddles look like water. Shallow water shows its bed, darker and bent by the surface, and deep water hides it. Water reflects what is on screen, the banks, trees, people and sky, more at a low angle and less when looking down into it; with Sky on Enhanced, it reflects the actual sky beyond the screen too. It also keeps what the screen has shown around you, so reflections carry on behind your character and past the screen's edge where you have looked before. Sunlight on water follows the clouds, the weather and the shadows around it, far away too with Shadows on Enhanced, and in sunlit shallow water the ripples cast moving bright patches on the bed. Rain leaves rings on the water. Fog over water is as smooth as over land. With Sky on Enhanced, the sea takes its color from the sun, the moon and the sky, mirrors the sky, and glitters in sunlight and moonlight.",
              .labels = {"Vanilla", "Enhanced"},
              .is_enabled = is_enabled,
          },
          new renodx::utils::settings::Setting{
              .key = "WaterCaustics",
              .binding = &shader_injection->water_caustics,
              .default_value = 100.f,
              .label = "Caustics",
              .section = "Water (Advanced)",
              .tooltip = "How strongly ripples focus sunlight into moving bright patches on the bed of shallow water. 0% turns them off.",
              .max = 100.f,
              .format = "%.0f%%",
              .is_enabled = is_enabled,
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = [shader_injection] { return shader_injection->water_mode >= 0.5f; },
          },
          new renodx::utils::settings::Setting{
              .key = "WaterDebugView",
              .binding = &shader_injection->water_debug_view,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 0.f,
              .label = "Water Debug View",
              .section = "Water (Advanced)",
              .tooltip = "Reflections shows what rivers, ponds and puddles reflect: the scene where a ray met it, tinted yellow where the screen no longer shows it and what it showed earlier is used, green where a ray ran behind something and what shows beside it stands in, red where a ray ended behind something and the sky or the game's reflection stands in, blue where a ray missed and the sky stands in, and dark blue where the game's reflection stands in. Panorama shows only what the screen showed earlier, for every ray: red where nothing is known, blue for the sky. Caustics shows how much the ripples focus the sun's light on the bed, in shade too: mid gray is no change.",
              .labels = {"Off", "Reflections", "Panorama", "Caustics"},
              .is_enabled = is_enabled,
              .is_visible = [shader_injection] { return shader_injection->water_mode >= 0.5f; },
          },
      });
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_SETTINGS_HPP_
