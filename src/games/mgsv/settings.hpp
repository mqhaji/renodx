/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#pragma once

// The core menu (output, tone mapping, color grading, effects, links) and the
// "Off" preset that returns every feature to the vanilla look. Setting callbacks
// keep raw pointers to the registry, ShaderInjectData and output state, so those
// must outlive the settings.

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>

#include <deps/imgui/imgui.h>

#include "../../utils/date.hpp"
#include "../../utils/mutex.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/settings.hpp"
#include "presentation/output/output.hpp"
#include "reconstruction/output_size/runtime.hpp"
#include "shared.h"

namespace mgsv::settings {

inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection,
                           mgsv::presentation::output::State* output_state) {
  if (std::ranges::any_of(*registry, [](auto* setting) {
        return setting->key == "OutputMode";
      })) return;

  registry->insert(
      registry->end(),
      {
          new renodx::utils::settings::Setting{
              .key = "OutputMode",
              .binding = &output_state->mode,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 1.f,
              .can_reset = false,
              .label = "Output Mode",
              .section = "Output",
              .tooltip = "Selects SDR gamma 2.2 or HDR10 PQ output.",
              .labels = {"SDR", "HDR"},
              .on_change_value = [shader_injection, output_state](float, float) {
                mgsv::presentation::output::SyncOutputMode(shader_injection, *output_state);
              },
          },
          output_state->peak_nits_setting = new renodx::utils::settings::Setting{
              .key = "ToneMapPeakNits",
              .binding = &shader_injection->peak_white_nits,
              .default_value = 1000.f,
              .can_reset = false,
              .label = "Peak Brightness",
              .section = "Output",
              .tooltip = "Sets the value of peak white in nits",
              .min = 48.f,
              .max = 4000.f,
              .is_enabled = [shader_injection, output_state]() {
                return mgsv::presentation::output::IsHDROutputSelected(*output_state) && shader_injection->tone_map_type != 0.f;
              },
          },
          output_state->game_nits_setting = new renodx::utils::settings::Setting{
              .key = "ToneMapGameNits",
              .binding = &shader_injection->diffuse_white_nits,
              .default_value = 203.f,
              .label = "Game Brightness",
              .section = "Output",
              .tooltip = "Sets the value of 100% white in nits",
              .min = 48.f,
              .max = 500.f,
              .is_enabled = [output_state]() { return mgsv::presentation::output::IsHDROutputSelected(*output_state); },
          },
          output_state->ui_nits_setting = new renodx::utils::settings::Setting{
              .key = "ToneMapUINits",
              .binding = &shader_injection->graphics_white_nits,
              .default_value = 203.f,
              .label = "UI Brightness",
              .section = "Output",
              .tooltip = "Sets the brightness of UI and HUD elements in nits",
              .min = 48.f,
              .max = 500.f,
              .is_enabled = [output_state]() { return mgsv::presentation::output::IsHDROutputSelected(*output_state); },
          },
          new renodx::utils::settings::Setting{
              .key = "UIVisibility",
              .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
              .label = "UI Visibility",
              .section = "Output",
              .tooltip = "Shows or hides game menus, text, and HUD for this session. Starts at Show each launch. The RenoDX overlay and menu input remain available while hidden.",
              .on_draw = [] {
                int visibility = (reconstruction::output_size::ui_visible.load(std::memory_order_relaxed) ? 1 : 0);
                if (ImGui::SliderInt("UI Visibility", &visibility, 0, 1, visibility == 0 ? "Hide" : "Show", ImGuiSliderFlags_NoInput)) {
                  reconstruction::output_size::ui_visible.store(visibility != 0, std::memory_order_relaxed);
                }
                // This control has no saved value. It applies immediately, and
                // returning false keeps the preset from being marked as changed.
                return false;
              },
          },
          new renodx::utils::settings::Setting{
              .key = "GammaCorrection",
              .binding = &shader_injection->gamma_correction,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 1.f,
              .label = "SDR EOTF Emulation",
              .section = "Output",
              .tooltip = "Emulates a 2.2 EOTF (use with HDR or sRGB)",
              .labels = {"Off", "2.2"},
          },
          new renodx::utils::settings::Setting{
              .key = "ToneMapType",
              .binding = &shader_injection->tone_map_type,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 1.f,
              .label = "Tone Mapper",
              .section = "Tone Mapping",
              .tooltip = "Sets the tone mapper type",
              .labels = {"Vanilla", "RenoDX"},
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeExposure",
              .binding = &shader_injection->tone_map_exposure,
              .default_value = 1.f,
              .label = "Exposure",
              .section = "Color Grading",
              .max = 2.f,
              .format = "%.2f",
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeHighlights",
              .binding = &shader_injection->tone_map_highlights,
              .default_value = 50.f,
              .label = "Highlights",
              .section = "Color Grading",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeHighlightContrast",
              .binding = &shader_injection->tone_map_contrast_highlights,
              .default_value = 50.f,
              .label = "Highlight Contrast",
              .section = "Color Grading",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeShadows",
              .binding = &shader_injection->tone_map_shadows,
              .default_value = 50.f,
              .label = "Shadows",
              .section = "Color Grading",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeShadowContrast",
              .binding = &shader_injection->tone_map_contrast_shadows,
              .default_value = 50.f,
              .label = "Shadow Contrast",
              .section = "Color Grading",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeContrast",
              .binding = &shader_injection->tone_map_contrast,
              .default_value = 50.f,
              .label = "Contrast",
              .section = "Color Grading",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeSaturation",
              .binding = &shader_injection->tone_map_saturation,
              .default_value = 50.f,
              .label = "Saturation",
              .section = "Color Grading",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeHighlightSaturation",
              .binding = &shader_injection->tone_map_highlight_saturation,
              .default_value = 50.f,
              .label = "Highlight Saturation",
              .section = "Color Grading",
              .tooltip = "Adds or removes highlight color.",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeDechroma",
              .binding = &shader_injection->tone_map_dechroma,
              .default_value = 0.f,
              .label = "Dechroma",
              .section = "Color Grading",
              .tooltip = "Controls highlight desaturation due to overexposure.",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.01f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeFlare",
              .binding = &shader_injection->tone_map_flare,
              .default_value = 0.f,
              .label = "Flare",
              .section = "Color Grading",
              .tooltip = "Flare/Glare Compensation",
              .max = 100.f,
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
              .parse = [](float value) { return value * 0.01f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeScene",
              .binding = &shader_injection->scene_grade_strength,
              .default_value = 100.f,
              .label = "Scene Grading",
              .section = "Color Grading",
              .tooltip = "Selects the strength of the game's custom scene grading.",
              .max = 100.f,
              .parse = [](float value) { return value * 0.01f; },
          },
          new renodx::utils::settings::Setting{
              .key = "ColorGradeSceneScaling",
              .binding = &shader_injection->scene_grade_scaling,
              .default_value = 100.f,
              .label = "Scene Grading Scaling",
              .section = "Color Grading",
              .tooltip = "Scales the scene grading to full range when size is clamped.",
              .max = 100.f,
              .parse = [](float value) { return value * 0.01f; },
          },
          new renodx::utils::settings::Setting{
              .key = "FxMotionBlurStrength",
              .binding = &shader_injection->motion_blur_strength,
              .default_value = 100.f,
              .label = "Motion Blur",
              .section = "Effects",
              .tooltip = "Halved while frame generation shows generated frames.",
              .min = 0.f,
              .max = 100.f,
              .parse = [](float value) { return value * 0.01f; },
          },
          new renodx::utils::settings::Setting{
              .key = "FxFilmGrainStrength",
              .binding = &shader_injection->film_grain_strength,
              .default_value = 0.f,
              .label = "Film Grain",
              .section = "Effects",
              .max = 100.f,
              .parse = [](float value) { return value * 0.02f; },
          },
          new renodx::utils::settings::Setting{
              .key = "FxDitherStrength",
              .binding = &shader_injection->dither_strength,
              .default_value = 100.f,
              .label = "Output Dithering",
              .section = "Effects",
              .tooltip = "Reduces 10-bit PQ and gamma banding using spatiotemporal blue-noise TPDF dithering. 100 is one 10-bit step; 0 turns it off.",
              .max = 100.f,
              .parse = [](float value) { return value * 0.01f; },
          },
          new renodx::utils::settings::Setting{
              .key = "FxFireMode",
              .binding = &shader_injection->fire_mode,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 1.f,
              .label = "Fire",
              .section = "Effects",
              .tooltip = "Vanilla flames are much dimmer than the light they cast. Enhanced gives flames, fireballs and embers the color and brightness of real fire. Enhanced needs the RenoDX tone mapper.",
              .labels = {"Vanilla", "Enhanced"},
              .is_enabled = [shader_injection]() { return shader_injection->tone_map_type != 0.f; },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "Reset All",
              .section = "Options",
              .group = "button-line-1",
              .on_change = [registry, shader_injection, output_state]() {
                reconstruction::output_size::ui_visible.store(true, std::memory_order_relaxed);
                for (auto* setting : *registry) {
                  if (setting->key.empty()) continue;
                  if (setting->is_global) continue;
                  if (!setting->can_reset) continue;
                  if (!setting->HasNumericValue()) continue;
                  const std::unique_lock lock(renodx::utils::mutex::global_mutex);
                  setting->Set(setting->default_value)->Write();
                }
                mgsv::presentation::output::SyncOutputMode(shader_injection, *output_state);
              },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "RenoDX Discord",
              .section = "Links",
              .group = "button-line-2",
              .tint = 0x5865F2,
              .on_change = []() {
                renodx::utils::platform::LaunchURL("https://discord.gg/", "Ce9bQHQrSV");
              },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "HDR Den Discord",
              .section = "Links",
              .group = "button-line-2",
              .tint = 0x5865F2,
              .on_change = []() {
                renodx::utils::platform::LaunchURL("https://discord.gg/", "5WZXDpmbpP");
              },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "More Mods",
              .section = "Links",
              .group = "button-line-2",
              .tint = 0x2B3137,
              .on_change = []() {
                renodx::utils::platform::LaunchURL("https://github.com/clshortfuse/renodx/wiki/Mods");
              },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "GitHub",
              .section = "Links",
              .group = "button-line-2",
              .tint = 0x2B3137,
              .on_change = []() {
                renodx::utils::platform::LaunchURL("https://github.com/clshortfuse/renodx");
              },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "Musa's Ko-Fi",
              .section = "Links",
              .group = "button-line-3",
              .tint = 0xFF5A16,
              .on_change = []() { renodx::utils::platform::LaunchURL("https://ko-fi.com/musaqh"); },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::BUTTON,
              .label = "ShortFuse's Ko-Fi",
              .section = "Links",
              .group = "button-line-3",
              .tint = 0xFF5A16,
              .on_change = []() { renodx::utils::platform::LaunchURL("https://ko-fi.com/shortfuse"); },
          },
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::TEXT,
              .label = std::string("Build: ") + renodx::utils::date::ISO_DATE_TIME,
              .section = "About",
          },
      });
}

inline void ApplyPresetOff(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection,
                           const mgsv::presentation::output::State& output_state) {
  constexpr auto PRESET_VALUES = std::to_array<std::pair<const char*, float>>({
      {"OutputMode", 0.f},
      {"ToneMapType", 0.f},
      {"ToneMapPeakNits", 203.f},
      {"ToneMapGameNits", 203.f},
      {"ToneMapUINits", 203.f},
      {"GammaCorrection", 0.f},
      {"ColorGradeExposure", 1.f},
      {"ColorGradeHighlights", 50.f},
      {"ColorGradeHighlightContrast", 50.f},
      {"ColorGradeShadows", 50.f},
      {"ColorGradeShadowContrast", 50.f},
      {"ColorGradeContrast", 50.f},
      {"ColorGradeSaturation", 50.f},
      {"ColorGradeHighlightSaturation", 50.f},
      {"ColorGradeDechroma", 0.f},
      {"ColorGradeFlare", 0.f},
      {"ColorGradeScene", 100.f},
      {"ColorGradeSceneScaling", 0.f},
      {"FxBloomStrength", 100.f},
      {"FxBloomType", 0.f},
      {"FxDepthOfFieldType", 0.f},
      {"FxFilmGrainStrength", 0.f},
      {"FxDitherStrength", 0.f},
      {"FxFireMode", 0.f},
      {"FxMotionBlurStrength", 100.f},
      {"DirectLightingShadowsMode", 0.f},
      {"IndirectLightingMode", 0.f},
      {"AtmosphereMode", 0.f},
      {"AtmosphereDebugView", 0.f},
      {"WaterMode", 0.f},
      {"DrawDistanceShadows", 1.f},
      {"DrawDistanceObjects", 1.f},
  });
  reconstruction::output_size::ui_visible.store(true, std::memory_order_relaxed);
  {
    const std::unique_lock lock(renodx::utils::mutex::global_mutex);
    for (const auto& [key, value] : PRESET_VALUES) {
      const auto setting = std::ranges::find_if(*registry, [key](auto* entry) {
        return entry->key == key;
      });
      if (setting != registry->end()) {
        (*setting)->Set(value)->Write();
      }
    }
  }
  mgsv::presentation::output::SyncOutputMode(shader_injection, output_state);
}

}  // namespace mgsv::settings
