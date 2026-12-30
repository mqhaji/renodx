// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_SETTINGS_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_SETTINGS_HPP_

#include <algorithm>
#include <atomic>
#include <cstdint>

#include "../../../utils/settings.hpp"
#include "../engine/render_targets.hpp"
#include "../shared.h"

// The Atmosphere controls: Fog and Sky, and their tuning under Advanced.
namespace mgsv::atmosphere {

// Inserted after the lighting sections, before Options.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "AtmosphereFogMode"; })) return;
  const auto is_fog_enhanced = [shader_injection] { return shader_injection->fog_mode >= 0.5f; };
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Options"; }),
      {
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogMode",
              .binding = &shader_injection->fog_mode,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Fog",
              .section = "Atmosphere",
              .tooltip = "Enhanced makes the fog react to light: shadows cut through it, lamps light it, it thins out higher up, and thick fog drifts. Each weather and time of day keeps the game's fog colors and amount.",
              .labels = {"Vanilla", "Enhanced"},
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::TEXT,
              .label = "Restart the game to finish changing Fog.",
              .section = "Atmosphere",
              .tint = 0xFF0000,
              .is_visible = [shader_injection] {
                const uint32_t cells = engine::render_targets::fog_volume_cells.load(std::memory_order_acquire);
                return cells != 0u && shader_injection->fog_mode >= 0.5f && cells != engine::render_targets::ENHANCED_FOG_CELLS;
              },
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereSkyMode",
              .binding = &shader_injection->sky_mode,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Sky",
              .section = "Atmosphere",
              .tooltip = "Enhanced draws a physically based sky for the time of day and weather, with the sun and moon as lit discs, blends the clouds with it in linear light, which keeps their bright edges, and lets the clouds cast moving shadows on the world and in the fog. With Global Illumination on Enhanced, the sun's and moon's light under an overcast sky, in rain, fog and sandstorms arrives as soft light from the sky, without shadows. Vanilla draws the game's sky and clouds.",
              .labels = {"Vanilla", "Enhanced"},
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogShadowStrength",
              .binding = &shader_injection->fog_shadow_strength,
              .default_value = 100.f,
              .label = "Fog Shadow Strength",
              .section = "Atmosphere (Advanced)",
              .tooltip = "How dark shadows are in the fog. At 100% they follow the weather: deep where the sun shines directly, faint in thick fog and rain. 0% is the game's fog, which has no shadows.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_fog_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogHeightFalloff",
              .binding = &shader_injection->fog_height_falloff,
              .default_value = 100.f,
              .label = "Fog Height Falloff",
              .section = "Atmosphere (Advanced)",
              .tooltip = "How quickly the fog thins out higher up, as real haze does. 0% is the game's fog, which is equally thick at every height.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_fog_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogUnevenness",
              .binding = &shader_injection->fog_unevenness,
              .default_value = 100.f,
              .label = "Fog Unevenness",
              .section = "Atmosphere (Advanced)",
              .tooltip = "How patchy thick fog and sandstorms are, with drifting banks and wisps. Clear weather is not affected. 0% is the game's even fog.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_fog_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogLocalLights",
              .binding = &shader_injection->fog_local_lights,
              .default_value = 100.f,
              .label = "Local Lights in Fog",
              .section = "Atmosphere (Advanced)",
              .tooltip = "How brightly lamps and spotlights light the fog around them. 0% turns this off. Only works while Shadows is set to Enhanced.",
              .max = 100.f,
              .format = "%.0f%%",
              .is_enabled = [shader_injection] { return shader_injection->shadows_mode >= 0.5f; },
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_fog_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogTerrainShadows",
              .binding = &shader_injection->fog_terrain_shadows,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Fog Terrain Shadows",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Lets hills and mountains cast shadows into the fog across the whole map. Most visible when the sun or moon is low. Off keeps only nearby shadows.",
              .labels = {"Off", "On"},
              .is_visible = is_fog_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogDebugView",
              .binding = &shader_injection->fog_debug_view,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 0.f,
              .label = "Fog Debug View",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Sun Shadows shows where the fog is lit by the sun or moon (white) and where it is in shadow (black). Local Lights shows only the light lamps and spotlights add to the fog. Sky Visibility shows how much of the sky reaches each fog cell.",
              .labels = {"Off", "Sun Shadows", "Local Lights", "Sky Visibility"},
              .is_visible = is_fog_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereSkyDebugView",
              .binding = &shader_injection->sky_debug_view,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 0.f,
              .label = "Sky Debug View",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Environment Map draws the sky from the sky environment map, which should look like the sky without the sun and moon, and shows the whole map in the top left corner.",
              .labels = {"Off", "Environment Map"},
              .is_visible = [shader_injection] { return shader_injection->sky_mode >= 0.5f; },
          },
      });
}

}  // namespace mgsv::atmosphere

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_SETTINGS_HPP_
