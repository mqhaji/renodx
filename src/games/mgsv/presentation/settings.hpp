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
#include <functional>
#include <string>
#include <utility>

#include <deps/imgui/imgui.h>

#include "../../../utils/settings.hpp"
#include "../reconstruction/provider_utils.hpp"
#include "../reconstruction/runtime.hpp"
#include "../reconstruction/state.hpp"
#include "dlss.hpp"
#include "fsr.hpp"
#include "generation.hpp"
#include "low_latency.hpp"
#include "reflex.hpp"
#include "xess.hpp"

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
  float low_latency = 1.f;
  renodx::utils::settings::Setting* mode_setting = nullptr;
  renodx::utils::settings::Setting* low_latency_setting = nullptr;
};

// Why the selected provider generates no frames, or nullptr.
inline const char* UnavailableReason(Provider provider) {
  const Provider started = startup_provider.load(std::memory_order_acquire);
  if (started == Provider::OFF) return "Restart the game to start Frame Generation.";
  if (provider != started) return "Restart the game to change the generator.";
  static const std::array<bool, 3> INSTALLED = {
      reconstruction::providers::HasRequiredDlls({L"amd_fidelityfx_framegeneration_dx12.dll"}),
      reconstruction::providers::HasRequiredDlls({L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll", L"nvngx_dlssg.dll"}),
      reconstruction::providers::HasRequiredDlls({L"libxess_fg.dll", L"libxell.dll"}),
  };
  const auto index = static_cast<size_t>(provider) - 1u;
  if (index < INSTALLED.size() && !INSTALLED[index]) {
    switch (provider) {
      case Provider::AMD_FSR:
        return "Add amd_fidelityfx_framegeneration_dx12.dll from AMD's FSR SDK beside mgsvtpp.exe, then restart the game.";
      case Provider::NVIDIA_DLSS:
        return "Add sl.interposer.dll, sl.common.dll, sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll and nvngx_dlssg.dll from NVIDIA's Streamline SDK beside mgsvtpp.exe, then restart the game.";
      case Provider::INTEL_XESS:
        return "Add libxess_fg.dll and libxell.dll from Intel's XeSS SDK beside mgsvtpp.exe, then restart the game.";
      default:
        break;
    }
  }
  if (const char* reason = unavailable_reason.load(std::memory_order_acquire); reason != nullptr) return reason;
  // DLSS Frame Generation generates only while Reflex runs.
  if (const char* reason = reflex::UnavailableReason(); provider == Provider::NVIDIA_DLSS && reason != nullptr) return reason;
  if (!reconstruction::state::IsEnabled()) return "Frame Generation needs the scene's motion: select Auto, TAA, FSR, DLSS or XeSS under Temporal Anti-Aliasing.";
  return nullptr;
}

// A dropdown for `setting`, which is hidden and saves the value.
inline renodx::utils::settings::Setting* Dropdown(
    renodx::utils::settings::Setting* setting,
    std::function<bool()> is_visible,
    std::function<bool(size_t)> option_enabled = nullptr,
    std::function<std::string(size_t)> preview_formatter = nullptr,
    std::function<const char*(size_t)> disabled_tooltip = nullptr) {
  return new renodx::utils::settings::Setting{
      .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
      .can_reset = false,
      .label = setting->label,
      .section = setting->section,
      .on_draw = [setting,
                  option_enabled = std::move(option_enabled),
                  preview_formatter = std::move(preview_formatter),
                  disabled_tooltip = std::move(disabled_tooltip)] {
          const auto current = static_cast<size_t>(std::clamp(setting->GetValue(), 0.f, static_cast<float>(setting->labels.size() - 1u)));
          const std::string preview = (preview_formatter == nullptr ? setting->labels[current] : preview_formatter(current));
          const bool open = ImGui::BeginCombo(setting->label.c_str(), preview.c_str());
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
            if (!enabled && disabled_tooltip != nullptr
                && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
              if (const char* reason = disabled_tooltip(index); reason != nullptr) {
                ImGui::SetTooltip("%s", reason);
              }
            }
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
      .tooltip = "Shows generated frames between the game's frames. Starting it or changing the generator takes a restart of the game; after that it can be turned off and on while the game runs. NVIDIA DLSS uses NVIDIA Reflex and Intel XeSS uses Intel XeLL to keep latency low.",
      .labels = {"Off", "AMD FSR", "NVIDIA DLSS", "Intel XeSS"},
      .is_visible = [] { return false; },
  };
  auto* frames = new Setting{
      .key = "FrameGenerationFrames",
      .binding = &settings_state->frames,
      .value_type = SettingValueType::INTEGER,
      .default_value = 0.f,
      .label = "Generated Frames",
      .section = "Frame Generation",
      .tooltip = "How many frames DLSS or XeSS shows for each of the game's. The GPU and its driver set the highest value; a setting above it gives that one.",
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
  settings_state->low_latency_setting = new Setting{
      .key = "LowLatencyMode",
      .binding = &settings_state->low_latency,
      .value_type = SettingValueType::INTEGER,
      .default_value = 1.f,
      .label = "Low Latency Mode",
      .section = "Frame Generation",
      .tooltip = "Automatically uses NVIDIA Reflex, Intel XeLL, or AMD Anti-Lag 2 to reduce input-to-display latency. On + Boost is supported only by NVIDIA Reflex. While NVIDIA DLSS or Intel XeSS Frame Generation is active, Low Latency Mode stays enabled.",
      .labels = {"Off", "On", "On + Boost"},
      .is_visible = [] { return false; },
  };
  auto* low_latency_dropdown = Dropdown(
      settings_state->low_latency_setting,
      [] { return true; },
      [](size_t index) {
        if (index == 0u) return !low_latency::KeptOn();
        if (index == 2u) return low_latency::SupportsBoost();
        return true;
      },
      [](size_t index) -> std::string {
        const auto backend = low_latency::ActiveBackend();
        size_t effective = index;
        if (effective == 0u && low_latency::KeptOn()) {
          effective = 1u;
        } else if (effective == 2u && !low_latency::SupportsBoost()) {
          effective = 1u;
        }
        static constexpr std::array<const char*, 3> LABELS = {"Off", "On", "On + Boost"};
        const char* name = low_latency::BackendName(backend);
        if (name == nullptr) return LABELS[effective];
        return std::string(LABELS[effective]) + " (" + name + ")";
      },
      [](size_t index) -> const char* {
        if (index == 0u && low_latency::KeptOn()) {
          return "Required while NVIDIA DLSS or Intel XeSS Frame Generation is active.";
        }
        if (index == 2u && !low_latency::SupportsBoost()) {
          return "On + Boost is supported only by NVIDIA Reflex.";
        }
        return nullptr;
      });
  low_latency_dropdown->is_enabled = [] { return low_latency::UnavailableReason() == nullptr; };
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
            ImGui::TextWrapped("%s", UnavailableReason(NormalizeProvider(settings_state->mode)));
            ImGui::PopStyleColor();
            return false; },
          .is_visible = [settings_state] {
            const Provider provider = NormalizeProvider(settings_state->mode);
            return provider != Provider::OFF && UnavailableReason(provider) != nullptr; },
      },
      dlss_mode,
      Dropdown(dlss_mode, [settings_state] { return NormalizeProvider(settings_state->mode) == Provider::NVIDIA_DLSS; }),
      frames,
      Dropdown(frames, [settings_state] {
        const Provider provider = NormalizeProvider(settings_state->mode);
        return (provider == Provider::NVIDIA_DLSS && settings_state->dlss_mode != 2.f)
               || provider == Provider::INTEL_XESS; }),
      debug_view,
      Dropdown(debug_view, [settings_state] { return NormalizeProvider(settings_state->mode) == Provider::AMD_FSR && startup_provider.load(std::memory_order_acquire) == Provider::AMD_FSR; }),
      settings_state->low_latency_setting,
      low_latency_dropdown,
      new Setting{
          .value_type = SettingValueType::CUSTOM,
          .can_reset = false,
          .label = "Low Latency Mode Status",
          .section = "Frame Generation",
          .on_draw = [] {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.2f, 0.2f, 1.f));
            ImGui::TextWrapped("%s", low_latency::UnavailableReason());
            ImGui::PopStyleColor();
            return false; },
          // Not when the Frame Generation note already says it.
          .is_visible = [settings_state] {
            const char* reason = low_latency::UnavailableReason();
            const Provider provider = NormalizeProvider(settings_state->mode);
            return reason != nullptr && (provider == Provider::OFF || reason != UnavailableReason(provider)); },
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
  const Provider selected = NormalizeProvider(settings_state.mode);
  generate.store(selected != Provider::OFF && selected == startup_provider.load(std::memory_order_relaxed), std::memory_order_relaxed);
  const uint32_t requested_frames = static_cast<uint32_t>(settings_state.frames) + 1u;
  dlss::generated_frames.store(requested_frames, std::memory_order_relaxed);
  xess::generated_frames.store(requested_frames, std::memory_order_relaxed);
  dlss::generation_mode.store(static_cast<sl::DLSSGMode>(std::min(static_cast<uint32_t>(settings_state.dlss_mode), 2u) + 1u), std::memory_order_relaxed);
  low_latency::ApplySetting(static_cast<uint32_t>(settings_state.low_latency));
  static constexpr std::array<uint32_t, 5> DEBUG_VIEWS = {0u, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_TEAR_LINES, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_RESET_INDICATORS, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_PACING_LINES, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_VIEW};
  fsr::debug_flags.store(DEBUG_VIEWS[std::min(static_cast<size_t>(settings_state.debug_view), DEBUG_VIEWS.size() - 1u)], std::memory_order_relaxed);
}

}  // namespace mgsv::presentation

#endif  // RENODX_GAMES_MGSV_PRESENTATION_SETTINGS_HPP_
