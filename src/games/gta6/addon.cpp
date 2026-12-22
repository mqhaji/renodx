/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../utils/date.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/swapchain.hpp"
#include "./shared.h"

namespace {

ShaderInjectData shader_injection;

constexpr float FALLBACK_PEAK_NITS = 1000.f;
constexpr float FALLBACK_RED_PRIMARY[2] = {0.708f, 0.292f};
constexpr float FALLBACK_GREEN_PRIMARY[2] = {0.170f, 0.797f};
constexpr float FALLBACK_BLUE_PRIMARY[2] = {0.131f, 0.046f};
float peak_nits_default = FALLBACK_PEAK_NITS;
bool is_peak_nits_default_initialized = false;
renodx::utils::settings::Setting* tone_map_peak_nits_setting = nullptr;
renodx::utils::settings::Setting* tone_map_gamut_target_setting = nullptr;

// The shader files are named after the game's shaders; the PC build's hashes
// pick them here.
#define GameShader(crc32, name) {crc32, renodx::mods::shader::CreateCustomShader(crc32, __##name)}
renodx::mods::shader::CustomShaders custom_shaders = {
    // composite/
    GameShader(0x29A5A2EE, PS_CompositeNMBNoise),
    GameShader(0xA3630520, PS_CompositeNMB),
    GameShader(0x5F2BE434, PS_CompositeNoise),
    GameShader(0xB8B71365, PS_Composite),
    GameShader(0x012C303E, PS_CompositeMaskedLUTs),
    GameShader(0xE3F2CF40, PS_CompositeNMBMaskedLUTs),
    GameShader(0x17BAEC4E, PS_LateComposite),

    // exposure/
    GameShader(0xDFCB7CEA, CS_ComputeLuminanceBilateralGrid),

    // grading/
    GameShader(0x0D09EFF1, CS_LUT3DBakeColorGradingAdjustments),
    GameShader(0x91FC850B, CS_LUT3DIdentity),
    GameShader(0xFEBF493C, CS_LUTSingleColor),

    // grading/blend/
    GameShader(0x177BFA61, CS_LUT3DBlend16WithBaseLayer),
    GameShader(0x1570FEF2, CS_LUT3DBlend16),
    GameShader(0x5652C604, CS_LUT3DBlend4WithBaseLayer),
    GameShader(0xA68DE64C, CS_LUT3DBlend4),
    GameShader(0xAEA58621, CS_LUT3DBlend8WithBaseLayer),
    GameShader(0x5CB2B301, CS_LUT3DBlend8),

    // grading/tonal/
    GameShader(0xD0289D38, CS_LUT3DBlend16WithTonalAdjustments),
    GameShader(0x5F818C1F, CS_LUT3DBlend4WithTonalAdjustments),
    GameShader(0x903150B9, CS_LUT3DBlend8WithTonalAdjustments),

    // output/
    GameShader(0xB6E64585, PS_BlitHDRACES),
    GameShader(0x97225C33, PS_BlitHDRGameScreenshotToSRGB),

    // tonemap/
    GameShader(0xB2ED20D8, PS_BlitHDRPaperwhiteCalibration),

    // tonemap/lut/
    GameShader(0x573D9AA9, CS_BakeACESWithGamutCompressLUT_LinearShaper),
    GameShader(0x4CC8DA08, CS_BakeACESWithGamutCompressLUT_LogShaper),
    GameShader(0x7A1AC402, CS_BakeACESWithGamutCompressLUT_PQShaper),
    GameShader(0xF060605F, CS_BakeACESWithGamutCompressLUT_QuasiLogShaper),
    GameShader(0xE73565EE, CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper),
    GameShader(0x534728ED, CS_BakeCESLUT_LinearShaper),
    GameShader(0xF2D1B4D1, CS_BakeCESLUT_LogShaper),
    GameShader(0xB0401DBF, CS_BakeCESLUT_PQShaper),
    GameShader(0x2CDD4266, CS_BakeCESLUT_QuasiLogShaper),
    GameShader(0xC50CDE8C, CS_BakeCESTonemapOnlyLUT_QuasiLogShaper),

    // ui/
    GameShader(0xC76F92F5, CS_BakeHDRUIColorLUT_Custom),
    GameShader(0x6CE09AF2, PS_BlitUISDRToBackbuffer),
    GameShader(0xDAF86E13, PS_PassthroughCopyWithTonemapping),
    GameShader(0x30D3D32A, PS_GaussianPyramidAnalysisWithTonemapping),
};
#undef GameShader

// PhotocurrentDRT and PsychoV share the core grading sliders.
const auto is_graded_tone_map = []() {
  return shader_injection.tone_map_type == TONE_MAP_TYPE_PHOTOCURRENT_DRT || shader_injection.tone_map_type == TONE_MAP_TYPE_PSYCHOV;
};
const auto is_photocurrent_drt = []() {
  return shader_injection.tone_map_type == TONE_MAP_TYPE_PHOTOCURRENT_DRT;
};

renodx::utils::settings::Settings settings = {
    tone_map_peak_nits_setting = new renodx::utils::settings::Setting{
        .key = "ToneMapPeakNits",
        .binding = &shader_injection.peak_white_nits,
        .default_value = FALLBACK_PEAK_NITS,
        .can_reset = false,
        .label = "Peak Brightness",
        .section = "Output",
        .tooltip = "Sets the value of peak white in nits.\nDefault: detected display peak nits (1000 nits fallback)",
        .min = 48.f,
        .max = 10000.f,
        .is_enabled = []() {
          return shader_injection.tone_map_type != TONE_MAP_TYPE_VANILLA && shader_injection.tone_map_type != TONE_MAP_TYPE_SDR;
        },
        .is_logarithmic = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapGameNits",
        .binding = &shader_injection.diffuse_white_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = "Output",
        .tooltip = "Sets the value of 100% white in nits",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = []() { return shader_injection.tone_map_type != TONE_MAP_TYPE_VANILLA; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapUINits",
        .binding = &shader_injection.graphics_white_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = "Output",
        .tooltip = "Sets the brightness of UI and HUD elements in nits",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = []() { return shader_injection.tone_map_type != TONE_MAP_TYPE_VANILLA; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapType",
        .binding = &shader_injection.tone_map_type,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = TONE_MAP_TYPE_PHOTOCURRENT_DRT,
        .label = "Tone Mapper",
        .section = "Tone Mapping",
        .tooltip = "Sets the tone mapper type.\nSDR matches the game's SDR output on a gamma 2.4 display, with white at Game Brightness.",
        .labels = {"Vanilla", "RenoDX (Vanilla+)", "RenoDX (PhotocurrentDRT)", "RenoDX (PsychoV-37)", "SDR"},
    },
    tone_map_gamut_target_setting = new renodx::utils::settings::Setting{
        .key = "ToneMapGamutTarget",
        .binding = &shader_injection.tone_map_gamut_target,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = TONE_MAP_GAMUT_TARGET_AUTO,
        .label = "Gamut Target",
        .section = "Tone Mapping",
        .tooltip = "Sets the gamut compression target for PhotocurrentDRT.\nAuto (EDID) uses the display primaries reported by Windows (BT.2020 fallback).",
        .labels = {"Auto (EDID)", "DCI-P3", "BT.2020"},
        .is_enabled = is_photocurrent_drt,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeExposure",
        .binding = &shader_injection.tone_map_exposure,
        .default_value = 1.f,
        .label = "Exposure",
        .section = "Color Grading",
        .tooltip = "Scales the scene's brightness before tone mapping.",
        .max = 2.f,
        .format = "%.2f",
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlightIntensity",
        .binding = &shader_injection.tone_map_highlight_intensity,
        .default_value = 50.f,
        .label = "Highlight Intensity",
        .section = "Color Grading",
        .tooltip = "Brightens or darkens the highlights above mid grey.",
        .max = 100.f,
        .is_enabled = is_graded_tone_map,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlightDefinition",
        .binding = &shader_injection.tone_map_highlight_definition,
        .default_value = 50.f,
        .label = "Highlight Definition",
        .section = "Color Grading",
        .tooltip = "Raises or lowers contrast within the highlights.",
        .max = 100.f,
        .is_enabled = is_photocurrent_drt,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadowBrightness",
        .binding = &shader_injection.tone_map_shadow_brightness,
        .default_value = 50.f,
        .label = "Shadow Brightness",
        .section = "Color Grading",
        .tooltip = "Brightens or darkens the shadows below mid grey.",
        .max = 100.f,
        .is_enabled = is_graded_tone_map,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadowSoftness",
        .binding = &shader_injection.tone_map_shadow_softness,
        .default_value = 50.f,
        .label = "Shadow Softness",
        .section = "Color Grading",
        .tooltip = "Higher values lift the darker shadows for a softer look; lower values deepen them.",
        .max = 100.f,
        .is_enabled = is_photocurrent_drt,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeContrast",
        .binding = &shader_injection.tone_map_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = "Color Grading",
        .tooltip = "Raises or lowers contrast around mid grey, which stays in place.",
        .max = 100.f,
        .is_enabled = is_graded_tone_map,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeSaturation",
        .binding = &shader_injection.tone_map_saturation,
        .default_value = 50.f,
        .label = "Saturation",
        .section = "Color Grading",
        .tooltip = "Adds or removes color everywhere.",
        .max = 100.f,
        .is_enabled = is_graded_tone_map,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeBlowout",
        .binding = &shader_injection.tone_map_blowout,
        .default_value = 0.f,
        .label = "Blowout",
        .section = "Color Grading",
        .tooltip = "Fades the brightest highlights toward white.",
        .max = 100.f,
        .is_enabled = is_photocurrent_drt,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeDeepShadow",
        .binding = &shader_injection.tone_map_deep_shadow,
        .default_value = 0.f,
        .label = "Deep Shadow",
        .section = "Color Grading",
        .tooltip = "Darkens the deepest shadows, leaving mid grey and above unchanged.",
        .max = 100.f,
        .is_enabled = is_photocurrent_drt,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeStrength",
        .binding = &shader_injection.color_grade_strength,
        .default_value = 100.f,
        .label = "Scene Grading",
        .section = "Color Grading",
        .tooltip = "Controls the strength of the game's contrast, curves, and grading LUTs.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeScotopicShiftStrength",
        .binding = &shader_injection.scotopic_shift_strength,
        .default_value = 100.f,
        .label = "Scotopic Shift",
        .section = "Color Grading",
        .tooltip = "Controls the strength of the dark-area blue shift.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "LocalExposureShadowContrast",
        .binding = &shader_injection.local_exposure_shadow_contrast,
        .default_value = 100.f,
        .label = "Shadow Contrast",
        .section = "Local Exposure",
        .tooltip = "Controls the strength of local exposure shadow contrast.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "LocalExposureHighlightContrast",
        .binding = &shader_injection.local_exposure_highlight_contrast,
        .default_value = 100.f,
        .label = "Highlight Contrast",
        .section = "Local Exposure",
        .tooltip = "Controls the strength of local exposure highlight contrast.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "LocalExposureDetailContrast",
        .binding = &shader_injection.local_exposure_detail_contrast,
        .default_value = 100.f,
        .label = "Detail Contrast",
        .section = "Local Exposure",
        .tooltip = "Controls the strength of local exposure detail contrast.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloomStrength",
        .binding = &shader_injection.bloom_strength,
        .default_value = 100.f,
        .label = "Bloom",
        .section = "Effects",
        .tooltip = "Controls the strength of the game's bloom.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxLensFlareStrength",
        .binding = &shader_injection.lens_flare_strength,
        .default_value = 100.f,
        .label = "Lens Flares",
        .section = "Effects",
        .tooltip = "Controls the strength of the game's lens flares and star glare.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxDynamicGradientStrength",
        .binding = &shader_injection.dynamic_gradient_strength,
        .default_value = 100.f,
        .label = "Dynamic Gradient",
        .section = "Effects",
        .tooltip = "Controls the strength of the directional screen tint and graduated darkening.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxVignetteStrength",
        .binding = &shader_injection.vignette_strength,
        .default_value = 100.f,
        .label = "Vignette",
        .section = "Effects",
        .tooltip = "Controls the strength of the game's vignette.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Reset All",
        .section = "Options",
        .group = "button-line-0",
        .on_change = []() {
          for (auto* setting : settings) {
            if (setting->key.empty()) continue;
            if (!setting->can_reset) continue;
            renodx::utils::settings::UpdateSetting(setting->key, setting->default_value);
          }
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Discord",
        .section = "Links",
        .group = "button-line-1",
        .tint = 0x5865F2,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://discord.gg/", "t9v7wx9NTD");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "More Mods",
        .section = "Links",
        .group = "button-line-1",
        .tint = 0x2B3137,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://github.com/", "clshortfuse/renodx/wiki/Mods");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Github",
        .section = "Links",
        .group = "button-line-1",
        .tint = 0x2B3137,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://github.com/", "clshortfuse/renodx");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Musa's Ko-Fi",
        .section = "Links",
        .group = "button-line-2",
        .tint = 0xFF5A16,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://ko-fi.com/", "musaqh");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "ShortFuse's Ko-Fi",
        .section = "Links",
        .group = "button-line-2",
        .tint = 0xFF5A16,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://ko-fi.com/", "shortfuse");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = std::string("Build: ") + renodx::utils::date::ISO_DATE_TIME,
        .section = "About",
    },
};

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  if (is_peak_nits_default_initialized) return;
  is_peak_nits_default_initialized = true;
  const auto output_desc = (renodx::utils::swapchain::IsDXGI(swapchain)
                                ? renodx::utils::swapchain::GetDirectXOutputDesc1(swapchain)
                                : std::nullopt);
  const bool is_hdr_display = output_desc.has_value()
                              && (output_desc->ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                  || output_desc->ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
  tone_map_peak_nits_setting->can_reset = is_hdr_display && output_desc->MaxLuminance > 0.f;
  peak_nits_default = (tone_map_peak_nits_setting->can_reset ? output_desc->MaxLuminance : FALLBACK_PEAK_NITS);

  const bool was_using_default = tone_map_peak_nits_setting->GetValue() == tone_map_peak_nits_setting->default_value;
  tone_map_peak_nits_setting->default_value = peak_nits_default;
  if (was_using_default) {
    tone_map_peak_nits_setting->Set(peak_nits_default)->Write();
  }

  bool primaries_valid = false;
  if (is_hdr_display) {
    const auto& r = output_desc->RedPrimary;
    const auto& g = output_desc->GreenPrimary;
    const auto& b = output_desc->BluePrimary;
    const auto is_valid_xy = [](const float (&xy)[2]) {
      return std::isfinite(xy[0]) && std::isfinite(xy[1])
             && xy[0] > 0.f && xy[0] < 1.f
             && xy[1] > 0.f && xy[1] < 1.f
             && (xy[0] + xy[1]) < 1.f;
    };
    if (is_valid_xy(r) && is_valid_xy(g) && is_valid_xy(b)
        && r[0] > 0.5f && r[1] > 0.2f
        && g[1] > 0.5f
        && b[0] < 0.25f && b[1] > 0.01f && b[1] < 0.2f) {
      const float area = 0.5f * std::fabs((g[0] - r[0]) * (b[1] - r[1]) - (b[0] - r[0]) * (g[1] - r[1]));
      primaries_valid = area > 0.05f;
    }
  }
  if (primaries_valid) {
    // Clamp to the BT.2020 triangle so Auto (EDID) never produces out-of-gamut output values.
    const auto clamp_xy_to_bt2020 = [](const float (&xy)[2], float* out_x, float* out_y) {
      const float x = xy[0] / xy[1];
      const float y = 1.f;
      const float z = (1.f - xy[0] - xy[1]) / xy[1];
      const float r = std::max(1.7166511880f * x - 0.3556707838f * y - 0.2533662814f * z, 0.f);
      const float g = std::max(-0.6666843518f * x + 1.6164812366f * y + 0.0157685458f * z, 0.f);
      const float b = std::max(0.0176398574f * x - 0.0427706133f * y + 0.9421031212f * z, 0.f);
      const float cx = 0.6369580483f * r + 0.1446169036f * g + 0.1688809752f * b;
      const float cy = 0.2627002120f * r + 0.6779980715f * g + 0.0593017165f * b;
      const float cz = 0.0280726930f * g + 1.0609850577f * b;
      const float sum = cx + cy + cz;
      *out_x = cx / sum;
      *out_y = cy / sum;
    };
    clamp_xy_to_bt2020(output_desc->RedPrimary, &shader_injection.display_red_x, &shader_injection.display_red_y);
    clamp_xy_to_bt2020(output_desc->GreenPrimary, &shader_injection.display_green_x, &shader_injection.display_green_y);
    clamp_xy_to_bt2020(output_desc->BluePrimary, &shader_injection.display_blue_x, &shader_injection.display_blue_y);
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer),
                  "\nDetected EDID: R(%.3f, %.3f) G(%.3f, %.3f) B(%.3f, %.3f)",
                  shader_injection.display_red_x, shader_injection.display_red_y,
                  shader_injection.display_green_x, shader_injection.display_green_y,
                  shader_injection.display_blue_x, shader_injection.display_blue_y);
    tone_map_gamut_target_setting->tooltip += buffer;
    reshade::log::message(reshade::log::level::info, buffer + 1);
  } else {
    tone_map_gamut_target_setting->tooltip += "\nDetected EDID: none (using BT.2020 fallback)";
  }
}

void OnPresetOff() {
  renodx::utils::settings::UpdateSettings({
      {"ToneMapPeakNits", peak_nits_default},
      {"ToneMapGameNits", 203.f},
      {"ToneMapUINits", 203.f},
      {"ToneMapType", 0.f},
      {"ToneMapGamutTarget", static_cast<float>(TONE_MAP_GAMUT_TARGET_AUTO)},
      {"ColorGradeExposure", 1.f},
      {"ColorGradeHighlightIntensity", 50.f},
      {"ColorGradeHighlightDefinition", 50.f},
      {"ColorGradeShadowBrightness", 50.f},
      {"ColorGradeShadowSoftness", 50.f},
      {"ColorGradeContrast", 50.f},
      {"ColorGradeSaturation", 50.f},
      {"ColorGradeBlowout", 0.f},
      {"ColorGradeDeepShadow", 0.f},
      {"ColorGradeStrength", 100.f},
      {"ColorGradeScotopicShiftStrength", 100.f},
      {"LocalExposureShadowContrast", 100.f},
      {"LocalExposureHighlightContrast", 100.f},
      {"LocalExposureDetailContrast", 100.f},
      {"FxBloomStrength", 100.f},
      {"FxLensFlareStrength", 100.f},
      {"FxDynamicGradientStrength", 100.f},
      {"FxVignetteStrength", 100.f},
  });
}

bool is_initialized = false;

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Grand Theft Auto VI";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;

      if (!is_initialized) {
        renodx::mods::shader::force_pipeline_cloning = true;

        renodx::mods::shader::expected_constant_buffer_index = 0;
        renodx::mods::shader::allow_multiple_push_constants = true;
        renodx::mods::shader::expected_constant_buffer_space = 50;
        renodx::mods::shader::use_root_signature_cbv = true;

        shader_injection.display_red_x = FALLBACK_RED_PRIMARY[0];
        shader_injection.display_red_y = FALLBACK_RED_PRIMARY[1];
        shader_injection.display_green_x = FALLBACK_GREEN_PRIMARY[0];
        shader_injection.display_green_y = FALLBACK_GREEN_PRIMARY[1];
        shader_injection.display_blue_x = FALLBACK_BLUE_PRIMARY[0];
        shader_injection.display_blue_y = FALLBACK_BLUE_PRIMARY[1];

        is_initialized = true;
      }

      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);

      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);

  return TRUE;
}
