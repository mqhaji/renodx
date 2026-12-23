/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <cmath>
#include <cstdio>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../utils/date.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/swapchain.hpp"
#include "./gamut.hpp"
#include "./shared.h"

namespace {

ShaderInjectData shader_injection;

constexpr float FALLBACK_PEAK_NITS = 1000.f;
gamut::Matrix edid_gamut = gamut::BT2020;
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

    // footage/array/
    GameShader(0xDC46CD73, PS_PostFXFootage_ColorBurn_TexArrayRGBA),
    GameShader(0x5CF37745, PS_PostFXFootage_ColorDodge_TexArrayRGBA),
    GameShader(0x335185CB, PS_PostFXFootage_Color_TexArrayRGBA),
    GameShader(0xF1209A9F, PS_PostFXFootage_Darken_TexArrayRGBA),
    GameShader(0xDC122FFD, PS_PostFXFootage_DarkerColor_TexArrayRGBA),
    GameShader(0x1257B483, PS_PostFXFootage_Difference_TexArrayRGBA),
    GameShader(0x316420F8, PS_PostFXFootage_Dissolve_TexArrayRGBA),
    GameShader(0xFE0BC878, PS_PostFXFootage_Divide_TexArrayRGBA),
    GameShader(0xE9F67C37, PS_PostFXFootage_Exclusion_TexArrayRGBA),
    GameShader(0x66DAA358, PS_PostFXFootage_HardLight_TexArrayRGBA),
    GameShader(0xDB224ECA, PS_PostFXFootage_HardMix_TexArrayRGBA),
    GameShader(0x6EEB73BA, PS_PostFXFootage_Hue_TexArrayRGBA),
    GameShader(0xA7F53962, PS_PostFXFootage_Lighten_TexArrayRGBA),
    GameShader(0x07EBC141, PS_PostFXFootage_LighterColor_TexArrayRGBA),
    GameShader(0x1874C459, PS_PostFXFootage_LinearBurn_TexArrayRGBA),
    GameShader(0x4FC46D82, PS_PostFXFootage_LinearDodge_TexArrayRGBA),
    GameShader(0x70014AA0, PS_PostFXFootage_LinearLight_TexArrayRGBA),
    GameShader(0x69BC5A77, PS_PostFXFootage_Luminosity_TexArrayRGBA),
    GameShader(0x3A8A0203, PS_PostFXFootage_Multiply_TexArrayRGBA),
    GameShader(0x6D38388D, PS_PostFXFootage_Normal_TexArrayRGBA),
    GameShader(0xAC79F04F, PS_PostFXFootage_Overlay_TexArrayRGBA),
    GameShader(0x8EDE1070, PS_PostFXFootage_PinLight_TexArrayRGBA),
    GameShader(0x6146BBF3, PS_PostFXFootage_Saturation_TexArrayRGBA),
    GameShader(0xB73792E6, PS_PostFXFootage_Screen_TexArrayRGBA),
    GameShader(0x744C35E0, PS_PostFXFootage_SoftLight_TexArrayRGBA),
    GameShader(0x7AC03A64, PS_PostFXFootage_Subtract_TexArrayRGBA),
    GameShader(0x0F28FFAC, PS_PostFXFootage_VividLight_TexArrayRGBA),

    // footage/ictcpa/
    GameShader(0x5FFA3CD9, PS_PostFXFootage_ColorBurn_TexSetICtCpA),
    GameShader(0xC35A069F, PS_PostFXFootage_ColorDodge_TexSetICtCpA),
    GameShader(0xDCCDAF91, PS_PostFXFootage_Color_TexSetICtCpA),
    GameShader(0xA82D62FF, PS_PostFXFootage_Darken_TexSetICtCpA),
    GameShader(0xD06701E7, PS_PostFXFootage_DarkerColor_TexSetICtCpA),
    GameShader(0xE1C60BE2, PS_PostFXFootage_Difference_TexSetICtCpA),
    GameShader(0x8CBC0CDF, PS_PostFXFootage_Dissolve_TexSetICtCpA),
    GameShader(0x05042561, PS_PostFXFootage_Divide_TexSetICtCpA),
    GameShader(0x06C4D07C, PS_PostFXFootage_Exclusion_TexSetICtCpA),
    GameShader(0x9B0BCD64, PS_PostFXFootage_HardLight_TexSetICtCpA),
    GameShader(0x1063AD1F, PS_PostFXFootage_HardMix_TexSetICtCpA),
    GameShader(0x56667729, PS_PostFXFootage_Hue_TexSetICtCpA),
    GameShader(0xC957A30E, PS_PostFXFootage_Lighten_TexSetICtCpA),
    GameShader(0x5D052024, PS_PostFXFootage_LighterColor_TexSetICtCpA),
    GameShader(0xD33275C0, PS_PostFXFootage_LinearBurn_TexSetICtCpA),
    GameShader(0x63E73D08, PS_PostFXFootage_LinearDodge_TexSetICtCpA),
    GameShader(0x46ABA8AE, PS_PostFXFootage_LinearLight_TexSetICtCpA),
    GameShader(0x8E3B262E, PS_PostFXFootage_Luminosity_TexSetICtCpA),
    GameShader(0x2D8128C9, PS_PostFXFootage_Multiply_TexSetICtCpA),
    GameShader(0xA2081FA5, PS_PostFXFootage_Normal_TexSetICtCpA),
    GameShader(0xADFE21F7, PS_PostFXFootage_Overlay_TexSetICtCpA),
    GameShader(0xAE34AD54, PS_PostFXFootage_PinLight_TexSetICtCpA),
    GameShader(0x3573309B, PS_PostFXFootage_Saturation_TexSetICtCpA),
    GameShader(0xD9105EB0, PS_PostFXFootage_Screen_TexSetICtCpA),
    GameShader(0xFE964142, PS_PostFXFootage_SoftLight_TexSetICtCpA),
    GameShader(0xD89720D3, PS_PostFXFootage_Subtract_TexSetICtCpA),
    GameShader(0x0E17A4F3, PS_PostFXFootage_VividLight_TexSetICtCpA),

    // footage/rgba/
    GameShader(0xB91A6B16, EPS_PostFXFootage_Normal_TexSingleRGBA_UseEntityMask),
    GameShader(0x1DD12237, PS_PostFXFootage_ColorBurn_TexSingleRGBA),
    GameShader(0x6F6D4A99, PS_PostFXFootage_ColorDodge_TexSingleRGBA),
    GameShader(0x7FF7F627, PS_PostFXFootage_Color_TexSingleRGBA),
    GameShader(0x6E7168B2, PS_PostFXFootage_Darken_TexSingleRGBA),
    GameShader(0x70E7675F, PS_PostFXFootage_DarkerColor_TexSingleRGBA),
    GameShader(0xBD744721, PS_PostFXFootage_Difference_TexSingleRGBA),
    GameShader(0x2ADF82BA, PS_PostFXFootage_Dissolve_TexSingleRGBA),
    GameShader(0xF03762EA, PS_PostFXFootage_Divide_TexSingleRGBA),
    GameShader(0x13778CD4, PS_PostFXFootage_Exclusion_TexSingleRGBA),
    GameShader(0x0B90BB88, PS_PostFXFootage_HardLight_TexSingleRGBA),
    GameShader(0x1CC61BF0, PS_PostFXFootage_HardMix_TexSingleRGBA),
    GameShader(0x8FA91431, PS_PostFXFootage_Hue_TexSingleRGBA),
    GameShader(0x034D8DB1, PS_PostFXFootage_Lighten_TexSingleRGBA),
    GameShader(0xBD60FF73, PS_PostFXFootage_LighterColor_TexSingleRGBA),
    GameShader(0xB61E8A37, PS_PostFXFootage_LinearBurn_TexSingleRGBA),
    GameShader(0xC1E5CE0D, PS_PostFXFootage_LinearDodge_TexSingleRGBA),
    GameShader(0x9446958E, PS_PostFXFootage_LinearLight_TexSingleRGBA),
    GameShader(0xE3EC93EF, PS_PostFXFootage_Luminosity_TexSingleRGBA),
    GameShader(0x6B4177B7, PS_PostFXFootage_Multiply_TexSingleRGBA),
    GameShader(0xA8F4BA7D, PS_PostFXFootage_Normal_TexSingleRGBA),
    GameShader(0x7ACC3A4B, PS_PostFXFootage_Overlay_TexSingleRGBA),
    GameShader(0x8B57E8F9, PS_PostFXFootage_PinLight_TexSingleRGBA),
    GameShader(0x52D23B90, PS_PostFXFootage_Saturation_TexSingleRGBA),
    GameShader(0x13F3095D, PS_PostFXFootage_Screen_TexSingleRGBA),
    GameShader(0x6D0B6997, PS_PostFXFootage_SoftLight_TexSingleRGBA),
    GameShader(0xDD4FE001, PS_PostFXFootage_Subtract_TexSingleRGBA),
    GameShader(0x8FD5572A, PS_PostFXFootage_VividLight_TexSingleRGBA),

    // footage/yuva/
    GameShader(0xB23081C6, PS_PostFXFootage_ColorBurn_TexSetYUVA),
    GameShader(0x9E76A625, PS_PostFXFootage_ColorDodge_TexSetYUVA),
    GameShader(0x2686C50C, PS_PostFXFootage_Color_TexSetYUVA),
    GameShader(0xB4DFE54B, PS_PostFXFootage_Darken_TexSetYUVA),
    GameShader(0x6D4F09E8, PS_PostFXFootage_DarkerColor_TexSetYUVA),
    GameShader(0x663C8F77, PS_PostFXFootage_Difference_TexSetYUVA),
    GameShader(0x3B5AD5D0, PS_PostFXFootage_Dissolve_TexSetYUVA),
    GameShader(0xF2399F2A, PS_PostFXFootage_Divide_TexSetYUVA),
    GameShader(0x5173676F, PS_PostFXFootage_Exclusion_TexSetYUVA),
    GameShader(0x59988ABE, PS_PostFXFootage_HardLight_TexSetYUVA),
    GameShader(0x6DB71FF9, PS_PostFXFootage_HardMix_TexSetYUVA),
    GameShader(0x08D54B43, PS_PostFXFootage_Hue_TexSetYUVA),
    GameShader(0xE27019CC, PS_PostFXFootage_Lighten_TexSetYUVA),
    GameShader(0x93B1C1A9, PS_PostFXFootage_LighterColor_TexSetYUVA),
    GameShader(0xB9F87E19, PS_PostFXFootage_LinearBurn_TexSetYUVA),
    GameShader(0x01DA6370, PS_PostFXFootage_LinearDodge_TexSetYUVA),
    GameShader(0x9F2F0907, PS_PostFXFootage_LinearLight_TexSetYUVA),
    GameShader(0x18F46321, PS_PostFXFootage_Luminosity_TexSetYUVA),
    GameShader(0xACD0BD86, PS_PostFXFootage_Multiply_TexSetYUVA),
    GameShader(0x4A499021, PS_PostFXFootage_Normal_TexSetYUVA),
    GameShader(0xAB45E4D8, PS_PostFXFootage_Overlay_TexSetYUVA),
    GameShader(0xF2258D90, PS_PostFXFootage_PinLight_TexSetYUVA),
    GameShader(0x6695A83D, PS_PostFXFootage_Saturation_TexSetYUVA),
    GameShader(0x92A64E0D, PS_PostFXFootage_Screen_TexSetYUVA),
    GameShader(0x9A4C502E, PS_PostFXFootage_SoftLight_TexSetYUVA),
    GameShader(0x89682513, PS_PostFXFootage_Subtract_TexSetYUVA),
    GameShader(0xD3D69464, PS_PostFXFootage_VividLight_TexSetYUVA),

    // footage/yyya/
    GameShader(0x417138D2, PS_PostFXFootage_ColorBurn_TexSetYYYA),
    GameShader(0x4478031C, PS_PostFXFootage_ColorDodge_TexSetYYYA),
    GameShader(0x79CD8768, PS_PostFXFootage_Color_TexSetYYYA),
    GameShader(0x1F4671EF, PS_PostFXFootage_Darken_TexSetYYYA),
    GameShader(0x610CDD89, PS_PostFXFootage_DarkerColor_TexSetYYYA),
    GameShader(0x4A57068F, PS_PostFXFootage_Difference_TexSetYYYA),
    GameShader(0x52F3FA5A, PS_PostFXFootage_Dissolve_TexSetYYYA),
    GameShader(0xB6E8F237, PS_PostFXFootage_Divide_TexSetYYYA),
    GameShader(0x631BD162, PS_PostFXFootage_Exclusion_TexSetYYYA),
    GameShader(0x81694E4B, PS_PostFXFootage_HardLight_TexSetYYYA),
    GameShader(0x0354E06B, PS_PostFXFootage_HardMix_TexSetYYYA),
    GameShader(0xD9B38D29, PS_PostFXFootage_Hue_TexSetYYYA),
    GameShader(0x2578C652, PS_PostFXFootage_Lighten_TexSetYYYA),
    GameShader(0xDCFCAB07, PS_PostFXFootage_LighterColor_TexSetYYYA),
    GameShader(0x7400802B, PS_PostFXFootage_LinearBurn_TexSetYYYA),
    GameShader(0xA23CCCA5, PS_PostFXFootage_LinearDodge_TexSetYYYA),
    GameShader(0x668C2421, PS_PostFXFootage_LinearLight_TexSetYYYA),
    GameShader(0x483225BE, PS_PostFXFootage_Luminosity_TexSetYYYA),
    GameShader(0x2BE175DA, PS_PostFXFootage_Multiply_TexSetYYYA),
    GameShader(0xCE868F26, PS_PostFXFootage_Normal_TexSetYYYA),
    GameShader(0x647B0707, PS_PostFXFootage_Overlay_TexSetYYYA),
    GameShader(0xD4C832D5, PS_PostFXFootage_PinLight_TexSetYYYA),
    GameShader(0x4BDE758D, PS_PostFXFootage_Saturation_TexSetYYYA),
    GameShader(0x5E9C81AE, PS_PostFXFootage_Screen_TexSetYYYA),
    GameShader(0x087D48A4, PS_PostFXFootage_SoftLight_TexSetYYYA),
    GameShader(0x9319BAEB, PS_PostFXFootage_Subtract_TexSetYYYA),
    GameShader(0x6329A010, PS_PostFXFootage_VividLight_TexSetYYYA),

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

// PhotopicDRT and PsychoV share the core grading sliders.
const auto is_graded_tone_map = []() {
  return shader_injection.tone_map_type == TONE_MAP_TYPE_PHOTOPIC_DRT || shader_injection.tone_map_type == TONE_MAP_TYPE_PSYCHOV;
};
const auto is_photopic_drt = []() {
  return shader_injection.tone_map_type == TONE_MAP_TYPE_PHOTOPIC_DRT;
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
        .default_value = TONE_MAP_TYPE_PHOTOPIC_DRT,
        .label = "Tone Mapper",
        .section = "Tone Mapping",
        .tooltip = "Sets the tone mapper type.\nSDR matches the game's SDR output on a gamma 2.4 display, with white at Game Brightness.",
        .labels = {"Vanilla", "RenoDX (Vanilla+)", "RenoDX (PhotopicDRT)", "RenoDX (PsychoV-37)", "SDR"},
    },
    tone_map_gamut_target_setting = new renodx::utils::settings::Setting{
        .key = "ToneMapGamutTarget",
        .binding = &shader_injection.tone_map_gamut_target,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = TONE_MAP_GAMUT_TARGET_AUTO,
        .label = "Gamut Target",
        .section = "Tone Mapping",
        .tooltip = "Sets the gamut compression target for PhotopicDRT.\nAuto (EDID) uses the display primaries reported by Windows (BT.2020 fallback).",
        .labels = {"Auto (EDID)", "DCI-P3", "BT.2020"},
        .is_enabled = is_photopic_drt,
        .parse = [](float value) {
          gamut::WriteToShaderInjection(static_cast<int>(std::lround(value)), edid_gamut, &shader_injection);
          return value;
        },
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
        .key = "ColorGradeHighlights",
        .binding = &shader_injection.tone_map_highlights,
        .default_value = 50.f,
        .label = "Highlights",
        .section = "Color Grading",
        .tooltip = "Brightens or darkens the highlights above mid gray.",
        .max = 100.f,
        .is_enabled = is_graded_tone_map,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadows",
        .binding = &shader_injection.tone_map_shadows,
        .default_value = 50.f,
        .label = "Shadows",
        .section = "Color Grading",
        .tooltip = "Brightens or darkens the shadows below mid gray.",
        .max = 100.f,
        .is_enabled = is_graded_tone_map,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeContrast",
        .binding = &shader_injection.tone_map_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = "Color Grading",
        .tooltip = "Raises or lowers contrast around mid gray, which stays in place.",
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
        .is_enabled = is_photopic_drt,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeFlare",
        .binding = &shader_injection.tone_map_flare,
        .default_value = 0.f,
        .label = "Flare",
        .section = "Color Grading",
        .tooltip = "Darkens the deepest shadows, leaving mid gray and above unchanged.",
        .max = 100.f,
        .is_enabled = is_photopic_drt,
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

  const auto edid = (is_hdr_display ? gamut::DetectFromOutputDesc(*output_desc) : gamut::DetectedEdid{});
  if (edid.valid) {
    edid_gamut = edid.gamut_to_xyz;
    gamut::WriteToShaderInjection(
        static_cast<int>(std::lround(shader_injection.tone_map_gamut_target)),
        edid_gamut, &shader_injection);
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer),
                  "\nDetected EDID: R(%.3f, %.3f) G(%.3f, %.3f) B(%.3f, %.3f)",
                  edid.red_xy[0], edid.red_xy[1], edid.green_xy[0], edid.green_xy[1],
                  edid.blue_xy[0], edid.blue_xy[1]);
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
      {"ColorGradeHighlights", 50.f},
      {"ColorGradeShadows", 50.f},
      {"ColorGradeContrast", 50.f},
      {"ColorGradeSaturation", 50.f},
      {"ColorGradeBlowout", 0.f},
      {"ColorGradeFlare", 0.f},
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

        gamut::WriteToShaderInjection(TONE_MAP_GAMUT_TARGET_AUTO, edid_gamut, &shader_injection);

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
