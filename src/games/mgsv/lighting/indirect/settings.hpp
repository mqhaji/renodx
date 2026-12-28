// SPDX-License-Identifier: MIT
// Copyright and license notices: README.md#credits-and-license.

#ifndef RENODX_GAMES_MGSV_LIGHTING_INDIRECT_SETTINGS_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_INDIRECT_SETTINGS_HPP_

#include <algorithm>

#include <include/reshade.hpp>

#include "../../../../utils/settings.hpp"
#include "../../shared.h"
#include "../logging.hpp"

// The Global Illumination controls.
namespace mgsv::lighting::indirect {

// Settings keep pointers into this storage, so it must outlive the registry.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) {
        return setting->key == "IndirectLightingMode";
      })) return;
  renodx::utils::settings::Settings additions = {
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingMode",
          .binding = &shader_injection->indirect_lighting_mode,
          .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
          .default_value = 1.f,
          .label = "Global Illumination",
          .section = "Indirect Lighting",
          .tooltip = "Enhanced adds ambient occlusion and diffuse light bounced from surfaces on screen, and replaces the game's screen-space reflections with ones traced from the finished image, with sky, fog and forward lighting. Reflection rays that leave the screen keep the game's environment reflection. In rain, wet surfaces darken and reflect the sky and the scene. With Sky on Enhanced, glass reflects the current sky and lights. It runs in the main view only and needs the RenoDX tone mapper, NRD.dll and temporal reconstruction.",
          .labels = {"Vanilla", "Enhanced"},
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseResolution",
          .binding = &shader_injection->diffuse_resolution,
          .value_type = renodx::utils::settings::SettingValueType::INTEGER,
          .default_value = 1.f,
          .label = "Diffuse Resolution",
          .section = "Indirect Lighting",
          .tooltip = "Share of the render's pixels the ambient occlusion and bounce light trace runs at: 1/4 halves each axis, 1/16 quarters it and 1/64 divides it by 8. Lower resolutions cost less but can lose thin geometry and contact detail. Reflections always trace at full resolution.",
          .labels = {"Full", "1/4", "1/16", "1/64"},
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingAmbientOcclusionStrength",
          .binding = &shader_injection->ambient_occlusion_strength,
          .default_value = 100.f,
          .label = "Ambient Occlusion Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "How much nearby geometry blocks the game's ambient light (sky and light probes). Direct light keeps its own shadows, and bounce light already accounts for what blocks it.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseBounceStrength",
          .binding = &shader_injection->diffuse_bounce_strength,
          .default_value = 100.f,
          .label = "Bounce Light Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "How much diffuse light surfaces on screen bounce onto each other. At 0%, ambient occlusion still applies.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingReflectionStrength",
          .binding = &shader_injection->reflection_strength,
          .default_value = 100.f,
          .label = "Reflection Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Blends from the game's environment reflection (0%) to the traced reflections (100%). The game's screen-space reflections stay off at every value.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingSpecularOcclusionStrength",
          .binding = &shader_injection->specular_occlusion_strength,
          .default_value = 100.f,
          .label = "Specular Occlusion Strength",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "How much a reflection ray that hits geometry blocks the game's environment reflection, including hits whose color is not on screen. Rays that leave the screen keep the environment, and reflections of what is on screen are not darkened again. It does not change tracing cost.",
          .max = 100.f,
          .parse = [](float value) { return value * 0.01f; },
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseSearchDirections",
          .binding = &shader_injection->diffuse_direction_count,
          .default_value = 2.f,
          .label = "Diffuse Search Directions",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Lines through each pixel along which ambient occlusion and bounce light search, both ways. More directions reduce noise at proportionally more cost.",
          .min = 1.f,
          .max = 8.f,
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseSamplesPerSide",
          .binding = &shader_injection->diffuse_samples_per_side,
          .default_value = 48.f,
          .label = "Diffuse Samples per Side",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Depth samples on each side of every search line, spaced closer near the pixel. More samples find smaller and thinner surfaces at proportionally more cost.",
          .min = 1.f,
          .max = 64.f,
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDiffuseMultipleBounces",
          .binding = &shader_injection->diffuse_multiple_bounces,
          .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
          .default_value = 1.f,
          .label = "Multiple Bounces",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Surfaces pass on the light they received in the previous frame, including its occlusion and bounce light, so light keeps bouncing instead of stopping after one bounce. Surfaces that just came into view bounce once for a frame.",
      },
      new renodx::utils::settings::Setting{
          .key = "IndirectLightingDebugView",
          .binding = &shader_injection->indirect_lighting_debug_view,
          .value_type = renodx::utils::settings::SettingValueType::INTEGER,
          .default_value = 0.f,
          .label = "Indirect Lighting Debug View",
          .section = "Indirect Lighting (Advanced)",
          .tooltip = "Diffuse views replace the diffuse light with a stage of ambient occlusion and bounce light: Occluded Share and Gathered Share are the parts of the hemisphere that geometry blocks and that sent light; Ambient Visibility is how much of the game's ambient light each color keeps. Reflection views show denoised and raw light, environment weights (which can exceed one), coverage of usable inputs (not ray hits), the game's environment reflection and specular visibility; Sky Openness is how much of the sky environment map stands in for the game's environment light. Magenta marks unavailable inputs.",
          .labels = {"Off", "Bounce Light", "Occluded Share", "Gathered Share", "Result Validity", "Bounce Source", "Ambient Occlusion", "Game Ambient Light", "Direct Diffuse", "Final Diffuse", "Ambient Input Validity", "Reflected Light", "Environment Weight", "Reflection Coverage", "Game Environment Reflection", "Specular Visibility", "Raw Reflections", "NRD Validation", "Ambient Visibility", "Sky Openness"},
      },
  };
  for (auto* setting : additions) {
    setting->is_enabled = [shader_injection] {
      return shader_injection->tone_map_type != 0.f && shader_injection->nrd_available >= 0.5f && shader_injection->d3d12_shaders_available >= 0.5f
             && shader_injection->reconstruction_mode != 0.f;
    };
    if (setting->key != "IndirectLightingMode") {
      setting->is_visible = [shader_injection] { return shader_injection->indirect_lighting_mode >= 0.5f; };
    }
    if (setting->value_type != renodx::utils::settings::SettingValueType::BOOLEAN) continue;
    setting->on_change_value = [setting](float, float current) {
      const bool enabled = current >= 0.5f;
      const char* state = (enabled ? "On" : "Off");
      if (setting->labels.size() == 2u) {
        state = setting->labels[enabled ? 1u : 0u].c_str();
      }
      LogLight(reshade::log::level::info, setting->label, " = ", state, " (", setting->key, ")");
    };
  }
  // The Vanilla tone mapper applies its curve before the reflection composite, the diffuse light
  // and reflections are denoised only by NRD, and NRD needs the camera records temporal
  // reconstruction keeps, so the mode is off without any of them. Explain that above the disabled
  // controls.
  additions.insert(additions.begin(), {
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs the RenoDX tone mapper. Set Tone Mapper to RenoDX to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->tone_map_type == 0.f; },
                                          },
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs NRD.dll version 4.18 in the game folder. Install it and restart the game to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->nrd_available < 0.5f; },
                                          },
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs Direct3D 12 Shader Model 6.8, which this GPU or Windows version does not provide. Update Windows and the graphics driver, then restart the game to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->d3d12_shaders_available < 0.5f; },
                                          },
                                          new renodx::utils::settings::Setting{
                                              .value_type = renodx::utils::settings::SettingValueType::TEXT,
                                              .label = "Global Illumination needs temporal reconstruction. Set Temporal Reconstruction to Analytical TAA, FSR or NVIDIA DLSS to use these settings.",
                                              .section = "Indirect Lighting",
                                              .tint = 0xFF0000,
                                              .is_visible = [shader_injection] { return shader_injection->reconstruction_mode == 0.f; },
                                          },
                                      });
  registry->insert(std::ranges::find_if(*registry, [](const auto* setting) {
                     return setting->section == "Options";
                   }),
                   additions.begin(), additions.end());
}

}  // namespace mgsv::lighting::indirect

#endif  // RENODX_GAMES_MGSV_LIGHTING_INDIRECT_SETTINGS_HPP_
