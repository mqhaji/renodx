/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_SETTINGS_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_SETTINGS_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <system_error>
#include <utility>

#include <deps/imgui/imgui.h>

#include "../../../utils/settings.hpp"
#include "../reconstruction/fsr/runtime.hpp"
#include "../reconstruction/runtime.hpp"
#include "../reconstruction/state.hpp"
#include "dlss.hpp"
#include "fsr.hpp"
#include "generation.hpp"
#include "reflex.hpp"

// The Frame Generation and NVIDIA Reflex settings. The generator is stored
// outside the presets and read at startup, because the game's swap chain is
// created for it. Once the game runs with a generator, generation can be turned
// off and on again.
namespace mgsv::presentation {

struct Settings {
  float mode = 0.f;
  float frames = 0.f;
  float dlss_mode = 0.f;
  float debug_view = 0.f;
  float reflex = 1.f;
  renodx::utils::settings::Setting* mode_setting = nullptr;
};

// Why the selected mode (1 for AMD FSR, 2 for NVIDIA DLSS) generates no
// frames, or nullptr.
inline const char* UnavailableReason(uint32_t mode) {
  const uint32_t started = startup_mode.load(std::memory_order_acquire);
  if (started == 0u) return "Restart the game to start Frame Generation.";
  if (mode != started) return "Restart the game to change the generator.";
  static const std::array<bool, 2> INSTALLED = [] {
    const auto installed = [](std::initializer_list<const wchar_t*> files) {
      return std::ranges::all_of(files, [](const wchar_t* file) {
        std::error_code error;
        return std::filesystem::is_regular_file(reconstruction::fsr::GetDllDirectory() / file, error);
      });
    };
    return std::array<bool, 2>{
        installed({L"amd_fidelityfx_framegeneration_dx12.dll"}),
        installed({L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll", L"nvngx_dlssg.dll"}),
    };
  }();
  if (!INSTALLED[mode - 1u]) {
    return (mode == 1u
                ? "Add amd_fidelityfx_framegeneration_dx12.dll from AMD's FSR SDK beside mgsvtpp.exe, then restart the game."
                : "Add sl.interposer.dll, sl.common.dll, sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll and nvngx_dlssg.dll from NVIDIA's Streamline SDK beside mgsvtpp.exe, then restart the game.");
  }
  if (const char* reason = unavailable_reason.load(std::memory_order_acquire); reason != nullptr) return reason;
  // DLSS Frame Generation generates only while Reflex runs.
  if (const char* reason = reflex::UnavailableReason(); mode == 2u && reason != nullptr) return reason;
  if (!reconstruction::state::IsEnabled()) return "Frame Generation needs the scene's motion: select TAA, FSR or DLSS under Temporal Anti-Aliasing.";
  return nullptr;
}

// A dropdown for `setting`, which is hidden and saves the value.
inline renodx::utils::settings::Setting* Dropdown(renodx::utils::settings::Setting* setting, std::function<bool()> is_visible, std::function<bool(size_t)> option_enabled = nullptr) {
  return new renodx::utils::settings::Setting{
      .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
      .can_reset = false,
      .label = setting->label,
      .section = setting->section,
      .on_draw = [setting, option_enabled = std::move(option_enabled)] {
          const auto current = static_cast<size_t>(std::clamp(setting->GetValue(), 0.f, static_cast<float>(setting->labels.size() - 1u)));
          const bool open = ImGui::BeginCombo(setting->label.c_str(), setting->labels[current].c_str());
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            ImGui::SetTooltip("%s", setting->tooltip.c_str());
          }
          if (!open) return false;
          bool changed = false;
          for (size_t index = 0u; index < setting->labels.size(); ++index) {
            const bool selected = index == current;
            const bool enabled = (option_enabled == nullptr || option_enabled(index));
            if (!enabled) ImGui::BeginDisabled();
            if (ImGui::Selectable(setting->labels[index].c_str(), selected) && !selected && enabled) {
              changed = reconstruction::settings::UpdateSetting(setting, static_cast<float>(index));
            }
            if (!enabled) ImGui::EndDisabled();
            if (selected) {
              ImGui::SetItemDefaultFocus();
            }
          }
          ImGui::EndCombo();
          return changed; },
      .is_visible = std::move(is_visible),
  };
}

// Places the section under Temporal Anti-Aliasing, which reconstruction's
// settings put at the top of the menu.
inline void AppendSettings(renodx::utils::settings::Settings* registry, Settings* settings_state) {
  if (registry == nullptr || settings_state == nullptr || settings_state->mode_setting != nullptr) return;
  using renodx::utils::settings::Setting;
  using renodx::utils::settings::SettingValueType;

  settings_state->mode_setting = new Setting{
      .key = "FrameGenerationMode",
      .binding = &settings_state->mode,
      .value_type = SettingValueType::INTEGER,
      .default_value = 0.f,
      .label = "Frame Generation",
      .section = "Frame Generation",
      .tooltip = "Shows generated frames between the game's frames. Starting it or changing the generator takes a restart of the game; after that it can be turned off and on while the game runs. NVIDIA DLSS also turns on NVIDIA Reflex, which shortens the time from input to display.",
      .labels = {"Off", "AMD FSR", "NVIDIA DLSS"},
      .is_visible = [] { return false; },
  };
  auto* frames = new Setting{
      .key = "FrameGenerationFrames",
      .binding = &settings_state->frames,
      .value_type = SettingValueType::INTEGER,
      .default_value = 0.f,
      .label = "Generated Frames",
      .section = "Frame Generation",
      .tooltip = "How many frames DLSS shows for each of the game's. The GPU and its driver set the highest value; a setting above it gives that one.",
      .labels = {"2x", "3x", "4x", "5x", "6x"},
      .is_visible = [] { return false; },
  };
  auto* dlss_mode = new Setting{
      .key = "FrameGenerationDlssMode",
      .binding = &settings_state->dlss_mode,
      .value_type = SettingValueType::INTEGER,
      .default_value = 0.f,
      .label = "DLSS Mode",
      .section = "Frame Generation",
      .tooltip = "Fixed shows Generated Frames throughout. Auto does too, but DLSS stops generating while that would lower the frame rate. Dynamic lets DLSS choose, frame by frame, how many frames to generate to reach the display's refresh rate; where the GPU or driver does not run it, Auto is used.",
      .labels = {"Fixed", "Auto", "Dynamic"},
      .is_visible = [] { return false; },
  };
  auto* debug_view = new Setting{
      .key = "FrameGenerationDebugView",
      .binding = &settings_state->debug_view,
      .value_type = SettingValueType::INTEGER,
      .default_value = 0.f,
      .can_reset = false,
      .label = "Debug View",
      .section = "Frame Generation",
      .tooltip = "AMD's marks on generated frames. Tear Lines: a green bar on the left and a bar of changing color on the right. Reset Indicators: a red band along the top when the history starts again, a blue one when AMD detects a scene change. Pacing Lines: bars on the left that change with every shown frame. Inputs: AMD's grid of what the generator reads and builds, in place of the generated frame, where its version draws one.",
      .labels = {"Off", "Tear Lines", "Reset Indicators", "Pacing Lines", "Inputs"},
      .is_visible = [] { return false; },
  };
  auto* reflex_mode = new Setting{
      .key = "FrameGenerationReflex",
      .binding = &settings_state->reflex,
      .value_type = SettingValueType::INTEGER,
      .default_value = 1.f,
      .label = "NVIDIA Reflex Low Latency",
      .section = "Frame Generation",
      .tooltip = "Holds each frame's start until the GPU needs it, which keeps the time from input to display short. On + Boost also keeps the GPU's clocks high, at slightly higher power draw. While NVIDIA DLSS generates frames, Reflex stays On or On + Boost.",
      .labels = {"Off", "On", "On + Boost"},
      .is_visible = [] { return false; },
  };
  auto* reflex_dropdown = Dropdown(
      reflex_mode,
      [] { return reflex::UnavailableReason() != reflex::NO_NVIDIA; },
      [](size_t index) { return index != 0u || !reflex::KeptOn(); });
  reflex_dropdown->is_enabled = [] { return reflex::UnavailableReason() == nullptr; };
  const std::array<Setting*, 12> added = {
      settings_state->mode_setting,
      Dropdown(settings_state->mode_setting, [] { return true; }),
      new Setting{
          .value_type = SettingValueType::CUSTOM,
          .can_reset = false,
          .label = "Frame Generation Status",
          .section = "Frame Generation",
          .on_draw = [settings_state] {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.2f, 0.2f, 1.f));
            ImGui::TextWrapped("%s", UnavailableReason(static_cast<uint32_t>(settings_state->mode)));
            ImGui::PopStyleColor();
            return false; },
          .is_visible = [settings_state] { return settings_state->mode != 0.f && UnavailableReason(static_cast<uint32_t>(settings_state->mode)) != nullptr; },
      },
      dlss_mode,
      Dropdown(dlss_mode, [settings_state] { return settings_state->mode == 2.f; }),
      frames,
      Dropdown(frames, [settings_state] { return settings_state->mode == 2.f && settings_state->dlss_mode != 2.f; }),
      debug_view,
      Dropdown(debug_view, [settings_state] { return settings_state->mode == 1.f && startup_mode.load(std::memory_order_acquire) == 1u; }),
      reflex_mode,
      reflex_dropdown,
      new Setting{
          .value_type = SettingValueType::CUSTOM,
          .can_reset = false,
          .label = "NVIDIA Reflex Low Latency Status",
          .section = "Frame Generation",
          .on_draw = [] {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.2f, 0.2f, 1.f));
            ImGui::TextWrapped("%s", reflex::UnavailableReason());
            ImGui::PopStyleColor();
            return false; },
          // Not when the Frame Generation note already says it.
          .is_visible = [settings_state] {
            const char* reason = reflex::UnavailableReason();
            return reason != nullptr && reason != reflex::NO_NVIDIA && (settings_state->mode == 0.f || reason != UnavailableReason(static_cast<uint32_t>(settings_state->mode))); },
      },
  };
  // Outside the presets, and drawn above the preset selector.
  for (auto* setting : added) {
    setting->is_global = true;
    setting->is_sticky = true;
  }
  registry->insert(std::ranges::find_if(*registry, [](const Setting* setting) { return setting->section == "Presets"; }), added.begin(), added.end());
}

// Called at each Present with the settings as they are now.
inline void ApplySettings(const Settings& settings_state) {
  generate.store(settings_state.mode != 0.f && static_cast<uint32_t>(settings_state.mode) == startup_mode.load(std::memory_order_relaxed), std::memory_order_relaxed);
  dlss::generated_frames.store(static_cast<uint32_t>(settings_state.frames) + 1u, std::memory_order_relaxed);
  dlss::generation_mode.store(static_cast<sl::DLSSGMode>(std::min(static_cast<uint32_t>(settings_state.dlss_mode), 2u) + 1u), std::memory_order_relaxed);
  reflex::wanted.store(static_cast<uint32_t>(settings_state.reflex), std::memory_order_relaxed);
  static constexpr std::array<uint32_t, 5> DEBUG_VIEWS = {0u, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_TEAR_LINES, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_RESET_INDICATORS, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_PACING_LINES, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_VIEW};
  fsr::debug_flags.store(DEBUG_VIEWS[std::min(static_cast<size_t>(settings_state.debug_view), DEBUG_VIEWS.size() - 1u)], std::memory_order_relaxed);
}

}  // namespace mgsv::presentation

#endif  // RENODX_GAMES_MGSV_PRESENTATION_SETTINGS_HPP_
