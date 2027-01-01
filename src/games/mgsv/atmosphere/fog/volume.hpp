// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_FOG_VOLUME_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_FOG_VOLUME_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../engine/frame_state.hpp"
#include "../../engine/render_targets.hpp"
#include "../../engine/sky_state.hpp"
#include "../../engine/views.hpp"
#include "../../lighting/shadows/batch.hpp"
#include "../../lighting/shadows/noise.hpp"
#include "../../lighting/shadows/terrain_shadows.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/inputs.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/submission.hpp"
#include "../../rendering/terrain.hpp"
#include "../clouds/runtime.hpp"
#include "../sky/environment.hpp"
#include "near_field.hpp"
#include "state.hpp"

// The engine's fog volume, which engine/render_targets.hpp creates with more
// cells per slice than the engine asks for when Fog is Enhanced at startup.
// The engine fills it with one draw at the start of a view (VolFog_TppVolFog,
// or Fog_DrawVolume without the game's fog material) under a viewport fixed
// at 512 x 256. That draw's vertex shader works in fractions of the image, so
// it fills any size once the viewport covers the whole image.
//
// With Fog set to Enhanced, the mod fills the main view's volume again just
// before the first skin-scatter pass: after the sun's shadow maps are drawn
// and before deferred composition, the volume's first reader. It evaluates the
// game's fog with the fog draw's constants and adds what that draw lacks: the
// sun's or moon's light reaches a cell only where the cascade shadow maps and
// the cloud shadow let it. Three compute passes do it: fog_visibility (one
// frame's shadows per cell), fog_history (those blended over time) and
// fog_volume (the light gathered along each screen column). Other views keep
// the game's draw, and so does a view whose volume Fog_DrawVolume fills: that
// shader reads none of the fog material.
//
// The cascade shadow maps end near the camera. Where the map has terrain,
// fog_terrain_heights gathers the engine's height pages for horizon sky
// visibility, and terrain sun shadows reuse the shared sweep from
// lighting/shadows/terrain_shadows.hpp.
//
// Local lights light the fog too, which the game's fog does not have. Their
// list is the one Enhanced shadows gather for contact shadows
// (lighting/shadows/batch.hpp), so this part runs only with Shadows set to
// Enhanced. fog_light_bins sorts the lights into blocks of cells,
// fog_local_lights estimates each cell's light from its block's few lights,
// and fog_history blends that over time for fog_volume to add. A shadowed
// spot light's shadow map is copied at its draw (spot_shadows.hpp), because the
// game reuses one map for every such light.
//
// fog_visibility also gives each cell its optical thickness, thinned with
// height and, for thick fog, made uneven with a drifting noise made here
// once. The ports of the lit particle shaders read a copy of the visibility
// image (particles.hpp).
namespace mgsv::atmosphere::fog {

// The viewport the engine set for the draw in progress on this thread. The
// draw and both callbacks run in sequence on the thread that records it.
inline thread_local std::optional<D3D11_VIEWPORT> engine_viewport;

inline void Destroy() {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> retired_sky_openness;
  {
    const std::unique_lock lock(state.mutex);
    {
      const std::unique_lock environment_lock(sky::environment.mutex);
      sky::environment.fog_constants = {};
    }
    state.fog_constants = {};
    state.sun_constants = {};
    state.engine_volume.Reset();
    state.rain_cover.Reset();
    state.shadow_map.Reset();
    state.cloud_shadow.Reset();
    state.world_shadow_mask.Reset();
    retired_sky_openness = std::move(state.sky_openness);
    state.sky_openness_generation = 0u;
    state.sky_openness_scene = 0u;
    state.sky_openness_cut_generation = 0u;
    state.sky_openness_fog_frame = 0u;
    state.sky_openness_width = 0u;
    state.sky_openness_height = 0u;
    state.previous_scene_id = 0u;
    state.fog_scenes = {};
    state.shadow_scenes = {};
    state.volume.Reset();
    state.volume_output.Reset();
    state.estimate = {};
    state.visibility = {};
    state.particle_visibility.Reset();
    state.particle_visibility_input.Reset();
    state.particle_visibility_filled = false;
    state.terrain_heights = {};
    state.light_bins = {};
    state.local_estimate = {};
    state.local_light = {};
    state.spot_shadows = {};
    state.spot_shadow_records.Reset();
    state.spot_shadow_records_input.Reset();
    state.particle_spot_shadow_records.Reset();
    state.particle_spot_shadow_records_input.Reset();
    state.spot_shadow_tiles = {};
    state.spot_shadow_scene = 0u;
    state.spot_shadow_count = 0u;
    state.noise.Reset();
    state.previous_scene.Reset();
    state.pass_constants.Reset();
    state.visibility_shader = {};
    state.volume_shader = {};
    state.terrain_heights_shader = {};
    state.light_bins_shader = {};
    state.local_lights_shader = {};
    state.spot_shadow_shader = {};
    state.noise_init_shader = {};
    state.linear_clamp.Reset();
    state.less_linear_clamp.Reset();
    state.linear_wrap.Reset();
    state.last_clock_seconds = -1.0;
    state.accumulated_fog_time = 0.0;
    state.history = false;
    state.local_history = false;
    state.history_cut_generation = 0u;
  }
  near_field::Destroy();
}

inline bool OnVolumeDraw(reshade::api::command_list* cmd_list, bool fog_material) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
  context->OMGetRenderTargets(1u, &target, nullptr);
  if (target == nullptr) return true;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  target->GetResource(&resource);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (FAILED(resource.As(&texture))) return true;
  D3D11_TEXTURE2D_DESC description;
  texture->GetDesc(&description);
  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  context->RSGetViewports(&viewport_count, &viewport);
  if (viewport_count == 0u) return true;
  engine_viewport = viewport;
  viewport.Width = static_cast<float>(description.Width);
  viewport.Height = static_cast<float>(description.Height);
  context->RSSetViewports(1u, &viewport);

  // Keep the main view's draw inputs for the passes that fill its volume, and
  // for the sky environment map's physical far fog when Sky is Enhanced.
  const auto owner = engine::views::GetScope().owner;
  const bool want_fog = volumetric.load(std::memory_order_acquire);
  const bool want_sky = sky::enhanced.load(std::memory_order_acquire);
  if (!fog_material || (!want_fog && !want_sky) || !engine::views::IsPresentedMainView(owner)) return true;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rain_cover;
  context->PSGetShaderResources(0u, 1u, &rain_cover);
  const std::unique_lock lock(state.mutex);
  if (!rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, FOG_DRAW_RANGES, state.fog_constants)) return true;
  if (want_fog && volumetric.load(std::memory_order_acquire) && rain_cover != nullptr) {
    state.rain_cover = std::move(rain_cover);
    state.engine_volume = texture;
    state.fog_scenes.Add(owner.scene);
  } else if (want_sky) {
    const std::unique_lock environment_lock(sky::environment.mutex);
    sky::environment.fog_constants = {state.fog_constants[2], state.fog_constants[3], nullptr, nullptr};
  }
  return true;
}

inline void OnVolumeDrawn(reshade::api::command_list* cmd_list) {
  if (!engine_viewport.has_value()) return;
  reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->RSSetViewports(1u, &*engine_viewport);  // NOLINT(performance-no-int-to-ptr)
  engine_viewport.reset();
}

// Called for the main view's sun or moon draw inside the cascades' reach,
// which binds the shadow maps (t3) and the cloud shadow (t4).
// SSLighting2_Sun_LargestCascade also binds the world shadow mask its shadows
// fade to (t13).
inline void OnShadowedSunDraw(reshade::api::command_list* cmd_list, bool has_world_shadow_mask) {
  const auto owner = engine::views::GetScope().owner;
  if (!volumetric.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadow_map;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cloud_shadow;
  context->PSGetShaderResources(3u, 1u, &shadow_map);
  context->PSGetShaderResources(4u, 1u, &cloud_shadow);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> world_shadow_mask;
  if (has_world_shadow_mask) {
    context->PSGetShaderResources(13u, 1u, &world_shadow_mask);
  }
  const std::unique_lock lock(state.mutex);
  if (!volumetric.load(std::memory_order_acquire) || shadow_map == nullptr || !rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, SUN_DRAW_RANGES, state.sun_constants)) return;
  state.shadow_map = std::move(shadow_map);
  state.cloud_shadow = std::move(cloud_shadow);
  state.world_shadow_mask = std::move(world_shadow_mask);
  state.shadow_scenes.Add(owner.scene);
}

// Called at the first skin-scatter pass. Cuts the list there and fills the
// main view's volume when the cut executes.
inline void Apply(reshade::api::command_list* cmd_list) {
  const auto owner = engine::views::GetScope().owner;
  if (!volumetric.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return;
  // Cutting the list needs the submission bridge whatever else is on; the
  // next Present installs it, and until then the game's fog stays.
  rendering::submission::install_requested.store(true, std::memory_order_release);
  if (rendering::submission::Device() == nullptr) return;
  // The game replays its lists for many frames; a replay runs the recorded
  // copies of the draws' constants again, so the job runs on each execution
  // with the view build it was recorded for.
  const auto fill = [scene = owner.scene](reshade::api::command_list* immediate, const rendering::submission::Execution& /*execution*/) {
    const std::unique_lock lock(state.mutex);
    if (!volumetric.load(std::memory_order_acquire) || !state.fog_scenes.Has(scene) || state.engine_volume == nullptr) return;
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native());  // NOLINT(performance-no-int-to-ptr)
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_TEXTURE2D_DESC description;
    state.engine_volume->GetDesc(&description);
    if (description.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && description.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::warning, "MgsvFog: the engine's fog volume is not a 16-bit float image; the game's fog stays.");
      }
      return;
    }

    // 1. Resources: the images at the volume's size, the shaders, then what
    // is made once.
    using rendering::d3d11_resources::CreateImage;
    using rendering::d3d11_resources::CreateSampler;
    D3D11_TEXTURE2D_DESC current = {};
    if (state.volume != nullptr) {
      state.volume->GetDesc(&current);
    }
    if (current.Width != description.Width || current.Height != description.Height) {
      const D3D11_TEXTURE2D_DESC volume = {
          .Width = description.Width,
          .Height = description.Height,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
      };
      D3D11_TEXTURE2D_DESC particle_visibility = volume;
      particle_visibility.Format = DXGI_FORMAT_R16G16_FLOAT;
      particle_visibility.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const auto create_image = [&device, &description](DXGI_FORMAT format, rendering::d3d11_resources::Image* image) {
        return CreateImage(device.Get(), description.Width, description.Height, format, image);
      };
      // A row per bin of the volume's cells, an entry per kept light: the
      // light and the share of it the bin takes. The bins pass only writes it.
      const UINT bins = (((description.Width / 32u) + BIN_CELLS - 1u) / BIN_CELLS) * (((description.Height / 4u) + BIN_CELLS - 1u) / BIN_CELLS) * (128u / BIN_SLICES);
      state.volume.Reset();
      state.particle_visibility_filled = false;
      state.history = false;
      state.local_history = false;
      const bool created = SUCCEEDED(device->CreateTexture2D(&volume, nullptr, &state.volume))
                           && SUCCEEDED(device->CreateUnorderedAccessView(state.volume.Get(), nullptr, state.volume_output.ReleaseAndGetAddressOf()))
                           // 32-bit, so the thicknesses summed along a column
                           // keep the game's transmittance to float rounding;
                           // z carries per-cell sky visibility.
                           && create_image(DXGI_FORMAT_R32G32B32A32_FLOAT, &state.estimate)
                           // Half floats: x is sun visibility (above 1 in cloud
                           // gaps), y is sky visibility (0 to 1). A blend that
                           // keeps 95% of the old value still moves it unless
                           // the change is under about 1%.
                           && create_image(DXGI_FORMAT_R16G16_FLOAT, &state.visibility[0])
                           && create_image(DXGI_FORMAT_R16G16_FLOAT, &state.visibility[1])
                           && SUCCEEDED(device->CreateTexture2D(&particle_visibility, nullptr, state.particle_visibility.ReleaseAndGetAddressOf()))
                           && SUCCEEDED(device->CreateShaderResourceView(state.particle_visibility.Get(), nullptr, state.particle_visibility_input.ReleaseAndGetAddressOf()))
                           // The local lights' light, exposed as the scene is,
                           // so half floats.
                           && create_image(DXGI_FORMAT_R16G16B16A16_FLOAT, &state.local_estimate)
                           && create_image(DXGI_FORMAT_R16G16B16A16_FLOAT, &state.local_light[0])
                           && create_image(DXGI_FORMAT_R16G16B16A16_FLOAT, &state.local_light[1])
                           && CreateImage(device.Get(), BIN_LIGHTS, bins, DXGI_FORMAT_R32G32_UINT, &state.light_bins);
      if (!created) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvFog: could not create the fog volume images; the game's fog stays.");
        }
        state.volume.Reset();
        return;
      }
    }
    struct Source {
      const char* name;
      std::span<const uint8_t> embedded;
      rendering::live_shaders::ComputeShader* shader;
    };
    const std::array<Source, 7> sources = {{
        {.name = "fog_visibility", .embedded = __fog_visibility, .shader = &state.visibility_shader},
        {.name = "fog_volume", .embedded = __fog_volume, .shader = &state.volume_shader},
        {.name = "fog_terrain_heights", .embedded = __fog_terrain_heights, .shader = &state.terrain_heights_shader},
        {.name = "fog_light_bins", .embedded = __fog_light_bins, .shader = &state.light_bins_shader},
        {.name = "fog_local_lights", .embedded = __fog_local_lights, .shader = &state.local_lights_shader},
        {.name = "fog_spot_shadow", .embedded = __fog_spot_shadow, .shader = &state.spot_shadow_shader},
        {.name = "fog_noise_init", .embedded = __fog_noise_init, .shader = &state.noise_init_shader},
    }};
    for (const auto& [name, embedded, shader] : sources) {
      rendering::live_shaders::Update(device.Get(), name, embedded, shader);
    }
    if (state.linear_clamp == nullptr) {
      const D3D11_BUFFER_DESC previous_scene = {.ByteWidth = FOG_DRAW_RANGES[1].bytes, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_BUFFER_DESC pass_constants = {.ByteWidth = sizeof(PassConstants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      bool failed = !CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, &state.linear_clamp)
                    || !CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, state.linear_wrap.ReleaseAndGetAddressOf())
                    // The game compares its shadow maps the same way: a lookup
                    // returns the share of the footprint whose stored depth is
                    // greater than the reference, which is nearer the light.
                    || !CreateSampler(device.Get(), D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP,
                                      state.less_linear_clamp.ReleaseAndGetAddressOf(), D3D11_COMPARISON_LESS)
                    || FAILED(device->CreateBuffer(&previous_scene, nullptr, state.previous_scene.ReleaseAndGetAddressOf()))
                    || FAILED(device->CreateBuffer(&pass_constants, nullptr, state.pass_constants.ReleaseAndGetAddressOf()))
                    // Heights as the engine's atlas stores them, for horizon sky visibility.
                    || !CreateImage(device.Get(), TERRAIN_TEXELS, TERRAIN_TEXELS, DXGI_FORMAT_R16_UNORM, &state.terrain_heights)
                    // The spot shadow atlas: stored depths as the game's maps
                    // hold them, which are small and close together far from
                    // the light, so half floats.
                    || !CreateImage(device.Get(), SPOT_SHADOW_TILES * SPOT_SHADOW_TEXELS, SPOT_SHADOW_TILES * SPOT_SHADOW_TEXELS, DXGI_FORMAT_R16_FLOAT, &state.spot_shadows);
      // The atlas's records, zeroed, and each tile's index.
      const std::array<float, SPOT_SHADOWS * SPOT_SHADOW_RECORD_BYTES / 4u> no_records = {};
      const D3D11_BUFFER_DESC records = {.ByteWidth = sizeof(no_records), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      const D3D11_SUBRESOURCE_DATA records_data = {.pSysMem = no_records.data()};
      D3D11_SHADER_RESOURCE_VIEW_DESC records_view = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
      records_view.Buffer.NumElements = sizeof(no_records) / 16u;
      failed = failed
               || FAILED(device->CreateBuffer(&records, &records_data, state.spot_shadow_records.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(state.spot_shadow_records.Get(), &records_view, state.spot_shadow_records_input.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateBuffer(&records, &records_data, state.particle_spot_shadow_records.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(state.particle_spot_shadow_records.Get(), &records_view, state.particle_spot_shadow_records_input.ReleaseAndGetAddressOf()));
      for (uint32_t tile = 0u; tile < SPOT_SHADOWS && !failed; ++tile) {
        const std::array<uint32_t, 4> index = {tile};
        const D3D11_BUFFER_DESC constants = {.ByteWidth = sizeof(index), .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
        const D3D11_SUBRESOURCE_DATA constants_data = {.pSysMem = index.data()};
        failed = FAILED(device->CreateBuffer(&constants, &constants_data, state.spot_shadow_tiles[tile].ReleaseAndGetAddressOf()));
      }

      // 128^3 tileable RG8_UNORM Perlin-Worley 3D noise generated once on GPU.
      if (state.noise == nullptr && state.noise_init_shader.shader != nullptr) {
        const D3D11_TEXTURE3D_DESC noise_desc = {
            .Width = NOISE_TEXELS,
            .Height = NOISE_TEXELS,
            .Depth = NOISE_TEXELS,
            .MipLevels = 0u,
            .Format = DXGI_FORMAT_R8G8_UNORM,
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET,
            .MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS,
        };
        Microsoft::WRL::ComPtr<ID3D11Texture3D> noise_volume;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> noise_uav;
        const bool noise_failed = FAILED(device->CreateTexture3D(&noise_desc, nullptr, &noise_volume))
                                  || FAILED(device->CreateShaderResourceView(noise_volume.Get(), nullptr, state.noise.ReleaseAndGetAddressOf()))
                                  || FAILED(device->CreateUnorderedAccessView(noise_volume.Get(), nullptr, &noise_uav));
        if (noise_failed) {
          state.noise.Reset();
          failed = true;
        } else {
          const auto saved_noise = rendering::d3d11_compute_state::Capture(immediate);
          ID3D11UnorderedAccessView* null_uav = nullptr;
          context->CSSetShader(state.noise_init_shader.shader.Get(), nullptr, 0u);
          context->CSSetUnorderedAccessViews(0u, 1u, noise_uav.GetAddressOf(), nullptr);
          context->Dispatch(NOISE_TEXELS / 4u, NOISE_TEXELS / 4u, NOISE_TEXELS / 4u);
          context->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
          context->GenerateMips(state.noise.Get());
          rendering::d3d11_compute_state::Restore(immediate, saved_noise);
        }
      }
      if (failed) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvFog: could not create the fog passes' samplers, buffers, noise or terrain and shadow images; the game's fog stays.");
        }
        state.linear_clamp.Reset();
      }
    }
    if (state.linear_clamp == nullptr || std::ranges::any_of(sources, [](const auto& source) { return source.shader->shader == nullptr; })) return;

    // 2. What this view build recorded. Without a shadowed sun draw and
    // without terrain every cell is lit, which gives the game's fog.
    const bool shadow_maps = state.shadow_scenes.Has(scene) && state.shadow_map != nullptr;
    const auto terrain_inputs = rendering::terrain::Read(scene);
    const bool terrain_map = terrain_inputs.drawn;
    const bool terrain = state.controls.terrain_shadows && terrain_map;
    // The local lights of this view build, if Enhanced shadows gathered any:
    // their batch fills its light buffer before the lights draw, which is
    // before this point of the frame.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> lights;
    if (auto* gathered = immediate->get_device()->get_private_data<lighting::shadows::batch::DeviceState>(); gathered != nullptr && state.controls.local_lights > 0.f) {
      const std::shared_lock gathered_lock(gathered->mutex);
      if (gathered->frame_storage != nullptr && gathered->frame_storage->lights_scene.load(std::memory_order_acquire) == scene) {
        lights = gathered->frame_storage->light_srv;
      }
    }
    if (terrain) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::info, "MgsvFog: the main view draws terrain; its shadows reach the fog.");
      }
    }
    const auto frame_state_now = engine::frame_state::Get();
    const uint64_t cut_generation = frame_state_now.cut_generation;
    if (state.history && state.history_cut_generation != cut_generation) {
      state.history = false;
      state.local_history = false;
    }
    const double now_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (state.last_clock_seconds >= 0.0 && frame_state_now.pause_mask == 0u) {
      const double dt = std::clamp(now_seconds - state.last_clock_seconds, 0.0, 0.1);
      state.accumulated_fog_time = std::fmod(state.accumulated_fog_time + dt, 131072.0);
    }
    state.last_clock_seconds = now_seconds;
    const auto sky_now = engine::sky_state::Get();
    sky::BoundViews sky_tables;
    if (sky::enhanced.load(std::memory_order_acquire)) {
      const std::shared_lock sky_lock(sky::published.mutex);
      sky_tables = sky::published.views;
    }
    Microsoft::WRL::ComPtr<ID3D11Buffer> sky_materials;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sky_level;
    {
      const std::unique_lock environment_lock(sky::environment.mutex);
      sky_materials = sky::environment.sky_constants[0];
      sky_level = sky::environment.level_input;
      sky::environment.fog_constants = {state.fog_constants[2], state.fog_constants[3], terrain_map ? terrain_inputs.constants[1] : nullptr, state.pass_constants};
    }
    const bool physical_medium = sky::enhanced.load(std::memory_order_acquire) && sky_tables[3] != nullptr && sky_materials != nullptr;
    const auto frame_images = engine::render_targets::ReadFrameImages();
    const auto& depth_img = frame_images[static_cast<size_t>(engine::render_targets::FrameTarget::DEPTH)];
    D3D11_TEXTURE2D_DESC depth_desc = {};
    if (depth_img.texture != nullptr) {
      depth_img.texture->GetDesc(&depth_desc);
    }
    const auto selected_inputs = rendering::inputs::ReadSelection(immediate->get_device());
    const bool ambient_follows_sky = engine::sky_state::ambient_follows_sky.load(std::memory_order_acquire);
    const bool use_sky_openness = physical_medium
                                  && state.history
                                  && ambient_follows_sky
                                  && state.sky_openness != nullptr
                                  && state.sky_openness_generation == selected_inputs.generation
                                  && state.sky_openness_fog_frame == state.frame
                                  && state.sky_openness_scene == state.previous_scene_id
                                  && state.sky_openness_cut_generation == cut_generation
                                  && depth_desc.Width > 0u
                                  && state.sky_openness_width == depth_desc.Width
                                  && state.sky_openness_height == depth_desc.Height;
    const bool use_indoor_exposure_fallback = physical_medium && !use_sky_openness;
    const auto scene_exposure = engine::exposure::Latest();
    const PassConstants constants = {
        .frame = state.frame,
        .flags = (shadow_maps ? FLAG_SHADOW_MAPS : 0u)
                 | (shadow_maps && state.cloud_shadow != nullptr ? FLAG_CLOUD_SHADOW : 0u)
                 | (state.history ? FLAG_HISTORY : 0u)
                 | (shadow_maps && state.world_shadow_mask != nullptr ? FLAG_WORLD_SHADOW_MASK : 0u)
                 | (terrain ? FLAG_TERRAIN : 0u)
                 | (terrain_map ? FLAG_TERRAIN_MAP : 0u)
                 | (lights != nullptr ? FLAG_LOCAL_LIGHTS : 0u)
                 | (state.history && state.local_history ? FLAG_LOCAL_HISTORY : 0u)
                 | (physical_medium ? FLAG_PHYSICAL_MEDIUM : 0u)
                 | (sky_level != nullptr ? FLAG_SKY_LEVEL : 0u)
                 | (use_sky_openness ? FLAG_SKY_OPENNESS : 0u)
                 | (use_indoor_exposure_fallback ? FLAG_INDOOR_EXPOSURE_FALLBACK : 0u),
        .shadow_strength = state.controls.shadow_strength,
        .debug_view = state.controls.debug_view,
        .local_lights = state.controls.local_lights,
        .cells_x = description.Width / 32u,
        .cells_y = description.Height / 4u,
        .height_falloff = state.controls.height_falloff,
        .time = static_cast<float>(state.accumulated_fog_time),
        .unevenness = state.controls.unevenness,
        .fog_exposure = engine::sky_state::FogExposure(),
        .post_exposure_scale = (scene_exposure.active && scene_exposure.post_scale > 0.f ? scene_exposure.post_scale : 1.f),
        .mist_strength = state.controls.mist_strength,
        .cloudiness = sky_now.cloudiness,
        .beam_share = sky_now.beam_share,
        .location = sky_now.location,
        .toward_sun = {sky_now.toward_sun[0], sky_now.toward_sun[1], sky_now.toward_sun[2], (sky_now.updates > 0u ? 1.f : 0.f)},
    };
    context->UpdateSubresource(state.pass_constants.Get(), 0u, nullptr, &constants, 0u, 0u);

    // 3. The passes. Registers follow fog_volume.hlsli and the shaders.
    const auto saved = rendering::d3d11_compute_state::Capture(immediate);
    const size_t result = state.frame & 1u;
    const std::array<ID3D11Buffer*, 12> buffers = {
        state.fog_constants[0].Get(),
        terrain_inputs.constants[0].Get(),
        state.fog_constants[1].Get(),
        state.sun_constants[1].Get(),
        state.fog_constants[2].Get(),
        state.fog_constants[3].Get(),
        state.sun_constants[0].Get(),
        state.sun_constants[2].Get(),
        terrain_inputs.constants[1].Get(),
        state.previous_scene.Get(),
        state.pass_constants.Get(),
        sky_materials.Get(),
    };
    const std::array<ID3D11SamplerState*, 3> samplers = {state.linear_clamp.Get(), state.less_linear_clamp.Get(), state.linear_wrap.Get()};
    const std::array<ID3D11UnorderedAccessView*, 3> no_outputs = {};
    context->CSSetConstantBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data());
    context->CSSetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
    // Every pass sets the same twelve input slots, so none keeps an image a
    // later pass writes.
    const auto run = [context, &no_outputs](ID3D11ComputeShader* shader, const std::array<ID3D11ShaderResourceView*, 12>& inputs,
                                            const std::array<ID3D11UnorderedAccessView*, 3>& outputs, UINT width, UINT height) {
      context->CSSetShader(shader, nullptr, 0u);
      context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
    };
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> terrain_shadow_views;
    if (terrain) {
      run(state.terrain_heights_shader.shader.Get(), {terrain_inputs.tiles.Get(), terrain_inputs.atlas.Get()}, {state.terrain_heights.output.Get()}, TERRAIN_TEXELS, TERRAIN_TEXELS);
      terrain_shadow_views = lighting::shadows::terrain::EnsureForFog(
          immediate, scene, shadow_maps ? state.sun_constants[0].Get() : nullptr, shadow_maps ? state.sun_constants[1].Get() : nullptr, terrain_inputs);
    }
    const auto fast_noise_view = lighting::shadows::GetNoiseView(immediate->get_device());
    const auto cloud_shadow_view = clouds::GetShadowMap();
    run(state.visibility_shader.shader.Get(),
        {state.shadow_map.Get(), state.cloud_shadow.Get(), cloud_shadow_view.Get(), depth_img.shader_view.Get(), use_sky_openness ? state.sky_openness.Get() : nullptr, state.world_shadow_mask.Get(), terrain_shadow_views[0].Get(),
         state.terrain_heights.input.Get(), terrain_shadow_views[1].Get(), terrain_shadow_views[2].Get(), fast_noise_view.Get(), state.noise.Get()},
        {state.estimate.output.Get()}, description.Width, description.Height);
    if (lights != nullptr) {
      // One thread per bin: the bins along x and those along depth side by
      // side, by the bins along y.
      run(state.light_bins_shader.shader.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, lights.Get(), nullptr, state.spot_shadow_records_input.Get()},
          {state.light_bins.output.Get()},
          (((description.Width / 32u) + BIN_CELLS - 1u) / BIN_CELLS) * (128u / BIN_SLICES), ((description.Height / 4u) + BIN_CELLS - 1u) / BIN_CELLS);
      run(state.local_lights_shader.shader.Get(),
          {nullptr, nullptr, nullptr, state.estimate.input.Get(), state.rain_cover.Get(), nullptr, nullptr, lights.Get(), state.light_bins.input.Get(),
           state.spot_shadow_records_input.Get(), state.spot_shadows.input.Get()},
          {state.local_estimate.output.Get()}, description.Width, description.Height);
    }
    // One thread per screen column: fused temporal history blend and front-to-back integration.
    run(state.volume_shader.shader.Get(),
        {nullptr, cloud_shadow_view.Get(), state.visibility[1u - result].input.Get(), state.estimate.input.Get(), state.rain_cover.Get(),
         lights != nullptr ? state.local_estimate.input.Get() : nullptr, lights != nullptr ? state.local_light[1u - result].input.Get() : nullptr,
         nullptr, nullptr, sky_tables[3].Get(), sky_level.Get()},
        {state.volume_output.Get(), state.visibility[result].output.Get(), lights != nullptr ? state.local_light[result].output.Get() : nullptr},
        description.Width / 32u, description.Height / 4u);
    if (near_field::enabled.load(std::memory_order_acquire) && physical_medium) {
      if (depth_img.texture != nullptr && depth_img.shader_view != nullptr) {
        auto& bridge = rendering::d3d12_bridge::Get(device.Get());
        const std::array<ID3D11ShaderResourceView*, 19> near_inputs = {
            state.shadow_map.Get(),
            state.cloud_shadow.Get(),
            cloud_shadow_view.Get(),
            use_sky_openness ? state.sky_openness.Get() : nullptr,
            state.rain_cover.Get(),
            state.world_shadow_mask.Get(),
            terrain_shadow_views[0].Get(),
            lights.Get(),
            terrain_shadow_views[1].Get(),
            state.spot_shadow_records_input.Get(),
            fast_noise_view.Get(),
            state.noise.Get(),
            state.terrain_heights.input.Get(),
            terrain_shadow_views[2].Get(),
            depth_img.shader_view.Get(),
            sky_tables[3].Get(),
            sky_level.Get(),
            lights != nullptr ? state.light_bins.input.Get() : nullptr,
            lights != nullptr ? state.spot_shadows.input.Get() : nullptr,
        };
        near_field::RunMarchD3D11(device.Get(), context, &bridge, scene, depth_desc.Width, depth_desc.Height, near_inputs, cut_generation);
      }
    }
    // The particle ports' copy of this frame's visibility.
    Microsoft::WRL::ComPtr<ID3D11Resource> visibility;
    state.visibility[result].input->GetResource(&visibility);
    context->CopyResource(state.particle_visibility.Get(), visibility.Get());
    state.particle_visibility_filled = true;
    // Keep a copy of this frame's spot-shadow records for forward rain draws,
    // then empty the working buffer so a light that stops drawing leaves no
    // shadow behind.
    context->CopyResource(state.particle_spot_shadow_records.Get(), state.spot_shadow_records.Get());
    const std::array<float, SPOT_SHADOWS * SPOT_SHADOW_RECORD_BYTES / 4u> no_records = {};
    context->UpdateSubresource(state.spot_shadow_records.Get(), 0u, nullptr, no_records.data(), 0u, 0u);

    context->CopySubresourceRegion(state.engine_volume.Get(), 0u, 0u, 0u, 0u, state.volume.Get(), 0u, nullptr);
    context->CopyResource(state.previous_scene.Get(), state.fog_constants[1].Get());
    rendering::d3d11_compute_state::Restore(immediate, saved);
    ++state.frame;
    state.previous_scene_id = scene;
    state.history_cut_generation = cut_generation;
    state.history = true;
    state.local_history = lights != nullptr;
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::info, "MgsvFog: the mod fills the main view's fog volume.");
    }
  };
  if (!rendering::submission::Schedule(cmd_list, {.run = fill})) {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::warning, "MgsvFog: could not insert the fog passes; the game's fog stays in that recorded frame and its replays.");
    }
  }
}

}  // namespace mgsv::atmosphere::fog

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_FOG_VOLUME_HPP_
