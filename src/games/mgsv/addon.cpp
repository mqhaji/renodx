/*
 * Copyright (C) 2026 Musa Haji
 * Copyright (C) 2026 ZioPao
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID                   ImU64
#define RENODX_MODS_SWAPCHAIN_VERSION 2
// #define DEBUG_LEVEL_0
// #define DEBUG_LEVEL_1
// #define DEBUG_LEVEL_2
// #define DEBUG_LEVEL_3

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <windows.h>

#include <d3d11.h>
#include <dxgi.h>

// Before reshade.hpp, which then sends every ImGui call to ReShade.
#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>
#include <include/reshade_api.hpp>
#include <include/reshade_api_device.hpp>
#include <include/reshade_api_format.hpp>
#include <include/reshade_api_pipeline.hpp>
#include <include/reshade_api_resource.hpp>
#include <include/reshade_events.hpp>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain_v2.hpp"
#include "../../utils/mutex.hpp"
#include "../../utils/random.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/shader.hpp"
#include "../../utils/state.hpp"
#include "../../utils/swapchain.hpp"
#include "atmosphere/clouds/runtime.hpp"
#include "atmosphere/fog/state.hpp"
#include "atmosphere/fog/volume.hpp"
#include "atmosphere/settings.hpp"
#include "atmosphere/sky/game_light.hpp"
#include "atmosphere/sky/runtime.hpp"
#include "atmosphere/sky/state.hpp"
#include "draw_distance/settings.hpp"
#include "effects/fire.hpp"
#include "engine/build.hpp"
#include "engine/draw_2d.hpp"
#include "engine/exposure.hpp"
#include "engine/frame_state.hpp"
#include "engine/fxaa.hpp"
#include "engine/game_frame.hpp"
#include "engine/image.hpp"
#include "engine/level_of_detail.hpp"
#include "engine/local_lights.hpp"
#include "engine/module_check.hpp"
#include "engine/motion_vectors.hpp"
#include "engine/particle_materials.hpp"
#include "engine/post_filter.hpp"
#include "engine/render_targets.hpp"
#include "engine/river_scroll.hpp"
#include "engine/shadow_range.hpp"
#include "engine/sky_state.hpp"
#include "engine/sun_steps.hpp"
#include "engine/views.hpp"
#include "licenses.hpp"
#include "lighting/indirect/ambient_diffuse.hpp"
#include "lighting/indirect/chain.hpp"
#include "lighting/indirect/passes.hpp"
#include "lighting/indirect/runtime.hpp"
#include "lighting/indirect/settings.hpp"
#include "lighting/indirect/source_preparation.hpp"
#include "lighting/indirect_lighting_mode.hpp"
#include "lighting/reflections/composite.hpp"
#include "lighting/reflections/environment_specular.hpp"
#include "lighting/reflections/native_chain.hpp"
#include "lighting/reflections/probe.hpp"
#include "lighting/reflections/result.hpp"
#include "lighting/reflections/runtime.hpp"
#include "lighting/shadows/noise.hpp"
#include "lighting/shadows/screen_space_shadows.hpp"
#include "lighting/shadows/settings.hpp"
#include "lighting/shadows/terrain_shadows.hpp"
#include "materials/brdf_lut.hpp"
#include "materials/capture.hpp"
#include "postprocess/bloom/bloom.hpp"
#include "postprocess/depth_of_field/depth_of_field.hpp"
#include "presentation/generation.hpp"
#include "presentation/low_latency.hpp"
#include "presentation/output/output.hpp"
#include "presentation/output/ui_compose.hpp"
#include "presentation/output/ui_layer.hpp"
#include "presentation/reflex.hpp"
#include "presentation/settings.hpp"
#include "presentation/stand_in.hpp"
#include "presentation/xess.hpp"
#include "reconstruction/d3d12.hpp"
#include "reconstruction/dispatch.hpp"
#include "reconstruction/input_capture.hpp"
#include "reconstruction/logging.hpp"
#include "reconstruction/output_size/resources.hpp"
#include "reconstruction/output_size/runtime.hpp"
#include "reconstruction/projection_jitter.hpp"
#include "reconstruction/provider_utils.hpp"
#include "reconstruction/resolution.hpp"
#include "reconstruction/runtime.hpp"
#include "reconstruction/scene_records.hpp"
#include "reconstruction/settings.hpp"
#include "reconstruction/state.hpp"
#include "rendering/d3d12_bridge.hpp"
#include "rendering/inputs.hpp"
#include "rendering/nrd.hpp"
#include "rendering/probe_controls.hpp"
#include "rendering/producer_records.hpp"
#include "rendering/rain_layer.hpp"
#include "rendering/scene_copy.hpp"
#include "rendering/submission.hpp"
#include "rendering/surface_record.hpp"
#include "rendering/terrain.hpp"
#include "rendering/texture_maps.hpp"
#include "settings.hpp"
#include "shaders.hpp"
#include "shared.h"
#include "tonemap/lut.hpp"
#include "water/settings.hpp"
#include "water/state.hpp"

namespace {

// These objects outlive all settings and shader callbacks that borrow them.
ShaderInjectData shader_injection = {};
mgsv::presentation::output::State output_state;
mgsv::reconstruction::settings::State reconstruction_settings;
mgsv::presentation::Settings presentation_settings;
mgsv::lighting::shadows::State shadow_settings;
mgsv::draw_distance::State draw_distance_settings;
renodx::utils::settings::Settings settings;
renodx::mods::shader::CustomShaders custom_shaders = mgsv::game::CreateShaders(&shader_injection);

void OnPresetOff() {
  mgsv::settings::ApplyPresetOff(&settings, &shader_injection, output_state);
}

// View tracking needs the selected swapchain to tell which view is presented, so
// it and the hooks that read its scopes install once a swapchain is selected.
void UpdateNativePresentation(reshade::api::swapchain* swapchain) {
  if (mgsv::engine::views::Install()) {
    mgsv::engine::views::SetPresentation(reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()));  // NOLINT(performance-no-int-to-ptr)
    mgsv::engine::post_filter::Install(mgsv::reconstruction::OnPostFilterStart);
    mgsv::engine::fxaa::Install();
    mgsv::engine::motion_vectors::Install(mgsv::reconstruction::scene_records::OnCameraVelocityRecorded);
    mgsv::engine::draw_2d::Install();
    mgsv::engine::frame_state::Install();
    mgsv::engine::exposure::on_record.store(
        +[](const mgsv::engine::exposure::Record& record) {
          const std::unique_lock settings_lock(renodx::utils::mutex::global_mutex);
          if (record.active && record.post_scale > 0.f) {
            shader_injection.post_scene_exposure_scale = record.post_scale;
            shader_injection.true_exposure = record.true_exposure;
          } else {
            shader_injection.post_scene_exposure_scale = 1.f;
            shader_injection.true_exposure = 0.f;
          }
        },
        std::memory_order_release);
    mgsv::engine::exposure::Install();
    mgsv::presentation::low_latency::UseDevice(reinterpret_cast<ID3D11Device*>(swapchain->get_device()->get_native()));  // NOLINT(performance-no-int-to-ptr)
    mgsv::engine::game_frame::Install(+[](mgsv::engine::game_frame::Stage stage, uint32_t frame) {
      if (stage == mgsv::engine::game_frame::Stage::BUILD) {
        mgsv::engine::frame_state::Update();
      }
      mgsv::presentation::low_latency::OnStage(stage, frame);
    });
    mgsv::reconstruction::logging::Info("native view ownership ready for selected presentation");
  } else {
    mgsv::reconstruction::logging::Warn("native view ownership unavailable: ", mgsv::engine::views::installation_status);
    mgsv::reconstruction::resolution::Fail("native view ownership unavailable");
  }
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool resize) {
  // Checked before the first frame, so the menu, the host and the shaders agree
  // from the start. Loading a library is not allowed during DllMain.
  const bool nrd_available = mgsv::rendering::denoising::LibraryAvailable();
  if (auto* device = swapchain->get_device(); device->get_api() == reshade::api::device_api::d3d11) {
    mgsv::reconstruction::providers::DetectVendor(device);
    mgsv::rendering::d3d12_bridge::CheckShaderSupport(reinterpret_cast<ID3D11Device*>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
  }
  {
    const std::unique_lock settings_lock(renodx::utils::mutex::global_mutex);
    shader_injection.nrd_available = (nrd_available ? 1.f : 0.f);
    shader_injection.d3d12_shaders_available =
        (mgsv::rendering::d3d12_bridge::shader_support.load() == mgsv::rendering::d3d12_bridge::ShaderSupport::SUPPORTED ? 1.f : 0.f);
  }
  mgsv::rendering::inputs::OnInitSwapchain(swapchain, resize);
  mgsv::presentation::output::OnInitSwapchain(&output_state, swapchain);
  if (mgsv::rendering::inputs::IsSelectedSwapchain(swapchain)) {
    UpdateNativePresentation(swapchain);
  }
}

// Releases what Enhanced indirect lighting recorded from the game's draws.
void ResetLightingRecords(reshade::api::device* device) {
  mgsv::lighting::reflections::environment_specular::Reset();
  mgsv::lighting::reflections::result::Reset();
  mgsv::materials::capture::Reset();
  mgsv::lighting::indirect::source_preparation::Reset();
  mgsv::lighting::indirect::ambient_diffuse::Reset();
  mgsv::atmosphere::sky::ResetGameLight();
  mgsv::lighting::indirect::ResetNativeLightViews(device);
}

void OnDestroySwapchain(reshade::api::swapchain* swapchain, bool resize) {
  const mgsv::rendering::submission::ExecutionGuard execution_guard;
  if (!mgsv::rendering::inputs::IsSelectedSwapchain(swapchain)) return;
  mgsv::engine::views::SetPresentation(nullptr);
  mgsv::rendering::inputs::OnDestroySwapchain(swapchain, resize);
  ResetLightingRecords(swapchain->get_device());
  mgsv::reconstruction::dispatch::ResetTemporalState("input swapchain retired");
  mgsv::reconstruction::output_size::Reset();
  mgsv::rendering::submission::CancelJobs();
  mgsv::rendering::rain_layer::Destroy();
}

void OnPresent(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect* source_rect,
    const reshade::api::rect* dest_rect,
    uint32_t dirty_rect_count,
    const reshade::api::rect* dirty_rects) {
  bool lighting_enabled = false;
  bool fog_volumetric = false;
  bool sky_enhanced = false;
  bool water_enhanced = false;
  bool fire_enhanced = false;
  bool sun_continuous = false;
  bool shadows_enhanced = false;
  float shadow_distance = 1.f;
  float object_distance = 0.f;
  bool reconstruction_enabled = false;
  bool tone_map_renodx = false;
  bool bloom_fft = false;
  bool bloom_disabled = false;
  bool dof_enhanced = false;
  bool d3d12_shaders = false;
  bool near_field_active = false;
  mgsv::atmosphere::fog::Controls fog_controls;
  bool selected_present = false;
  uint32_t shadow_noise_frame = 0u;
  float sun_beam_share = 1.f;
  mgsv::engine::exposure::Record exposure_record = {};
  bool exposure_active = false;
  {
    const std::shared_lock settings_lock(renodx::utils::mutex::global_mutex);
    // Enhanced indirect lighting needs the RenoDX tone mapper, NRD, Shader Model 6.8 and an
    // active temporal reconstruction, and its controls say so. This is the host side of
    // CUSTOM_MGSV_ENHANCED_INDIRECT_LIGHTING in shared.h.
    lighting_enabled = shader_injection.indirect_lighting_mode >= 0.5f && shader_injection.tone_map_type != 0.f
                       && shader_injection.nrd_available >= 0.5f && shader_injection.d3d12_shaders_available >= 0.5f
                       && shader_injection.reconstruction_mode != 0.f;
    reconstruction_enabled = shader_injection.reconstruction_mode != 0.f;
    tone_map_renodx = shader_injection.tone_map_type != 0.f;
    bloom_fft = tone_map_renodx && shader_injection.bloom_type >= 0.5f
                && shader_injection.bloom_strength > 0.f && reconstruction_enabled
                && shader_injection.d3d12_shaders_available >= 0.5f;
    bloom_disabled = !renodx::utils::settings::IsPresetOff() && shader_injection.bloom_strength <= 0.f;
    dof_enhanced = mgsv::postprocess::depth_of_field::enhanced::mode >= 0.5f
                   && reconstruction_enabled && shader_injection.d3d12_shaders_available >= 0.5f
                   && !mgsv::reconstruction::resolution::failed.load(std::memory_order_acquire)
                   && !mgsv::reconstruction::dispatch::submission_failure_pending.load(std::memory_order_acquire);
    const bool atmosphere_enhanced = shader_injection.atmosphere_mode >= 0.5f;
    fog_volumetric = atmosphere_enhanced;
    sky_enhanced = atmosphere_enhanced;
    near_field_active = fog_volumetric && lighting_enabled && shader_injection.fog_near_field >= 0.5f;
    // The host side of CUSTOM_MGSV_ENHANCED_WATER in shared.h.
    water_enhanced = shader_injection.water_mode >= 0.5f && shader_injection.tone_map_type != 0.f;
    // Likewise of CUSTOM_ENHANCED_FIRE.
    fire_enhanced = shader_injection.fire_mode >= 0.5f && shader_injection.tone_map_type != 0.f;
    sun_continuous = shader_injection.shadows_mode >= 0.5f && shadow_settings.sun_moon_movement >= 0.5f;
    shadows_enhanced = shader_injection.shadows_mode >= 0.5f;
    shadow_distance = draw_distance_settings.shadow_distance;
    // At 1 it still replaces what the options set; Off leaves that alone.
    if (!renodx::utils::settings::IsPresetOff()) {
      object_distance = draw_distance_settings.object_distance;
    }
    d3d12_shaders = shader_injection.d3d12_shaders_available >= 0.5f;
    fog_controls = {
        .shadow_strength = shader_injection.fog_shadow_strength,
        .terrain_shadows = shader_injection.fog_terrain_shadows >= 0.5f,
        .debug_view = static_cast<uint32_t>(shader_injection.atmosphere_debug_view),
        .local_lights = (shader_injection.shadows_mode >= 0.5f ? shader_injection.fog_local_lights : 0.f),
        .height_falloff = shader_injection.fog_height_falloff / mgsv::atmosphere::fog::HAZE_SCALE_HEIGHT,
        .mist_strength = shader_injection.fog_mist_strength,
        .unevenness = shader_injection.fog_unevenness,
        .near_field = near_field_active,
    };
  }
  {
    const mgsv::rendering::submission::ExecutionGuard execution_guard;
    const bool was_selected = mgsv::rendering::inputs::IsSelectedSwapchain(swapchain);
    mgsv::rendering::inputs::OnPresent(queue, swapchain, source_rect, dest_rect, dirty_rect_count, dirty_rects);
    if (mgsv::rendering::inputs::IsSelectedSwapchain(swapchain)) {
      // The swapchain is created before Present selects it, so view tracking
      // starts on the first selecting Present. OnInitSwapchain refreshes it
      // after a resize.
      if (!was_selected) {
        UpdateNativePresentation(swapchain);
      }
      if (lighting_enabled) {
        mgsv::materials::brdf_lut::EnsureCreated(
            reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native()));  // NOLINT(performance-no-int-to-ptr)
      } else {
        ResetLightingRecords(queue->get_device());
      }
      // The scene camera and motion records feed reflection history and the
      // lighting noise phase, so they are kept only while enhanced lighting is on.
      mgsv::rendering::producer_records::enabled.store(lighting_enabled, std::memory_order_release);
      mgsv::postprocess::bloom::fft::active.store(bloom_fft, std::memory_order_release);
      mgsv::postprocess::bloom::disabled.store(bloom_disabled, std::memory_order_release);
      const bool was_dof_enhanced = mgsv::postprocess::depth_of_field::enhanced::active.exchange(dof_enhanced, std::memory_order_acq_rel);
      if (was_dof_enhanced != dof_enhanced) {
        mgsv::postprocess::depth_of_field::history_invalidated.store(true, std::memory_order_release);
      }
      if (!dof_enhanced && mgsv::postprocess::depth_of_field::enhanced::HasRuntimeResources()) {
        mgsv::reconstruction::dx12::Drain();
        mgsv::postprocess::depth_of_field::enhanced::Destroy();
      }
      mgsv::lighting::indirect_lighting_enhanced.store(lighting_enabled, std::memory_order_release);
      mgsv::materials::capture::SetEnabled(queue->get_immediate_command_list(), lighting_enabled);
      mgsv::atmosphere::sky::main_block_enabled.store(lighting_enabled, std::memory_order_release);
      // Leaving Enhanced fog releases the fog passes' images and the game's
      // images they kept, and clears the history.
      if (mgsv::atmosphere::fog::volumetric.exchange(fog_volumetric, std::memory_order_acq_rel) && !fog_volumetric) {
        mgsv::atmosphere::fog::Destroy();
      }
      if (mgsv::atmosphere::fog::near_field::enabled.exchange(near_field_active, std::memory_order_acq_rel) && !near_field_active) {
        mgsv::atmosphere::fog::near_field::Destroy();
      }
      {
        const std::unique_lock fog_lock(mgsv::atmosphere::fog::state.mutex);
        mgsv::atmosphere::fog::state.controls = fog_controls;
      }
      if (mgsv::atmosphere::clouds::enhanced.exchange(sky_enhanced, std::memory_order_acq_rel) && !sky_enhanced) {
        mgsv::atmosphere::clouds::Destroy(/*keep_shadow_map=*/true);
      }
      mgsv::effects::fire::enhanced.store(fire_enhanced, std::memory_order_release);
      if (const bool scene_copy_wanted = sky_enhanced || fire_enhanced;
          mgsv::rendering::scene_copy::wanted.exchange(scene_copy_wanted, std::memory_order_acq_rel) && !scene_copy_wanted) {
        mgsv::rendering::scene_copy::Destroy();
      }
      // Turning off what reads the terrain drops the mod's references to its
      // images and the game's terrain textures; recorded lists, and the views
      // each deferred context bound last, hold theirs until recorded again.
      const bool terrain_wanted = fog_volumetric || shadows_enhanced;
      if (mgsv::lighting::shadows::terrain::enabled.exchange(terrain_wanted, std::memory_order_acq_rel) && !terrain_wanted) {
        mgsv::lighting::shadows::terrain::Destroy();
      }
      if (mgsv::rendering::terrain::wanted.exchange(terrain_wanted, std::memory_order_acq_rel) && !terrain_wanted) {
        mgsv::rendering::terrain::Destroy();
      }
      if (mgsv::water::enhanced.exchange(water_enhanced, std::memory_order_acq_rel) && !water_enhanced) {
        mgsv::water::Destroy();
      }
      static bool rain_layer_recon_was_enabled = false;
      if (std::exchange(rain_layer_recon_was_enabled, reconstruction_enabled) && !reconstruction_enabled) {
        mgsv::rendering::rain_layer::Destroy();
      }
      mgsv::rendering::texture_maps::MakeMissing(queue->get_immediate_command_list());
      mgsv::engine::river_scroll::AdvanceClock();
      // Flowing water's motion vectors and the rain on rivers need the engine's
      // scroll steps; the hook goes in the first time Water is Enhanced.
      static bool river_scroll_tried = false;
      if (water_enhanced && !std::exchange(river_scroll_tried, true)) {
        mgsv::engine::river_scroll::Install();
      }
      // The frame's river draws have run, and its reconstruction has read
      // their record.
      {
        const std::shared_lock record_lock(mgsv::rendering::surface_record::state.mutex);
        if (mgsv::rendering::surface_record::state.image.output != nullptr) {
          const std::array<float, 4> no_water = {};
          reinterpret_cast<ID3D11DeviceContext*>(queue->get_immediate_command_list()->get_native())->ClearUnorderedAccessViewFloat(mgsv::rendering::surface_record::state.image.output.Get(), no_water.data());  // NOLINT(performance-no-int-to-ptr)
        }
      }
      {
        const std::shared_lock rain_lock(mgsv::rendering::rain_layer::state.mutex);
        if (mgsv::rendering::rain_layer::state.rtv != nullptr) {
          const std::array<float, 4> no_rain = {};
          reinterpret_cast<ID3D11DeviceContext*>(queue->get_immediate_command_list()->get_native())->ClearRenderTargetView(mgsv::rendering::rain_layer::state.rtv.Get(), no_rain.data());  // NOLINT(performance-no-int-to-ptr)
        }
      }
      mgsv::engine::fxaa::skipped.store(reconstruction_enabled, std::memory_order_relaxed);
      // Continuous needs Enhanced shadows, so installing with them covers both.
      mgsv::engine::sun_steps::continuous.store(sun_continuous, std::memory_order_relaxed);
      if (!mgsv::engine::sun_steps::true_elevation.exchange(shadows_enhanced, std::memory_order_relaxed) && shadows_enhanced) {
        mgsv::engine::sun_steps::Install();
      }
      if (mgsv::engine::shadow_range::distance_scale.exchange(shadow_distance, std::memory_order_relaxed) == 1.f && shadow_distance != 1.f) {
        mgsv::engine::shadow_range::Install();
      }
      mgsv::engine::level_of_detail::distance_scale.store(object_distance, std::memory_order_relaxed);
      // The physical sky reads the engine's sun, moon, weather and level scale
      // every frame, and the fog its exposure; the hooks go in the first time
      // Sky, Fog or post-scene exposure needs them.
      const bool post_scene_exposure_wanted = tone_map_renodx && reconstruction_enabled
                                              && mgsv::engine::exposure::probe_enabled.load(std::memory_order_relaxed);
      static bool sky_state_tried = false;
      static bool sky_state_hooked = false;
      if ((sky_enhanced || fog_volumetric || post_scene_exposure_wanted) && !std::exchange(sky_state_tried, true)) {
        sky_state_hooked = mgsv::engine::sky_state::Install();
      }
      if (const bool physical_sky = sky_state_hooked && d3d12_shaders && sky_enhanced;
          mgsv::atmosphere::sky::enhanced.exchange(physical_sky, std::memory_order_acq_rel) && !physical_sky) {
        mgsv::atmosphere::sky::Destroy(reinterpret_cast<ID3D11DeviceContext*>(queue->get_immediate_command_list()->get_native()));  // NOLINT(performance-no-int-to-ptr)
      }
      mgsv::engine::sky_state::ambient_follows_sky.store(lighting_enabled, std::memory_order_release);
      const bool exposure_wanted = post_scene_exposure_wanted && sky_state_hooked && mgsv::engine::exposure::IsInstalled();
      exposure_active = exposure_wanted;
      if (mgsv::engine::exposure::enabled.exchange(exposure_wanted, std::memory_order_acq_rel) != exposure_wanted) {
        mgsv::reconstruction::dispatch::ResetTemporalState("post-scene exposure mode changed");
      }
      exposure_record = mgsv::engine::exposure::Latest();
      mgsv::engine::motion_vectors::wanted.store(lighting_enabled || mgsv::reconstruction::state::IsEnabled(), std::memory_order_release);
      shadow_noise_frame = mgsv::lighting::shadows::noise_frame.fetch_add(1u, std::memory_order_relaxed) + 1u;
      sun_beam_share = mgsv::engine::sky_state::Get().beam_share;
      mgsv::engine::sky_state::forward_beam_share.store(sun_beam_share, std::memory_order_relaxed);
      mgsv::atmosphere::sky::UpdateForwardAmbientLight(reinterpret_cast<ID3D11DeviceContext*>(queue->get_immediate_command_list()->get_native()));  // NOLINT(performance-no-int-to-ptr)
      mgsv::water::OnPresent(reinterpret_cast<ID3D11DeviceContext*>(queue->get_immediate_command_list()->get_native()));                            // NOLINT(performance-no-int-to-ptr)
      selected_present = true;
    }
  }
  if (selected_present) {
    const std::unique_lock settings_lock(renodx::utils::mutex::global_mutex);
    shader_injection.fog_near_field_active = (near_field_active ? 1.f : 0.f);
    shader_injection.shadow_noise_frame = static_cast<float>(shadow_noise_frame & 31u);
    shader_injection.sun_beam_share = sun_beam_share;
    shader_injection.frame_generation = static_cast<float>(std::max(mgsv::presentation::presented_frames.load(std::memory_order_relaxed), 1u));
    if (exposure_active && exposure_record.active && exposure_record.post_scale > 0.f) {
      shader_injection.post_scene_exposure_scale = exposure_record.post_scale;
      shader_injection.true_exposure = exposure_record.true_exposure;
    } else {
      shader_injection.post_scene_exposure_scale = 1.f;
      shader_injection.true_exposure = 0.f;
    }
  }
  (void)source_rect;
  (void)dest_rect;
  (void)dirty_rect_count;
  (void)dirty_rects;

  mgsv::presentation::ApplySettings(presentation_settings);
  mgsv::presentation::output::SyncOutputMode(&shader_injection, output_state);
  if (selected_present) {
    static bool tonemap_lut_was_renodx = false;
    ShaderInjectData lut_settings = {};
    {
      const std::shared_lock settings_lock(renodx::utils::mutex::global_mutex);
      lut_settings = shader_injection;
    }
    const bool tonemap_lut_renodx = (lut_settings.tone_map_type != 0.f);
    if (tonemap_lut_renodx) {
      mgsv::tonemap::lut::EnsureUpdated(queue->get_immediate_command_list(), lut_settings);
    } else if (tonemap_lut_was_renodx) {
      mgsv::tonemap::lut::Destroy();
    }
    tonemap_lut_was_renodx = tonemap_lut_renodx;
  }
  const auto output_color_space = (mgsv::presentation::output::IsHDROutputSelected(output_state)
                                       ? reshade::api::color_space::hdr10_st2084
                                       : reshade::api::color_space::srgb_nonlinear);
  if (swapchain->get_color_space() != output_color_space) {
    renodx::utils::swapchain::ChangeColorSpace(swapchain, output_color_space);
  }

  mgsv::presentation::output::ui_compose::OnPresent(queue, swapchain);
  mgsv::rendering::cpu_timing::OnPresent();
}

void OnDestroyDevice(reshade::api::device* device) {
  // Only the game's D3D11 device matters here. The bridge's D3D12 device can
  // be released during D3D11 teardown and must not start this.
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  if (!mgsv::rendering::inputs::IsSelectedDevice(device)) return;
  // Remove these hooks before taking the execution lock: a cut in progress
  // inside them can be waiting for that lock.
  mgsv::engine::post_filter::Detach();
  mgsv::engine::motion_vectors::Detach();
  mgsv::engine::draw_2d::Detach();
  mgsv::presentation::antilag2::Stop();
  mgsv::engine::game_frame::Detach();
  mgsv::engine::frame_state::Detach();
  mgsv::engine::exposure::on_record.store(nullptr, std::memory_order_release);
  mgsv::engine::exposure::Detach();
  mgsv::presentation::reflex::Stop();
  const mgsv::rendering::submission::ExecutionGuard execution_guard;
  mgsv::engine::views::Shutdown();
  mgsv::lighting::reflections::Destroy();
  mgsv::materials::brdf_lut::Destroy();
  mgsv::lighting::reflections::ReleaseSceneDepthView();
  mgsv::atmosphere::sky::Destroy(nullptr);
  mgsv::atmosphere::fog::Destroy();
  mgsv::atmosphere::clouds::Destroy();
  mgsv::rendering::scene_copy::Destroy();
  mgsv::rendering::texture_maps::Destroy();
  mgsv::lighting::shadows::terrain::Destroy();
  mgsv::rendering::terrain::Destroy();
  mgsv::water::Destroy();
  mgsv::rendering::rain_layer::Destroy();
  mgsv::tonemap::lut::Destroy();
  mgsv::rendering::inputs::OnDestroyDevice(device);
  ResetLightingRecords(device);
  mgsv::lighting::indirect::Destroy(device);
  mgsv::lighting::shadows::DestroyNoise(device);
  mgsv::lighting::indirect::DestroyLightPassLayout(device);
  mgsv::lighting::indirect::DestroyFallbackViews(device);
}

template <reshade::addon_event EVENT>
void UseEvent(DWORD fdw_reason, typename reshade::addon_event_traits<EVENT>::decl callback) {
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<EVENT>(callback);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<EVENT>(callback);
  }
}

bool initialized = false;

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for METAL GEAR SOLID V: THE PHANTOM PAIN";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;
      reshade::register_overlay(nullptr, mgsv::licenses::DrawLicenses);

      // Build the menu. Core settings come first because bloom inserts its
      // controls among them in Effects; each other feature appends its section.
      mgsv::settings::AppendSettings(&settings, &shader_injection, &output_state);
      mgsv::postprocess::bloom::AppendSettings(&settings, &shader_injection);
      mgsv::postprocess::depth_of_field::AppendSettings(&settings, &shader_injection);
      mgsv::lighting::shadows::AppendSettings(&settings, &shader_injection, &shadow_settings);
      mgsv::reconstruction::settings::AppendSettings(&settings, &shader_injection, &reconstruction_settings);
      mgsv::presentation::AppendSettings(&settings, &presentation_settings);
      mgsv::lighting::indirect::AppendSettings(&settings, &shader_injection);
      mgsv::atmosphere::AppendSettings(&settings, &shader_injection);
      mgsv::water::AppendSettings(&settings, &shader_injection);
      mgsv::draw_distance::AppendSettings(&settings, &draw_distance_settings);

      // Before the menu is first drawn, list the features whose engine entries
      // or structure fields did not verify in the running executable.
      if (std::ranges::none_of(settings, [](auto* setting) { return setting->section == "Game Version"; })) {
        std::string unavailable;
        for (const auto& requirement : {
                 mgsv::engine::module_check::REQUIREMENT,
                 mgsv::engine::views::REQUIREMENT,
                 mgsv::engine::render_targets::REQUIREMENT,
                 mgsv::engine::motion_vectors::REQUIREMENT,
                 mgsv::engine::draw_2d::REQUIREMENT,
                 mgsv::engine::post_filter::REQUIREMENT,
                 mgsv::engine::fxaa::REQUIREMENT,
                 mgsv::engine::game_frame::REQUIREMENT,
                 mgsv::engine::frame_state::REQUIREMENT,
                 mgsv::engine::exposure::REQUIREMENT,
                 mgsv::reconstruction::projection_jitter::REQUIREMENT,
                 mgsv::reconstruction::resolution::REQUIREMENT,
                 mgsv::engine::local_lights::REQUIREMENT,
                 mgsv::engine::local_lights::BOX_REQUIREMENT,
                 mgsv::engine::sun_steps::REQUIREMENT,
                 mgsv::engine::shadow_range::REQUIREMENT,
                 mgsv::engine::level_of_detail::REQUIREMENT,
                 mgsv::engine::sky_state::REQUIREMENT,
                 mgsv::engine::river_scroll::REQUIREMENT,
                 mgsv::engine::particle_materials::REQUIREMENT,
             }) {
          if (mgsv::engine::Verified(requirement)) continue;
          unavailable.append(unavailable.empty() ? "" : ", ").append(requirement.feature);
        }
        if (!unavailable.empty()) {
          settings.insert(
              settings.begin(),
              new renodx::utils::settings::Setting{
                  .value_type = renodx::utils::settings::SettingValueType::TEXT,
                  .label = "This version of the game is not supported by: " + unavailable + ". They stay off; the ReShade log lists what did not match.",
                  .section = "Game Version",
                  .tint = 0xFF0000,
              });
        }
      }

      if (!initialized) {
        renodx::mods::swapchain::v2::force_borderless = true;
        renodx::mods::swapchain::v2::prevent_full_screen = true;

        renodx::mods::swapchain::v2::SetUseHDR10();
        renodx::mods::swapchain::v2::set_color_space = false;

        renodx::utils::settings::on_preset_changed_callbacks.emplace_back(
            [] { mgsv::reconstruction::transitions::ApplySettingsSnapshot(reconstruction_settings); });

        // Settings reach shaders in b13 (RenoDXSettings in shared.h). Only the
        // game's D3D11 shaders get that buffer; the D3D12 passes bind their own.
        renodx::mods::shader::expected_constant_buffer_index = 13;
        renodx::mods::shader::on_create_pipeline_layout = [](reshade::api::device* device, std::span<reshade::api::pipeline_layout_param>) {
          return device->get_api() == reshade::api::device_api::d3d11;
        };
        renodx::mods::shader::minimum_constant_buffer_stages =
            reshade::api::shader_stage::vertex
            | reshade::api::shader_stage::pixel
            | reshade::api::shader_stage::compute;
        renodx::mods::swapchain::v2::expected_constant_buffer_index = 13;

        // Keep the tuning and diagnostic groups out of the way on first open.
        // Every other section stays expanded, so only the "(Advanced)" groups start collapsed.
        renodx::utils::settings::open_sections_by_default = false;
        renodx::utils::settings::default_open_sections = {
            "Game Version",
            "Temporal Anti-Aliasing",
            "Frame Generation",
            "Presets",
            "Output",
            "Tone Mapping",
            "Color Grading",
            "Effects",
            "Direct Lighting",
            "Indirect Lighting",
            "Atmosphere",
            "Water",
            "Draw Distance",
            "Options",
            "Links",
            "About",
        };

        initialized = true;
      }

      // Swapchain selection, Present and device teardown for the whole mod.
      // The UI layer sees a copy before output_size repeats it on its textures.
      reshade::register_event<reshade::addon_event::copy_resource>(mgsv::presentation::output::ui_layer::OnCopyResource);
      reshade::register_event<reshade::addon_event::copy_texture_region>(mgsv::presentation::output::ui_layer::OnCopyTextureRegion);
      reshade::register_event<reshade::addon_event::copy_resource>(mgsv::reconstruction::output_size::OnCopyResource);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);

      break;
    case DLL_PROCESS_DETACH:
      // Skip Detours removal and spin-waits during process termination to
      // avoid deadlocking under the Windows loader lock.
      if (lpv_reserved == nullptr) {
        mgsv::engine::particle_materials::Detach();
        mgsv::engine::river_scroll::Detach();
        mgsv::engine::sky_state::Detach();
        mgsv::engine::shadow_range::Detach();
        mgsv::engine::sun_steps::Detach();
        mgsv::engine::fxaa::Detach();
        mgsv::engine::post_filter::Detach();
        mgsv::engine::motion_vectors::Detach();
        mgsv::engine::draw_2d::Detach();
        mgsv::engine::game_frame::Detach();
        mgsv::engine::frame_state::Detach();
        mgsv::engine::exposure::Detach();
        mgsv::engine::views::Shutdown();
        mgsv::engine::module_check::Detach();
      }
      reshade::unregister_overlay(nullptr, mgsv::licenses::DrawLicenses);
      reshade::unregister_event<reshade::addon_event::copy_resource>(mgsv::reconstruction::output_size::OnCopyResource);
      reshade::unregister_event<reshade::addon_event::copy_texture_region>(mgsv::presentation::output::ui_layer::OnCopyTextureRegion);
      reshade::unregister_event<reshade::addon_event::copy_resource>(mgsv::presentation::output::ui_layer::OnCopyResource);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      renodx::mods::swapchain::v2::set_color_space = true;
      reshade::unregister_addon(h_module);
      break;
  }
  // Load the persisted temporal mode before the runtime reads it so shaders
  // and native reconstruction cannot disagree during the first frame.
  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    mgsv::presentation::output::SyncOutputMode(&shader_injection, output_state);
    // The game creates its swap chain for the mode saved at startup.
    mgsv::presentation::startup_provider.store(mgsv::presentation::NormalizeProvider(presentation_settings.mode), std::memory_order_release);
  }

  if (fdw_reason == DLL_PROCESS_ATTACH) {
    renodx::utils::state::use_snapshot = true;
  }
  renodx::utils::resource::Use(fdw_reason);
  renodx::utils::shader::Use(fdw_reason);
  renodx::utils::state::Use(fdw_reason);
  // Interfaces for the development probe.
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    mgsv::lighting::reflections::UseProbe(true);
    mgsv::reconstruction::dx12::UseProbe(true);
    mgsv::rendering::probe::UseProbe(true);
    mgsv::rendering::probe::transition.store(
        +[](std::string_view key, float value) {
          namespace reconstruction = mgsv::reconstruction;
          if (key == "FxUpscalingQuality") {
            return reconstruction::settings::UpdateSetting(reconstruction_settings.upscaling_quality_setting, value);
          }
          // Not a saved setting: 1 fills upscaled scenes without reconstructing them.
          if (key == "ReconstructionFillOnly") {
            const bool fill_only = (value >= 0.5f);
            reconstruction::input_capture::probe_fill_only.store(fill_only, std::memory_order_release);
            mgsv::postprocess::depth_of_field::enhanced::fill_only.store(fill_only, std::memory_order_release);
            return true;
          }
          // Not a saved setting: 0 adds the game's far depth-of-field layer unsteadied.
          if (key == "DepthOfFieldSteadyEdges") {
            mgsv::postprocess::depth_of_field::steady_far_edges.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          // Not a saved setting: 0 hides the game's UI, as the UI Visibility control does.
          if (key == "UIVisibility") {
            reconstruction::output_size::ui_visible.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          // Not a saved setting: 0 draws the game's UI into the image, as the game does.
          if (key == "UiLayer") {
            mgsv::presentation::output::ui_layer::enabled.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          // Not a saved setting: 0 keeps vanilla per-draw scene exposure for A/B checks.
          if (key == "PostSceneExposure") {
            mgsv::engine::exposure::probe_enabled.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          // Not a saved setting: 1 shows only DLSS-G interpolated frames.
          if (key == "DlssgShowOnlyInterpolated") {
            mgsv::presentation::dlss::show_only_interpolated.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          // Not a saved setting: 1 shows only XeSS-FG interpolated frames.
          if (key == "XefgShowOnlyInterpolated") {
            mgsv::presentation::xess::show_only_interpolated.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          // Not a saved setting: 1 enables XeSS-FG UI composition, 0 uses UI interpolation.
          if (key == "XefgUiComposition") {
            mgsv::presentation::xess::ui_composition_enabled.store(value >= 0.5f, std::memory_order_relaxed);
            return true;
          }
          if (key == "LowLatencyMode") {
            return reconstruction::settings::UpdateSetting(presentation_settings.low_latency_setting, value);
          }
          if (key != "AntiAliasingMode") return false;
          const auto mode = reconstruction::state::NormalizeTemporalMode(value);
          const auto* option = reconstruction::transitions::FindTemporalModeOption(mode);
          if (option == nullptr || (option->unavailable_reason != nullptr && option->unavailable_reason() != nullptr)
              || !reconstruction::settings::UpdateSetting(reconstruction_settings.temporal_mode_setting, static_cast<float>(mode))) return false;
          reconstruction::transitions::TransitionTemporalMode(reconstruction_settings, static_cast<float>(mode), "probe request");
          return true;
        },
        std::memory_order_release);
    mgsv::rendering::probe::read_extra_state.store(
        +[](mgsv::rendering::probe::EngineState* out) {
          if (out == nullptr) return;
          namespace dlssg = mgsv::presentation::dlss;
          out->dlssg_started = dlssg::telemetry.started.load(std::memory_order_relaxed);
          out->dlssg_on = dlssg::telemetry.on.load(std::memory_order_relaxed);
          out->dlssg_mode = dlssg::telemetry.mode.load(std::memory_order_relaxed);
          out->dlssg_status = dlssg::telemetry.status.load(std::memory_order_relaxed);
          out->dlssg_frames_requested = dlssg::telemetry.frames_requested.load(std::memory_order_relaxed);
          out->dlssg_frames_presented = dlssg::telemetry.frames_presented.load(std::memory_order_relaxed);
          out->dlssg_frames_max = dlssg::telemetry.frames_max.load(std::memory_order_relaxed);
          out->dlssg_dynamic_supported = dlssg::telemetry.dynamic_supported.load(std::memory_order_relaxed);
          out->dlssg_vsync_supported = dlssg::telemetry.vsync_supported.load(std::memory_order_relaxed);
          out->dlssg_min_size = dlssg::telemetry.min_size.load(std::memory_order_relaxed);
          mgsv::presentation::reflex::ReadTelemetry(&out->reflex_backend, &out->reflex_mode, &out->reflex_low_latency_available, &out->reflex_on_since);
          out->pcl_pings_received = mgsv::presentation::pcl_stats::pings_received.load(std::memory_order_relaxed);
          out->pcl_pings_marked = mgsv::presentation::pcl_stats::pings_marked.load(std::memory_order_relaxed);
          out->pacing_gpu_frame_us = mgsv::presentation::pacing::last_gpu_frame_us.load(std::memory_order_relaxed);
          out->pacing_to_present_us = mgsv::presentation::pacing::last_to_present_us.load(std::memory_order_relaxed);
          out->recon_mode = static_cast<uint32_t>(mgsv::reconstruction::state::GetTemporalMode());
          out->dlss_model = static_cast<uint32_t>(mgsv::reconstruction::dlss::GetModel());
          out->dlss_history_initialized = mgsv::reconstruction::dlss::resources.history_initialized;
          out->dlss_resets = mgsv::reconstruction::dlss::history_resets.load(std::memory_order_relaxed);
          out->recon_invalidations = mgsv::reconstruction::dispatch::reprojection_invalidations.load(std::memory_order_relaxed);
          if (const char* reason = mgsv::reconstruction::dlss::last_reset_reason.load(std::memory_order_relaxed); reason != nullptr) {
            std::snprintf(out->recon_last_reset_reason.data(), out->recon_last_reset_reason.size(), "%s", reason);
          }
          if (const char* cut = mgsv::engine::frame_state::Get().last_cut_reason; cut != nullptr) {
            std::snprintf(out->frame_last_cut_reason.data(), out->frame_last_cut_reason.size(), "%s", cut);
          }
          out->dlss_last_exposure_active = mgsv::reconstruction::dx12::runtime.last_exposure_active;
          out->dlss_last_exposure_scale = mgsv::reconstruction::dx12::runtime.last_exposure_scale;
        },
        std::memory_order_release);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    mgsv::lighting::reflections::UseProbe(false);
    mgsv::reconstruction::dx12::UseProbe(false);
    mgsv::rendering::probe::transition.store(nullptr, std::memory_order_release);
    mgsv::rendering::probe::read_extra_state.store(nullptr, std::memory_order_release);
    mgsv::rendering::probe::UseProbe(false);
  }
  // Each feature's device, command list and resource callbacks. module_check and
  // render_targets must hook at init_device, which runs inside device creation,
  // before the engine runs its check and creates its first target.
  UseEvent<reshade::addon_event::init_device>(fdw_reason, mgsv::engine::module_check::OnInitDevice);
  UseEvent<reshade::addon_event::init_device>(fdw_reason, mgsv::engine::render_targets::OnInitDevice);
  UseEvent<reshade::addon_event::init_device>(fdw_reason, mgsv::engine::particle_materials::OnInitDevice);
  UseEvent<reshade::addon_event::destroy_device>(fdw_reason, mgsv::engine::render_targets::OnDestroyDevice);
  UseEvent<reshade::addon_event::init_device>(fdw_reason, mgsv::lighting::shadows::screen_space::OnInitDevice);
  UseEvent<reshade::addon_event::destroy_device>(fdw_reason, mgsv::lighting::shadows::screen_space::OnDestroyDevice);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::lighting::shadows::screen_space::OnInitCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::lighting::shadows::screen_space::OnResetCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::lighting::shadows::screen_space::OnDestroyCommandList);
  UseEvent<reshade::addon_event::init_device>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnInitDevice);
  UseEvent<reshade::addon_event::init_device>(fdw_reason, mgsv::materials::capture::OnInitDevice);
  UseEvent<reshade::addon_event::destroy_device>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnDestroyDevice);
  UseEvent<reshade::addon_event::destroy_device>(fdw_reason, mgsv::materials::capture::OnDestroyDevice);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::postprocess::bloom::OnInitCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnInitCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::materials::capture::OnInitCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::lighting::indirect::source_preparation::OnInitCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::lighting::indirect::ambient_diffuse::OnInitCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnResetCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::materials::capture::OnResetCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::lighting::indirect::source_preparation::OnResetCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::lighting::indirect::ambient_diffuse::OnResetCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::lighting::reflections::native_chain::OnInitCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::lighting::reflections::OnInitCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::lighting::reflections::native_chain::OnDestroyCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::lighting::reflections::OnDestroyCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::lighting::reflections::native_chain::OnResetCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::lighting::reflections::OnResetCommandList);
  UseEvent<reshade::addon_event::copy_resource>(fdw_reason, mgsv::lighting::reflections::native_chain::OnCopyResource);
  UseEvent<reshade::addon_event::copy_texture_region>(fdw_reason, mgsv::lighting::reflections::native_chain::OnCopyTexture);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnDestroyCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::materials::capture::OnDestroyCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::lighting::indirect::source_preparation::OnDestroyCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::lighting::indirect::ambient_diffuse::OnDestroyCommandList);
  UseEvent<reshade::addon_event::clear_render_target_view>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnClearRenderTarget);
  UseEvent<reshade::addon_event::clear_render_target_view>(fdw_reason, mgsv::lighting::reflections::result::OnClearRenderTarget);
  UseEvent<reshade::addon_event::clear_render_target_view>(fdw_reason, mgsv::materials::capture::OnClearRenderTarget);
  UseEvent<reshade::addon_event::clear_render_target_view>(fdw_reason, mgsv::lighting::shadows::screen_space::OnClearRenderTarget);
  UseEvent<reshade::addon_event::destroy_resource>(fdw_reason, mgsv::lighting::reflections::environment_specular::OnDestroyResource);
  UseEvent<reshade::addon_event::destroy_resource>(fdw_reason, mgsv::lighting::reflections::result::OnDestroyResource);
  UseEvent<reshade::addon_event::destroy_resource>(fdw_reason, mgsv::materials::capture::OnDestroyResource);
  UseEvent<reshade::addon_event::destroy_resource>(fdw_reason, mgsv::lighting::indirect::source_preparation::OnDestroyResource);
  UseEvent<reshade::addon_event::destroy_resource>(fdw_reason, mgsv::lighting::indirect::ambient_diffuse::OnDestroyResource);
  UseEvent<reshade::addon_event::clear_render_target_view>(fdw_reason, mgsv::lighting::indirect::ambient_diffuse::OnClearRenderTarget);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::postprocess::bloom::OnDestroyCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::postprocess::bloom::OnResetCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::rendering::scene_copy::OnInitCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::rendering::scene_copy::OnResetCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::rendering::scene_copy::OnDestroyCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::water::OnInitCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::water::OnResetCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::water::OnDestroyCommandList);
  UseEvent<reshade::addon_event::init_command_list>(fdw_reason, mgsv::tonemap::lut::OnInitCommandList);
  UseEvent<reshade::addon_event::reset_command_list>(fdw_reason, mgsv::tonemap::lut::OnResetCommandList);
  UseEvent<reshade::addon_event::destroy_command_list>(fdw_reason, mgsv::tonemap::lut::OnDestroyCommandList);
  mgsv::reconstruction::Use(fdw_reason, reconstruction_settings);

  renodx::utils::random::Use(fdw_reason, {&shader_injection.film_grain_random});

  renodx::mods::swapchain::v2::Use(fdw_reason, &shader_injection);
  mgsv::presentation::Use(fdw_reason);
  mgsv::presentation::reflex::Use(fdw_reason);

  if (fdw_reason == DLL_PROCESS_DETACH) {
    mgsv::postprocess::depth_of_field::Use(fdw_reason);
    mgsv::presentation::output::ui_compose::Use(fdw_reason);
    mgsv::presentation::output::ui_layer::Use(fdw_reason);
    mgsv::reconstruction::output_size::Use(fdw_reason);
  }
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    mgsv::reconstruction::output_size::Use(fdw_reason);
    mgsv::presentation::output::ui_layer::Use(fdw_reason);
    mgsv::presentation::output::ui_compose::Use(fdw_reason);
    mgsv::postprocess::depth_of_field::Use(fdw_reason);
  }

  return TRUE;
}
