// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_SETTINGS_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_SETTINGS_HPP_

#include <algorithm>

#include "../../../utils/settings.hpp"
#include "../shared.h"

// The Atmosphere controls: unified Sky, Clouds, and Fog, plus tuning under Advanced.
namespace mgsv::atmosphere {

// Inserted after the lighting sections, before Options.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "AtmosphereMode"; })) return;
  const auto is_atmosphere_enhanced = [shader_injection] { return shader_injection->atmosphere_mode >= 0.5f; };
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Options"; }),
      {
          new renodx::utils::settings::Setting{
              .key = "AtmosphereMode",
              .binding = &shader_injection->atmosphere_mode,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Atmosphere",
              .section = "Atmosphere",
              .tooltip = "Enhanced unifies the physically based sky, linear-light clouds and cloud shadows, and volumetric fog with sun, cloud, terrain, and lamp shadows. With Global Illumination on Enhanced, it also enables crisp half-resolution near-field volumetric shafts and overcast skylighting. Vanilla draws the game's sky and fog; the cloud ports keep the game's light and sRGB-encoded blend.",
              .labels = {"Vanilla", "Enhanced"},
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogShadowStrength",
              .binding = &shader_injection->fog_shadow_strength,
              .default_value = 100.f,
              .label = "Fog Shadow Strength",
              .section = "Atmosphere (Advanced)",
              .tooltip = "How dark shadows are in the fog. At 100% they follow the weather: deep where the sun shines directly, softer in thick fog and rain. 0% removes fog shadows.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_atmosphere_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogHeightFalloff",
              .binding = &shader_injection->fog_height_falloff,
              .default_value = 100.f,
              .label = "Fog Height Falloff",
              .section = "Atmosphere (Advanced)",
              .tooltip = "How quickly the global haze thins out higher up. 0% keeps the game's uniform height.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_atmosphere_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogMistStrength",
              .binding = &shader_injection->fog_mist_strength,
              .default_value = 100.f,
              .label = "Ground / Valley Mist",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Water-droplet boundary-layer mist that pools in concave valleys overnight and at dawn (burning off in dry afternoons), forms a shallow sea-spray layer above Mother Base's ocean, intensifies in clouds and rain, and stays suppressed in sandstorms. 0% leaves only the global haze.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_atmosphere_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogUnevenness",
              .binding = &shader_injection->fog_unevenness,
              .default_value = 100.f,
              .label = "Fog Unevenness",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Drifting 3D banks, wisps, and self-shadowing across ground mist, rain, fog, and sandstorms. 0% keeps smooth density.",
              .max = 100.f,
              .format = "%.0f%%",
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = is_atmosphere_enhanced,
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
              .is_visible = is_atmosphere_enhanced,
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
              .is_visible = is_atmosphere_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereFogNearField",
              .binding = &shader_injection->fog_near_field,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Near-Field Volumetric Shafts",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Traces crisp half-resolution volumetric sunbeams and shadowed spotlight cones up to 140 m, filtered on D3D12 with depth-aware bilateral upsampling. Requires Global Illumination on Enhanced.",
              .labels = {"Off", "On"},
              .is_enabled = [shader_injection] {
                return shader_injection->indirect_lighting_mode >= 0.5f
                       && shader_injection->tone_map_type != 0.f
                       && shader_injection->nrd_available >= 0.5f
                       && shader_injection->d3d12_shaders_available >= 0.5f
                       && shader_injection->reconstruction_mode != 0.f;
              },
              .is_visible = is_atmosphere_enhanced,
          },
          new renodx::utils::settings::Setting{
              .key = "AtmosphereDebugView",
              .binding = &shader_injection->atmosphere_debug_view,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 0.f,
              .label = "Atmosphere Debug View",
              .section = "Atmosphere (Advanced)",
              .tooltip = "Diagnostic views for fog sun shadows, local lights, sky visibility, isolated near-field volumetric shafts, and the sky environment map.",
              .labels = {"Off", "Sun Shadows", "Local Lights", "Sky Visibility", "Near-Field Shafts", "Sky Environment Map"},
              .is_visible = is_atmosphere_enhanced,
          },
      });
}

}  // namespace mgsv::atmosphere

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_SETTINGS_HPP_
