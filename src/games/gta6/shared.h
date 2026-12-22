#ifndef SRC_GAMES_GTA6_SHARED_H_
#define SRC_GAMES_GTA6_SHARED_H_

// Must be 32-bit aligned; rows of four floats.
struct ShaderInjectData {
  float peak_white_nits;
  float diffuse_white_nits;
  float graphics_white_nits;
  float tone_map_type;

  float tone_map_exposure;
  float tone_map_highlight_intensity;
  float tone_map_highlight_definition;
  float tone_map_shadow_brightness;

  float tone_map_shadow_softness;
  float tone_map_contrast;
  float tone_map_saturation;
  float tone_map_blowout;

  float tone_map_deep_shadow;
  float color_grade_strength;
  float scotopic_shift_strength;
  float bloom_strength;

  float lens_flare_strength;
  float dynamic_gradient_strength;
  float vignette_strength;
  float local_exposure_shadow_contrast;

  float local_exposure_highlight_contrast;
  float local_exposure_detail_contrast;
  float tone_map_gamut_target;
  float padding_0;

  float display_red_x;
  float display_red_y;
  float display_green_x;
  float display_green_y;

  float display_blue_x;
  float display_blue_y;
  float padding_1;
  float padding_2;
};

#ifndef __cplusplus
cbuffer shader_injection : register(b0, space50) {
  ShaderInjectData shader_injection : packoffset(c0);
}

#define RENODX_PEAK_WHITE_NITS     shader_injection.peak_white_nits
#define RENODX_DIFFUSE_WHITE_NITS  shader_injection.diffuse_white_nits
#define RENODX_GRAPHICS_WHITE_NITS shader_injection.graphics_white_nits
#define RENODX_TONE_MAP_TYPE       shader_injection.tone_map_type

#define RENODX_TONE_MAP_EXPOSURE                 shader_injection.tone_map_exposure
#define RENODX_TONE_MAP_HIGHLIGHT_INTENSITY      shader_injection.tone_map_highlight_intensity
#define RENODX_TONE_MAP_HIGHLIGHT_DEFINITION     shader_injection.tone_map_highlight_definition
#define RENODX_TONE_MAP_SHADOW_BRIGHTNESS        shader_injection.tone_map_shadow_brightness
#define RENODX_TONE_MAP_SHADOW_SOFTNESS          shader_injection.tone_map_shadow_softness
#define RENODX_TONE_MAP_CONTRAST                 shader_injection.tone_map_contrast
#define RENODX_TONE_MAP_SATURATION               shader_injection.tone_map_saturation
#define RENODX_TONE_MAP_BLOWOUT                  shader_injection.tone_map_blowout
#define RENODX_TONE_MAP_DEEP_SHADOW              shader_injection.tone_map_deep_shadow
#define RENODX_COLOR_GRADE_STRENGTH              shader_injection.color_grade_strength
#define RENODX_SCOTOPIC_SHIFT_STRENGTH           shader_injection.scotopic_shift_strength
#define RENODX_BLOOM_STRENGTH                    shader_injection.bloom_strength
#define RENODX_LENS_FLARE_STRENGTH               shader_injection.lens_flare_strength
#define RENODX_DYNAMIC_GRADIENT_STRENGTH         shader_injection.dynamic_gradient_strength
#define RENODX_VIGNETTE_STRENGTH                 shader_injection.vignette_strength
#define RENODX_LOCAL_EXPOSURE_SHADOW_CONTRAST    shader_injection.local_exposure_shadow_contrast
#define RENODX_LOCAL_EXPOSURE_HIGHLIGHT_CONTRAST shader_injection.local_exposure_highlight_contrast
#define RENODX_LOCAL_EXPOSURE_DETAIL_CONTRAST    shader_injection.local_exposure_detail_contrast
#define RENODX_TONE_MAP_GAMUT_TARGET             shader_injection.tone_map_gamut_target
#define RENODX_DISPLAY_RED_PRIMARY               float2(shader_injection.display_red_x, shader_injection.display_red_y)
#define RENODX_DISPLAY_GREEN_PRIMARY             float2(shader_injection.display_green_x, shader_injection.display_green_y)
#define RENODX_DISPLAY_BLUE_PRIMARY              float2(shader_injection.display_blue_x, shader_injection.display_blue_y)

// The UI blit undoes the output pass's brightness mapping so the UI lands at
// UI brightness; 0 draws it onto the tone-mapped frame as is.
#define CUSTOM_INVERSE_TONE_MAP_UI 1.f

#include "../../shaders/renodx.hlsl"

#endif

// The Tone Mapper setting's values. After renodx.hlsl, whose draw.hlsl
// declares its own TONE_MAP_TYPE_VANILLA.
#define TONE_MAP_TYPE_VANILLA          0
#define TONE_MAP_TYPE_VANILLA_PLUS     1
#define TONE_MAP_TYPE_PHOTOCURRENT_DRT 2
#define TONE_MAP_TYPE_PSYCHOV          3
#define TONE_MAP_TYPE_SDR              4

#define TONE_MAP_GAMUT_TARGET_AUTO   0
#define TONE_MAP_GAMUT_TARGET_DCI_P3 1
#define TONE_MAP_GAMUT_TARGET_BT2020 2

#endif  // SRC_GAMES_GTA6_SHARED_H_
