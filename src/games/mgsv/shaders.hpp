/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <span>
#include <utility>

#include <embed/shaders.h>

#include <include/reshade.hpp>

#include "../../mods/shader.hpp"
#include "../../utils/mutex.hpp"
#include "atmosphere/clouds/runtime.hpp"
#include "atmosphere/fog/particles.hpp"
#include "atmosphere/fog/spot_shadows.hpp"
#include "atmosphere/fog/volume.hpp"
#include "atmosphere/sky/game_light.hpp"
#include "atmosphere/sky/runtime.hpp"
#include "effects/fire.hpp"
#include "effects/liquids.hpp"
#include "engine/exposure.hpp"
#include "lighting/forward/glass.hpp"
#include "lighting/indirect/ambient_diffuse.hpp"
#include "lighting/indirect/chain.hpp"
#include "lighting/indirect/runtime.hpp"
#include "lighting/indirect/source_preparation.hpp"
#include "lighting/indirect_lighting_mode.hpp"
#include "lighting/reflections/composite.hpp"
#include "lighting/reflections/environment_specular.hpp"
#include "lighting/reflections/native_chain.hpp"
#include "lighting/shadows/noise.hpp"
#include "lighting/shadows/screen_space_shadows.hpp"
#include "materials/capture.hpp"
#include "materials/native/material_shaders.h"
#include "postprocess/bloom/bloom.hpp"
#include "reconstruction/output_size/resources.hpp"
#include "reconstruction/scene_records.hpp"
#include "reconstruction/state.hpp"
#include "rendering/inputs.hpp"
#include "rendering/terrain.hpp"
#include "shared.h"
#include "tonemap/lut.hpp"
#include "water/ocean.hpp"
#include "water/river.hpp"
#include "water/state.hpp"

// The game shaders the mod replaces or watches, each with the callbacks that run
// around its draw. Hand-written entries come first; the generated entries then
// fill in every other replacement shader.
namespace mgsv::game {

#define MGSV_DEFERRED_COMPOSITE_SHADER(value)                                           \
  {                                                                                     \
      value,                                                                            \
      {                                                                                 \
          .crc32 = (value),                                                             \
          .code = __##value,                                                            \
          .on_replace = [](auto* cmd_list) {                                                                 \
            const auto* state = cmd_list->template get_private_data<mgsv::lighting::reflections::environment_specular::DrawState>(); \
            return state != nullptr && state->composite_replacement_safe; },                                         \
          .on_draw = [](auto* cmd_list) {                                                                     \
            mgsv::rendering::inputs::CaptureCompositeInputs(cmd_list);                                                    \
            mgsv::lighting::reflections::environment_specular::BeginComposite(cmd_list);                                    \
            return true; },                                            \
          .on_drawn = &mgsv::lighting::reflections::environment_specular::EndComposite, \
      },                                                                                \
  }

#define MGSV_BLOOM_SHADER(value, reduction)                                    \
  {                                                                            \
      (value),                                                                 \
      {                                                                        \
          .crc32 = (value),                                                    \
          .code = __##value,                                                   \
          .on_replace = &mgsv::postprocess::bloom::ShouldReplaceChainDraw,     \
          .on_draw = [](auto* cmd_list) {                                      \
            return mgsv::postprocess::bloom::OnChainDraw(cmd_list, reduction); \
          },                                                                   \
      },                                                                       \
  }

#define MGSV_PROBE_VOLUME_SHADER(value)                                               \
  {                                                                                   \
      (value),                                                                        \
      {                                                                               \
          .crc32 = (value),                                                           \
          .code = __##value,                                                          \
          .on_replace = [](reshade::api::command_list* cmd_list) {                            \
            const auto* list = cmd_list->get_private_data<mgsv::lighting::indirect::ambient_diffuse::ProbeVolumeList>(); \
            return list != nullptr && list->bound; },                 \
          .on_inject = [](auto*) { return false; },                                   \
          .on_draw = [](auto* cmd_list) {                                            \
            if (mgsv::lighting::UsesEnhancedIndirectLighting()) {                    \
              mgsv::lighting::indirect::ambient_diffuse::OnProbeVolumeDraw(cmd_list);          \
            }                                                                        \
            return true; },                                          \
          .on_drawn = &mgsv::lighting::indirect::ambient_diffuse::OnProbeVolumeDrawn, \
      },                                                                              \
  }

// The ports that write motion in precise form, and the motion blur ports that
// read it, replace the game's shaders while temporal reconstruction is on
// (rendering/motion.hlsli).
inline bool IsTemporalReconstructionOn(reshade::api::command_list* /*cmd_list*/) {
  return mgsv::reconstruction::state::IsEnabled();
}

// The supplied shader data must outlive this registry and its draw callbacks.
inline renodx::mods::shader::CustomShaders CreateShaders(ShaderInjectData* shader_injection) {
  mgsv::lighting::indirect::controls = shader_injection;
  mgsv::lighting::shadows::batch::controls = shader_injection;
  // Copy the settings once for the added shadow work. Bind the shared IS-FAST
  // noise (t20) that PCSS and the contact shadow's wide filter read;
  // screen_space::End puts back every pixel shader input it displaced.
  const auto begin_shadows = [shader_injection](reshade::api::command_list* cmd_list, uint32_t light_type,
                                                bool has_shadow_map = true) {
    ShaderInjectData constants = {};
    {
      const std::shared_lock lock(renodx::utils::mutex::global_mutex);
      if (shader_injection->shadows_mode < 0.5f) return;
      constants = *shader_injection;
    }
    mgsv::lighting::shadows::screen_space::Begin(cmd_list, constants, light_type, has_shadow_map);
    auto* state = cmd_list->get_private_data<mgsv::lighting::shadows::screen_space::DrawState>();
    if (state != nullptr && state->replacement_safe) {
      const auto noise = mgsv::lighting::shadows::GetNoiseView(cmd_list->get_device());
      state->displaced_noise.Replace(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), {noise.Get()});  // NOLINT(performance-no-int-to-ptr)
    }
  };
  const auto capture_environment = [](reshade::api::command_list* cmd_list) {
    mgsv::reconstruction::scene_records::CaptureScene(cmd_list);
    mgsv::lighting::reflections::environment_specular::BeginCapture(cmd_list, mgsv::lighting::UsesEnhancedIndirectLighting());
    return true;
  };
  const auto capture_material = [](reshade::api::command_list* cmd_list, bool rain) {
    return !mgsv::lighting::UsesEnhancedIndirectLighting() || mgsv::materials::capture::BeginCapture(cmd_list, rain);
  };
  const auto capture_active = [](reshade::api::command_list* cmd_list) {
    const auto* saved = cmd_list->get_private_data<mgsv::lighting::reflections::environment_specular::DrawState>();
    return saved != nullptr && saved->active;
  };
  const auto shadow_active = [](reshade::api::command_list* cmd_list) {
    const auto* saved = cmd_list->get_private_data<mgsv::lighting::shadows::screen_space::DrawState>();
    return saved != nullptr && saved->replacement_safe;
  };
  // Sun draws also feed the environment-specular capture, so begin and end it
  // around the same draw as the enhanced shadows. The fog volume takes the
  // sun's shadow maps from the draw as the game bound it.
  const auto begin_directional = [begin_shadows](reshade::api::command_list* cmd_list, bool has_shadow_map = true, bool has_world_shadow_mask = false) {
    if (has_shadow_map) {
      mgsv::atmosphere::fog::OnShadowedSunDraw(cmd_list, has_world_shadow_mask);
    }
    mgsv::atmosphere::clouds::OnSunDraw(cmd_list);
    begin_shadows(cmd_list, 0u, has_shadow_map);
    mgsv::reconstruction::scene_records::CaptureScene(cmd_list);
    mgsv::lighting::reflections::environment_specular::BeginCapture(cmd_list, mgsv::lighting::UsesEnhancedIndirectLighting());
    return true;
  };
  const auto end_directional = [](reshade::api::command_list* cmd_list) {
    mgsv::atmosphere::clouds::OnSunDrawn(cmd_list);
    mgsv::lighting::reflections::environment_specular::EndCapture(cmd_list);
    mgsv::lighting::shadows::screen_space::End(cmd_list);
  };
  const auto local_shadow_shader = [begin_shadows, shadow_active](uint32_t hash, std::span<const uint8_t> code,
                                                                  uint32_t light_type, bool has_shadow_map) {
    return renodx::mods::shader::CustomShader{
        .crc32 = hash,
        .code = code,
        .on_replace = shadow_active,
        .on_draw = [begin_shadows, light_type, has_shadow_map](auto* cmd_list) {
          // A shadowed spot (types 1 and 3): the fog keeps its shadow map
          // while the draw's inputs are still the game's.
          if (has_shadow_map && (light_type & 1u) != 0u) {
            mgsv::atmosphere::fog::OnShadowedSpotDraw(cmd_list);
          }
          begin_shadows(cmd_list, light_type, has_shadow_map);
          return true;
        },
        .on_drawn = &mgsv::lighting::shadows::screen_space::End,
    };
  };
  // Use the replacement only when the capture or the shadow pass accepted this
  // draw's bindings, or the draw got the cloud shadow map; otherwise the
  // original light shader runs.
  const auto directional_shadow_shader = [begin_directional, end_directional, capture_active, shadow_active](
                                             uint32_t hash, std::span<const uint8_t> code, bool has_shadow_map, bool has_world_shadow_mask = false) {
    return renodx::mods::shader::CustomShader{
        .crc32 = hash,
        .code = code,
        .on_replace = [capture_active, shadow_active](auto* cmd_list) { return capture_active(cmd_list) || shadow_active(cmd_list) || mgsv::atmosphere::clouds::shadow_bound || mgsv::engine::exposure::enabled.load(std::memory_order_relaxed); },
        .on_draw = [begin_directional, has_shadow_map, has_world_shadow_mask](auto* cmd_list) { return begin_directional(cmd_list, has_shadow_map, has_world_shadow_mask); },
        .on_drawn = end_directional,
    };
  };
  // SunLight_DL_CS_ES also has a port that writes the capture's extra outputs.
  auto capturing_sun_shader = directional_shadow_shader(0x5AFD2E17, __0x5AFD2E17, true);
  capturing_sun_shader.get_replacement_pipeline = [](reshade::api::command_list* cmd_list) { return mgsv::lighting::reflections::environment_specular::GetShadowedCapturePipeline(cmd_list, __sun_environment_capture); };
  renodx::mods::shader::CustomShaders shaders = {
      // Sky ambient light and its upsample (BilateralUpscale2x2): enhanced
      // diffuse lighting captures the ambient term here.
      {
          0x4FBDBB39,
          {.crc32 = 0x4FBDBB39, .on_inject = [](auto*) { return false; }, .on_drawn = &mgsv::lighting::indirect::ambient_diffuse::OnSkyDrawn},
      },
      // Sky_Draw_TppBaked and Sky_Draw_Tpp: the ports draw the physical sky
      // when the callback binds its tables.
      {
          0x9EC71292,
          {
              .crc32 = 0x9EC71292,
              .code = __0x9EC71292,
              .on_inject = [](auto*) { return false; },
              .on_draw = [](auto* cmd_list) { return mgsv::atmosphere::sky::OnSkyDraw(cmd_list, true); },
              .on_drawn = &mgsv::atmosphere::sky::OnSkyDrawn,
          },
      },
      {
          0x1BCEA8E0,
          {
              .crc32 = 0x1BCEA8E0,
              .code = __0x1BCEA8E0,
              .on_inject = [](auto*) { return false; },
              .on_draw = [](auto* cmd_list) { return mgsv::atmosphere::sky::OnSkyDraw(cmd_list, false); },
              .on_drawn = &mgsv::atmosphere::sky::OnSkyDrawn,
          },
      },
      // Sky_Draw_TppNoSky draws only fog: its list empties the sky change map
      // and fills the sky environment map without clouds.
      {
          0x75B74D23,
          {
              .crc32 = 0x75B74D23,
              .code = __0x75B74D23,
              .on_draw = [](auto* cmd_list) {
                mgsv::atmosphere::sky::OnFogSkyDraw(cmd_list);
                mgsv::atmosphere::clouds::OnFogSkyDraw(cmd_list);
                return true; },
              .on_drawn = &mgsv::atmosphere::sky::OnSkyDrawn,
          },
      },
      // tpp3dfw_constant_sky and tpp3dfw_generativeClouds: the ports always
      // replace the game's shaders. With Sky on Enhanced an RGBA16F view
      // blends the clouds in linear light under the sky's change, and the
      // main view's generative draw fills their shadow map. Otherwise the
      // ports keep the game's sRGB blend and leave the 8 x 8 dither out
      // under reconstruction.
      {
          0x5333C257,
          {
              .crc32 = 0x5333C257,
              .code = __0x5333C257,
              .on_draw = [](auto* cmd_list) {
                mgsv::atmosphere::clouds::OnPaintedCloudDraw(cmd_list);
                return true; },
              .on_drawn = &mgsv::atmosphere::clouds::OnCloudDrawn,
          },
      },
      {
          0x22DC672A,
          {
              .crc32 = 0x22DC672A,
              .code = __0x22DC672A,
              .on_draw = [](auto* cmd_list) {
                mgsv::atmosphere::clouds::OnCloudDraw(cmd_list);
                return true; },
              .on_drawn = &mgsv::atmosphere::clouds::OnCloudDrawn,
          },
      },
      // SSLighting2_SH_MultiBlend and its three shapes, the light probe volumes:
      // the ports also write the probes' direction for directional AO.
      MGSV_PROBE_VOLUME_SHADER(0x4C4D58DA),
      MGSV_PROBE_VOLUME_SHADER(0x265CB788),  // Type1
      MGSV_PROBE_VOLUME_SHADER(0x0C682C5B),  // Type2
      MGSV_PROBE_VOLUME_SHADER(0x2C2DD73B),  // Type3
      // SH_SphereMap_ps: its sky tile carries the sky's light for directional AO.
      {
          0x0E691525,
          {.crc32 = 0x0E691525, .on_inject = [](auto*) { return false; }, .on_drawn = &mgsv::atmosphere::sky::OnSkyTileDrawn},
      },
      {
          0x844CE327,
          {
              .crc32 = 0x844CE327,
              .on_inject = [](auto*) { return false; },
              .on_draw = [](auto* cmd_list) {
                if (mgsv::lighting::UsesEnhancedIndirectLighting()) {
                  mgsv::lighting::indirect::ambient_diffuse::Capture(cmd_list);
                }
                return true; },
          },
      },
      // CopyBuffer copies the diffuse light buffer before the skin-scatter passes;
      // enhanced lighting prepares its diffuse source from this copy.
      {
          0xD71E843E,
          {
              .crc32 = 0xD71E843E,
              .code = __0xD71E843E,
              .on_replace = &mgsv::lighting::indirect::source_preparation::IsActive,
              .on_inject = [](auto*) { return false; },
              .on_draw = [](auto* cmd_list) {
                if (!mgsv::lighting::UsesEnhancedIndirectLighting()) return true;
                return mgsv::lighting::indirect::source_preparation::Begin(cmd_list); },
              .on_drawn = [](auto* cmd_list) {
                auto prepared = mgsv::lighting::indirect::source_preparation::End(cmd_list);
                if (mgsv::lighting::UsesEnhancedIndirectLighting()) {
                  mgsv::lighting::indirect::ambient_diffuse::OnDiffuseCopied(cmd_list, std::move(prepared));
                } },
          },
      },
      // Rain G-buffer material layers.
      {0x2C230875, {.crc32 = 0x2C230875, .code = __0x2C230875, .on_replace = &mgsv::materials::capture::IsCaptureActive, .on_inject = [](auto*) { return false; }, .on_draw = [capture_material](auto* cmd_list) { return capture_material(cmd_list, true); }, .on_drawn = &mgsv::materials::capture::EndCapture}},
      {0xC3538951, {.crc32 = 0xC3538951, .code = __0xC3538951, .on_replace = &mgsv::materials::capture::IsCaptureActive, .on_inject = [](auto*) { return false; }, .on_draw = [capture_material](auto* cmd_list) { return capture_material(cmd_list, true); }, .on_drawn = &mgsv::materials::capture::EndCapture}},
      // Bloom and lens-flare chain, replaced only for draws in that chain.
      MGSV_BLOOM_SHADER(0x72C1D157, true),
      MGSV_BLOOM_SHADER(0x463195C2, false),
      MGSV_BLOOM_SHADER(0x1AC1A5EF, false),
      MGSV_BLOOM_SHADER(0x265053A6, false),
      MGSV_BLOOM_SHADER(0x9BE51873, false),
      // Native DRAW2D_SHRINK lens flare sprites (suppressed when bloom is zero or FFT bloom replaces them).
      {0x93A0C8D8, {.crc32 = 0x93A0C8D8, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::postprocess::bloom::OnNativeLensFlareDraw}},
      {0x3B66AF29, {.crc32 = 0x3B66AF29, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::postprocess::bloom::OnNativeLensFlareDraw}},
      {0xC8C0347A, {.crc32 = 0xC8C0347A, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::postprocess::bloom::OnNativeLensFlareDraw}},
      {0x961995F6, {.crc32 = 0x961995F6, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::postprocess::bloom::OnNativeLensFlareDraw}},
      {0x244B48DD, {.crc32 = 0x244B48DD, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::postprocess::bloom::OnNativeLensFlareDraw}},
      // Motion blur's tile pass and its velocity and depth bake, the two passes
      // that read the combined motion image. The bake also scales motion for
      // upscaled scenes.
      {0x260C371F, {.crc32 = 0x260C371F, .code = __0x260C371F, .on_replace = &IsTemporalReconstructionOn, .on_inject = [](auto*) { return false; }}},
      {
          0x512E2B48,
          {
              .crc32 = 0x512E2B48,
              .code = __0x512E2B48,
              .on_replace = [](auto* cmd_list) {
                if (IsTemporalReconstructionOn(cmd_list)) return true;
                const auto output = mgsv::reconstruction::output_size::GetActive(cmd_list);
                return output != nullptr && output->IsScaled(); },
              .on_inject = [](auto*) { return false; },
          },
      },
      // CopyRenderBuffer; its copy of the bloom result ends the bloom chain.
      {
          0x83272BCB,
          {
              .crc32 = 0x83272BCB,
              .code = __0x83272BCB,
              .on_inject = [](auto*) { return false; },
              .on_draw = &mgsv::postprocess::bloom::OnCopyRenderBufferDraw,
          },
      },

      // Deferred composition variants. They apply the game's filmic tone curve,
      // before the later LUT/color-grading pass, and write the engine's float
      // scene color.
      MGSV_DEFERRED_COMPOSITE_SHADER(0xC973024D),  // DeferredRenderingFilmic_VolFog
      MGSV_DEFERRED_COMPOSITE_SHADER(0xBDE1F4CD),  // DR_TonemapRainFilter
      MGSV_DEFERRED_COMPOSITE_SHADER(0x6E29F0AB),  // DR_TonemapRainFilter_NoIR
      MGSV_DEFERRED_COMPOSITE_SHADER(0x2EA8F13F),  // DR_VolFog_TppTonemap
      MGSV_DEFERRED_COMPOSITE_SHADER(0x59B44963),  // DR_VolFog_TppTonemap_MD

      // FXAA.
      {
          0x900968FF,
          {
              .crc32 = 0x900968FF,
              .code = __0x900968FF,
          },
      },

      // The final GammaControl pass samples the baked 64x64x64 tonemap LUT at t4.
      {
          0x1FF96E86,
          {
              .crc32 = 0x1FF96E86,
              .code = __0x1FF96E86,
              .on_draw = [shader_injection](auto* cmd_list) {
                ShaderInjectData settings = {};
                {
                  const std::shared_lock lock(renodx::utils::mutex::global_mutex);
                  if (shader_injection->tone_map_type == 0.f) return true;
                  settings = *shader_injection;
                }
                return mgsv::tonemap::lut::OnGammaControlDraw(cmd_list, settings);
              },
              .on_drawn = &mgsv::tonemap::lut::OnGammaControlDrawn,
          },
      },

      // The named Tonemap shader is the late LUT/color-grading pass in MGSV.
      {
          0xE04D1471,
          {
              .crc32 = 0xE04D1471,
              .code = __0xE04D1471,
              .on_draw = &mgsv::postprocess::bloom::OnTonemapDraw,
              .on_drawn = &mgsv::postprocess::bloom::OnTonemapDrawn,
          },
      },
      {
          0xC0C26E46,
          {
              .crc32 = 0xC0C26E46,
              .code = __0xC0C26E46,
              .on_draw = &mgsv::postprocess::bloom::OnTonemapDraw,
              .on_drawn = &mgsv::postprocess::bloom::OnTonemapDrawn,
          },
      },
      // Light meter luminance pass (Tonemap_Lum_Lacc); keeps eye adaptation
      // tied to true exposure while the scene stays at post-scene exposure.
      {
          0x96BE4659,
          {
              .crc32 = 0x96BE4659,
              .code = __0x96BE4659,
          },
      },

      MGSV_DEFERRED_COMPOSITE_SHADER(0x410AE8C5),  // DeferredRenderingFilmic

      // Sun and local light draws. Type 0 is the sun; 1 to 4 are local light types.
      {0x5AFD2E17, capturing_sun_shader},
      {0x712F7222, directional_shadow_shader(0x712F7222, __0x712F7222, false)},
      {0x08292A5E, local_shadow_shader(0x08292A5E, __0x08292A5E, 1u, true)},
      {0x1D4DB9C5, local_shadow_shader(0x1D4DB9C5, __0x1D4DB9C5, 3u, true)},
      {0x80F0A0BC, local_shadow_shader(0x80F0A0BC, __0x80F0A0BC, 2u, true)},
      // SunLight_ES gets only the environment-specular capture, no enhanced shadows.
      {
          0x34B04FB1,
          {
              .crc32 = 0x34B04FB1,
              .code = __0x34B04FB1,
              .on_replace = [capture_active](auto* cmd_list) { return capture_active(cmd_list) || mgsv::engine::exposure::enabled.load(std::memory_order_relaxed); },
              .on_draw = capture_environment,
              .on_drawn = &mgsv::lighting::reflections::environment_specular::EndCapture,
          },
      },

      // Light variants by type. Each port keeps its native masks and material
      // response. Lights without shadow maps still get contact shadows and the
      // same spotlight limit.
      {0x0636037A, local_shadow_shader(0x0636037A, __0x0636037A, 2u, true)},
      // The largest-cascade sun fades its shadows to a world shadow mask (t13).
      {0x0C708B4B, directional_shadow_shader(0x0C708B4B, __0x0C708B4B, true, true)},
      {0x1B5FA666, local_shadow_shader(0x1B5FA666, __0x1B5FA666, 1u, true)},
      {0x22A2A1C6, local_shadow_shader(0x22A2A1C6, __0x22A2A1C6, 1u, true)},
      {0x246ED82C, local_shadow_shader(0x246ED82C, __0x246ED82C, 4u, true)},
      {0x3AA3593B, local_shadow_shader(0x3AA3593B, __0x3AA3593B, 2u, false)},
      {0x3AF9D807, local_shadow_shader(0x3AF9D807, __0x3AF9D807, 3u, true)},
      {0x4671E064, local_shadow_shader(0x4671E064, __0x4671E064, 1u, false)},
      {0x541068FC, local_shadow_shader(0x541068FC, __0x541068FC, 2u, false)},
      {0x699E8CD0, local_shadow_shader(0x699E8CD0, __0x699E8CD0, 4u, true)},
      {0x6C006674, local_shadow_shader(0x6C006674, __0x6C006674, 3u, true)},
      {0x73783915, local_shadow_shader(0x73783915, __0x73783915, 1u, false)},
      {0x77FA7216, local_shadow_shader(0x77FA7216, __0x77FA7216, 3u, false)},
      {0x81D871E3, local_shadow_shader(0x81D871E3, __0x81D871E3, 1u, false)},
      {0x8E139033, local_shadow_shader(0x8E139033, __0x8E139033, 3u, false)},
      {0xA54AA716, local_shadow_shader(0xA54AA716, __0xA54AA716, 4u, false)},
      {0xB067B01D, directional_shadow_shader(0xB067B01D, __0xB067B01D, false)},
      {0xB08273FD, local_shadow_shader(0xB08273FD, __0xB08273FD, 1u, false)},
      {0xCF3011AA, local_shadow_shader(0xCF3011AA, __0xCF3011AA, 4u, false)},
      {0xD3CF7256, local_shadow_shader(0xD3CF7256, __0xD3CF7256, 1u, true)},
      {0xD7F4F7B2, local_shadow_shader(0xD7F4F7B2, __0xD7F4F7B2, 3u, false)},
      {0xDB15C6F6, local_shadow_shader(0xDB15C6F6, __0xDB15C6F6, 3u, true)},
      {0xE82F8D58, local_shadow_shader(0xE82F8D58, __0xE82F8D58, 3u, false)},
      {0xFB8F891F, directional_shadow_shader(0xFB8F891F, __0xFB8F891F, true)},

      // Native reflection trace and its composite.
      {0xD6714838, {.crc32 = 0xD6714838, .code = __0xD6714838, .on_draw = &mgsv::lighting::reflections::native_chain::OnTrace}},
      {0xDC3A84C3, {.crc32 = 0xDC3A84C3, .code = __0xDC3A84C3, .on_draw = &mgsv::lighting::reflections::BeginComposite, .on_drawn = [](auto* cmd_list) { mgsv::lighting::reflections::EndComposite(cmd_list); mgsv::lighting::reflections::native_chain::OnResetCommandList(cmd_list); }}},
      // The two skin variants that use the ordered alpha tile on the prologue
      // doctor share the masked velocity pass's filter (rendering/coverage.hlsli).
      {0x993E9F08, {.crc32 = 0x993E9F08, .code = __0x993E9F08, .on_replace = &IsTemporalReconstructionOn, .on_inject = [](auto*) { return false; }}},
      {0x44C6EED8, {.crc32 = 0x44C6EED8, .code = __0x44C6EED8, .on_replace = &IsTemporalReconstructionOn, .on_inject = [](auto*) { return false; }}},
      // Velocity shaders opt out of constant injection. Their targets are
      // created as float (engine/render_targets.hpp), and projection_jitter.hpp
      // fixes the G-buffer pair's previous-position matrices when the engine
      // uploads them. While temporal reconstruction is on, the G-buffer pair's
      // ports write object motion in precise form and the camera-velocity port
      // writes the combined image in it (rendering/motion.hlsli); with it off
      // the game's shaders run.
      {0x9815404F, {.crc32 = 0x9815404F, .code = __0x9815404F, .on_replace = &IsTemporalReconstructionOn, .on_inject = [](auto*) { return false; }}},
      {0x58C10658, {.crc32 = 0x58C10658, .code = __0x58C10658, .on_replace = &IsTemporalReconstructionOn, .on_inject = [](auto*) { return false; }}},
      {0xA13321B6, {.crc32 = 0xA13321B6, .code = __0xA13321B6, .on_replace = &IsTemporalReconstructionOn, .on_inject = [](auto*) { return false; }}},
      // The fog volume passes and the enhanced diffuse lighting passes run just
      // before the first native skin-scatter pass. The scatter shader itself
      // stays native, because a port of it did not match its normal and angle
      // math.
      {
          0x6DAF0C4A,
          {
              .crc32 = 0x6DAF0C4A,
              .on_inject = [](auto*) { return false; },
              .on_draw = [shader_injection](auto* cmd_list) {
                mgsv::atmosphere::fog::Apply(cmd_list);
                mgsv::lighting::indirect::ScheduleChain(cmd_list, *shader_injection);
                return true; },
          },
      },
      // The second skin-scatter pass also stays native; the lighting passes run only once.
      {
          0xB2601810,
          {
              .crc32 = 0xB2601810,
              // Do not inject constants into the game's shader. Each added pass binds its own.
              .on_inject = [](reshade::api::command_list*) { return false; },
          },
      },

  };
  for (const auto& material : mgsv::materials::capture::MATERIAL_SHADERS) {
    shaders.emplace(material.hash, renodx::mods::shader::CustomShader{
                                       .crc32 = material.hash,
                                       .code = material.code,
                                       .on_replace = &mgsv::materials::capture::IsCaptureActive,
                                       .on_inject = [](auto*) { return false; },
                                       .on_draw = [capture_material](auto* cmd_list) { return capture_material(cmd_list, false); },
                                       .on_drawn = &mgsv::materials::capture::EndCapture,
                                   });
  }
  // Both shaders that fill the fog volume keep running; their draw's viewport
  // is widened to the volume's created size. Only VolFog_TppVolFog (0x99BEE81F)
  // draws with the fog material the mod's volume pass and the water read.
  for (const uint32_t hash : {0x99BEE81Fu, 0xD76ECA29u}) {
    shaders.emplace(hash, renodx::mods::shader::CustomShader{
                              .crc32 = hash,
                              .code = (hash == 0x99BEE81Fu ? std::span<const uint8_t>(__0x99BEE81F) : std::span<const uint8_t>(__0xD76ECA29)),
                              .on_draw = [fog_material = hash == 0x99BEE81Fu](auto* cmd_list) {
                                if (fog_material) mgsv::water::OnFogDraw(cmd_list);
                                return mgsv::atmosphere::fog::OnVolumeDraw(cmd_list, fog_material); },
                              .on_drawn = &mgsv::atmosphere::fog::OnVolumeDrawn,
                          });
  }
  // Lit particles and trails that read the fog volume. Their ports scale the
  // sun's term by the fog volume's sun visibility at the particle. The game has
  // most without shadows (NS), with its shadow maps (VF) and, at the highest
  // effects quality, with more samples of them (VF_EX). One port serves all
  // three: the shadow position is their last input, so a shader may leave it
  // out. The animated ones (TA) have another input after it and need a second.
  for (const auto& [hash, code] : std::to_array<std::pair<uint32_t, std::span<const uint8_t>>>({
           {0x73CC2D1Eu, __0x73CC2D1E},  // Prim_Poly_LitD_Fast
           {0x7C887529u, __0x73CC2D1E},
           {0x86C15FD3u, __0x73CC2D1E},
           {0xA21162DFu, __0xA21162DF},  // Prim_Poly_LitDP1
           {0xE65644C0u, __0xA21162DF},
           {0x9B2290ADu, __0xA21162DF},
           {0x835A5097u, __0x835A5097},  // Prim_Poly_LitDP2
           {0xF3BBA0ECu, __0x835A5097},
           {0x57DC1FF0u, __0x835A5097},
           {0x6A9A6354u, __0x6A9A6354},  // Prim_Poly_LitDP3
           {0xE26EEEBDu, __0x6A9A6354},
           {0x3C49F8EAu, __0x6A9A6354},
           {0xB170995Du, __0xB170995D},  // Prim_Poly_LitDP1TA
           {0xD24D642Au, __0xD24D642A},
           {0x29CDBB60u, __0xD24D642A},
           {0x42EA9E8Cu, __0x42EA9E8C},  // Prim_Poly_LitDP2TA
           {0x11017E15u, __0x11017E15},
           {0xB30A3B17u, __0x11017E15},
           {0xD350003Au, __0xD350003A},  // Prim_Poly_LitDP3TA
           {0x28322E91u, __0x28322E91},
           {0x2F1A132Bu, __0x28322E91},
           {0xD37E256Au, __0xD37E256A},  // Prim_Trail_Lit1
           {0x16403325u, __0xD37E256A},
       })) {
    shaders.emplace(hash, renodx::mods::shader::CustomShader{
                              .crc32 = hash,
                              .code = code,
                              .on_replace = &mgsv::atmosphere::fog::IsParticleInputBound,
                              .on_inject = [](auto*) { return false; },
                              .on_draw = &mgsv::atmosphere::fog::OnParticleDraw,
                              .on_drawn = &mgsv::atmosphere::fog::OnParticleDrawn,
                          });
  }
  // Self-lit particles, flames among them (effects/particles/emissive_particle.hlsli).
  // Prim_Poly_Softblend_DL_VF (0x94C2F79B) also draws painted canopy light shafts,
  // which read the fog volume's sun visibility (t22).
  for (const auto& [hash, code] : std::to_array<std::pair<uint32_t, std::span<const uint8_t>>>({
           {0x15E45F7Du, __0x15E45F7D},
           {0x07EFBA51u, __0x07EFBA51},
           {0x0F9A3B02u, __0x0F9A3B02},
           {0x94C2F79Bu, __0x94C2F79B},
           {0xDE2EC2B4u, __0xDE2EC2B4},
           {0x866654FDu, __0x866654FD},
           {0x6CD83BDEu, __0x6CD83BDE},
           {0xFD4DF766u, __0xFD4DF766},
           {0x3C0926F2u, __0x3C0926F2},
           {0x5102BECCu, __0x3C0926F2},  // The game holds this shader twice; see TWINS below.
       })) {
    if (hash == 0x94C2F79Bu) {
      shaders.emplace(hash, renodx::mods::shader::CustomShader{
                                .crc32 = hash,
                                .code = code,
                                .on_draw = [](auto* cmd_list) {
                                  mgsv::effects::fire::OnParticleDraw(cmd_list);
                                  return mgsv::atmosphere::fog::OnParticleDraw(cmd_list); },
                                .on_drawn = [](auto* cmd_list) {
                                  mgsv::atmosphere::fog::OnParticleDrawn(cmd_list);
                                  mgsv::effects::fire::OnParticleDrawn(cmd_list); },
                            });
    } else {
      shaders.emplace(hash, renodx::mods::shader::CustomShader{
                                .crc32 = hash,
                                .code = code,
                                .on_draw = &mgsv::effects::fire::OnParticleDraw,
                                .on_drawn = &mgsv::effects::fire::OnParticleDrawn,
                            });
    }
  }
  // Windows, windshields, lamps and lenses.
  for (const auto& shader : mgsv::lighting::forward::GLASS_SHADERS) {
    shaders.emplace(shader.hash, renodx::mods::shader::CustomShader{
                                     .crc32 = shader.hash,
                                     .code = shader.code,
                                     .on_draw = [cube_slot = shader.cube_slot](auto* cmd_list) { return mgsv::lighting::forward::OnGlassDraw(cmd_list, cube_slot); },
                                     .on_drawn = &mgsv::lighting::forward::OnGlassDrawn,
                                 });
  }
  // Splashes, spray, blood and raindrops.
  for (const auto& shader : mgsv::effects::liquids::LIQUID_SHADERS) {
    for (const uint32_t hash : shader.hashes) {
      shaders.emplace(hash, renodx::mods::shader::CustomShader{
                                .crc32 = hash,
                                .code = shader.code,
                                .on_draw = [is_rain_streak = shader.is_rain_streak](auto* cmd_list) {
                                  return mgsv::effects::liquids::OnLiquidDraw(cmd_list, is_rain_streak);
                                },
                                .on_drawn = &mgsv::effects::liquids::OnLiquidDrawn,
                            });
    }
  }
  // Rivers, ponds, puddles and downwash on water.
  for (size_t shader = 0; shader < mgsv::water::RIVER_SHADERS.size(); ++shader) {
    for (size_t hash_index = 0; hash_index < 2; ++hash_index) {
      const uint32_t hash = mgsv::water::RIVER_SHADERS[shader].hashes[hash_index];
      shaders.emplace(hash, renodx::mods::shader::CustomShader{
                                .crc32 = hash,
                                .code = mgsv::water::RIVER_SHADERS[shader].code,
                                .on_replace = &mgsv::water::UsesRiverPort,
                                .on_draw = [shader, hash_index](auto* cmd_list) {
                                  mgsv::water::OnRiverDraw(cmd_list, shader, hash_index);
                                  return true; },
                                .on_drawn = &mgsv::water::OnWaterDrawn,
                            });
    }
  }
  // The Fourier ocean.
  for (const auto& shader : mgsv::water::OCEAN_SHADERS) {
    for (const uint32_t hash : shader.hashes) {
      shaders.emplace(hash, renodx::mods::shader::CustomShader{
                                .crc32 = hash,
                                .code = shader.code,
                                .on_draw = [reads_scene_depth = shader.reads_scene_depth](auto* cmd_list) { return mgsv::water::OnOceanDraw(cmd_list, reads_scene_depth); },
                                .on_drawn = &mgsv::water::OnWaterDrawn,
                            });
    }
  }
  // The terrain depth and shadow draws (NewTerrain_Depth, NewTerrain_Shadow
  // and the _ln variant of each) show the fog volume and the terrain's sun
  // shadow where the map's height textures are.
  for (const uint32_t hash : {0x4710870Eu, 0xFC72369Au, 0xD68FF97Au, 0xEAF0D644u}) {
    shaders.emplace(hash, renodx::mods::shader::CustomShader{.crc32 = hash, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::rendering::terrain::OnTerrainDraw});
  }
  // Enhanced reflections cancel both the general and the sortie-floor native
  // traces. The shared filters are skipped only when they follow a canceled trace.
  shaders.emplace(0xA621C684u, renodx::mods::shader::CustomShader{.crc32 = 0xA621C684u, .code = __0xA621C684, .on_draw = &mgsv::lighting::reflections::native_chain::OnTrace});
  for (const uint32_t hash : {0xBC4665A3u, 0xB301C16Du}) {
    shaders.emplace(hash, renodx::mods::shader::CustomShader{.crc32 = hash, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::lighting::reflections::native_chain::OnTrace});
  }
  for (const uint32_t hash : {0x7B69DE2Bu, 0xE135BBD1u, 0x051711F2u, 0xA8529A23u}) {
    shaders.emplace(hash, renodx::mods::shader::CustomShader{.crc32 = hash, .on_inject = [](auto*) { return false; }, .on_draw = &mgsv::lighting::reflections::native_chain::OnFilter});
  }
  // Leave the native mask intact: it can precede selection of the planar path.
  shaders.emplace(0x93B69040u, renodx::mods::shader::CustomShader{.crc32 = 0x93B69040u, .code = __0x93B69040, .on_draw = &mgsv::lighting::reflections::BeginComposite, .on_drawn = [](auto* cmd_list) { mgsv::lighting::reflections::EndComposite(cmd_list); mgsv::lighting::reflections::native_chain::OnResetCommandList(cmd_list); }});
  // Deferred composition variants without a port keep the native shader and log
  // once when the game first uses them.
  struct NativeVariant {
    uint32_t hash;
    const char* message;
    reshade::log::level level = reshade::log::level::warning;
  };
  static constexpr auto NATIVE_VARIANTS = std::to_array<NativeVariant>({
      {.hash = 0xEF64DAEB, .message = "MgsvLighting: DeferredRendering 0xEF64DAEB observed; native shader retained, color path unverified"},
      {.hash = 0xCAE40369, .message = "MgsvLighting: DeferredRendering_VolFog 0xCAE40369 observed; native shader retained, color path unverified"},
      {.hash = 0x4B10100E, .message = "MgsvLighting: DeferredRenderingTone 0x4B10100E observed; native shader retained, color path unverified"},
      {.hash = 0xB42DC0EF, .message = "MgsvLighting: DeferredRenderingTone_GVFog 0xB42DC0EF observed; native shader retained, color path unverified"},
  });
  static std::array<std::atomic_flag, NATIVE_VARIANTS.size()> reported_variants = {};
  for (uint32_t index = 0u; index < NATIVE_VARIANTS.size(); ++index) {
    const auto& variant = NATIVE_VARIANTS[index];
    shaders.emplace(variant.hash, renodx::mods::shader::CustomShader{
                                      .crc32 = variant.hash,
                                      .on_inject = [](auto*) { return false; },
                                      .on_draw = [index, message = variant.message, level = variant.level](auto*) {
          if (!reported_variants[index].test_and_set(std::memory_order_relaxed)) {
            reshade::log::message(level, message);
          }
          return true; },
                                  });
  }
  // The game's shader set holds some shaders twice, with the same instructions
  // and bindings under two hashes, and runs one of each pair; which one is not
  // known in advance. A port named by one hash also replaces its twin.
  static constexpr auto TWINS = std::to_array<std::pair<uint32_t, std::span<const uint8_t>>>({
      {0x51BA0392, __0x52398872},  // Primitive_Tpp24hOcean
      {0x0092C258, __0xC15B18F4},  // Primitive_TppBaseOcean
      {0xCC05FAFC, __0x49CCEBC1},  // Primitive_TppSandWind
      {0x5F1C8F6B, __0xA23B6204},  // Primitive_TppFxSmoke_Sandstorm
      {0x91C4A87A, __0xC4B7795C},  // tpp3dfw_Wormhole
      {0xC4BE6ECB, __0x2B7E283E},  // tpp3dfw_WormholeForBigThings
      {0xE9351D6A, __0x2B479DA0},  // tpp3dfw_WormholeBigThingsMoving
      {0x9E5DECF7, __0xE847AD2B},  // tpp3dfw_WormholeMovingEffect
      {0xB26F03DB, __0xB4AF3A07},  // Prim_Poly_FastDraw_SSky
      {0x5617D364, __0x60A50F81},  // Prim_Poly_FastDraw_SSky_VF
      {0x23FFA1CC, __0xB86A5342},  // TppFireLights
      {0x2A33EF4F, __0x98EABCD1},  // fox3dfw_cnst_atuo_ad_vs
      {0x263AD7BB, __0xFE814D6C},  // fox3dfw_constant_srgb_auto_prim_vs
      {0xB3D80EE7, __0xFE814D6C},  // fox3dfw_cnst_srgb_auto_ad_vs
      {0xFE7C18B0, __0xFE814D6C},  // fox3dfw_cnst_srgb_auto_ad_prim_vs
      {0x20F27954, __0x6CFD29FD},  // Prim_Poly_RainScroll_DL_vs
      {0xB5CBCF5C, __0x67A095A2},  // Prim_Poly_FastDraw_DL_vs
      {0x27F76E29, __0x6193EF98},  // Prim_Poly_Softblend_DL_vs
      {0xB5289958, __0x3515CADA},  // Prim_Poly_TexAnmSoftBlend_DL_vs
      {0xAF43E1DB, __0xEAD2173A},  // Prim_Trail_Softblend_DL_vs
      {0xEEB09B5F, __0xDE3E0899},  // Primitive_TppFxFire_vs
  });
  for (const auto& [twin, code] : TWINS) {
    shaders.emplace(twin, renodx::mods::shader::CreateCustomShader(twin, code));
  }
  // merge keeps existing keys, so the entries above win over generated ones.
  shaders.merge(renodx::mods::shader::CustomShaders{__ALL_CUSTOM_SHADERS});
  return shaders;
}

#undef MGSV_DEFERRED_COMPOSITE_SHADER
#undef MGSV_BLOOM_SHADER
#undef MGSV_PROBE_VOLUME_SHADER

}  // namespace mgsv::game
