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

#include "../../engine/sky_state.hpp"
#include "../../engine/views.hpp"
#include "../../lighting/shadows/batch.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/submission.hpp"
#include "../../rendering/terrain.hpp"
#include "../clouds/runtime.hpp"
#include "../sky/environment.hpp"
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
// The cascade shadow maps end near the camera. Where the map has terrain, two
// more passes give the fog the ground's shadows across the whole map:
// fog_terrain_heights gathers the engine's height pages into one image and
// fog_terrain_shadow turns it into the height the light clears at each place.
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
// once. The ports of the lit particle shaders the game draws without sun
// shadows read a copy of the visibility image (particles.hpp).
namespace mgsv::atmosphere::fog {

// The viewport the engine set for the draw in progress on this thread. The
// draw and both callbacks run in sequence on the thread that records it.
inline thread_local std::optional<D3D11_VIEWPORT> engine_viewport;

inline void Destroy() {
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
  state.fog_scenes = {};
  state.shadow_scenes = {};
  state.volume.Reset();
  state.volume_output.Reset();
  state.estimate_output.Reset();
  state.estimate_input.Reset();
  state.visibility_outputs = {};
  state.visibility_inputs = {};
  state.particle_visibility.Reset();
  state.particle_visibility_input.Reset();
  state.particle_visibility_filled = false;
  state.terrain_heights_output.Reset();
  state.terrain_heights_input.Reset();
  state.terrain_shadow_output.Reset();
  state.terrain_shadow_input.Reset();
  state.light_bins_output.Reset();
  state.light_bins_input.Reset();
  state.local_estimate_output.Reset();
  state.local_estimate_input.Reset();
  state.local_light_outputs = {};
  state.local_light_inputs = {};
  state.spot_shadows_output.Reset();
  state.spot_shadows_input.Reset();
  state.spot_shadow_records.Reset();
  state.spot_shadow_records_input.Reset();
  state.spot_shadow_tiles = {};
  state.spot_shadow_scene = 0u;
  state.spot_shadow_count = 0u;
  state.noise.Reset();
  state.previous_scene.Reset();
  state.pass_constants.Reset();
  state.visibility_shader.Reset();
  state.history_shader.Reset();
  state.volume_shader.Reset();
  state.terrain_heights_shader.Reset();
  state.terrain_shadow_shader.Reset();
  state.light_bins_shader.Reset();
  state.local_lights_shader.Reset();
  state.spot_shadow_shader.Reset();
  state.linear_clamp.Reset();
  state.less_linear_clamp.Reset();
  state.linear_wrap.Reset();
  state.history = false;
  state.local_history = false;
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

  // Keep the main view's draw inputs for the passes that fill its volume.
  const auto owner = engine::views::GetScope().owner;
  if (!fog_material || !volumetric.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return true;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rain_cover;
  context->PSGetShaderResources(0u, 1u, &rain_cover);
  const std::unique_lock lock(state.mutex);
  if (rain_cover == nullptr || !rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, FOG_DRAW_RANGES, state.fog_constants)) return true;
  state.rain_cover = std::move(rain_cover);
  state.engine_volume = texture;
  state.fog_scenes.Add(owner.scene);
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
  if (shadow_map == nullptr || !rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, SUN_DRAW_RANGES, state.sun_constants)) return;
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
    D3D11_TEXTURE2D_DESC current = {};
    if (state.volume != nullptr) {
      state.volume->GetDesc(&current);
    }
    if (current.Width != description.Width || current.Height != description.Height) {
      D3D11_TEXTURE2D_DESC created = {
          .Width = description.Width,
          .Height = description.Height,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
      };
      state.volume.Reset();
      state.history = false;
      state.local_history = false;
      bool failed = FAILED(device->CreateTexture2D(&created, nullptr, &state.volume))
                    || FAILED(device->CreateUnorderedAccessView(state.volume.Get(), nullptr, state.volume_output.ReleaseAndGetAddressOf()));
      // The views keep their images.
      Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
      // 32-bit, so the thicknesses summed along a column keep the game's
      // transmittance to float rounding.
      created.Format = DXGI_FORMAT_R32G32_FLOAT;
      created.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
      failed = failed
               || FAILED(device->CreateTexture2D(&created, nullptr, image.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.estimate_output.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.estimate_input.ReleaseAndGetAddressOf()));
      // Half floats: the clouds' shadow lifts the sun's visibility above 1 in
      // their gaps (atmosphere/clouds). A blend that keeps 95% of the old
      // value still moves it unless the change is under about 1%.
      created.Format = DXGI_FORMAT_R16_FLOAT;
      for (size_t index = 0u; index < state.visibility_outputs.size() && !failed; ++index) {
        failed = FAILED(device->CreateTexture2D(&created, nullptr, image.ReleaseAndGetAddressOf()))
                 || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.visibility_outputs[index].ReleaseAndGetAddressOf()))
                 || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.visibility_inputs[index].ReleaseAndGetAddressOf()));
      }
      state.particle_visibility_filled = false;
      failed = failed
               || FAILED(device->CreateTexture2D(&created, nullptr, state.particle_visibility.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(state.particle_visibility.Get(), nullptr, state.particle_visibility_input.ReleaseAndGetAddressOf()));
      // The local lights' light, exposed as the scene is, so half floats.
      created.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      failed = failed
               || FAILED(device->CreateTexture2D(&created, nullptr, image.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.local_estimate_output.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.local_estimate_input.ReleaseAndGetAddressOf()));
      for (size_t index = 0u; index < state.local_light_outputs.size() && !failed; ++index) {
        failed = FAILED(device->CreateTexture2D(&created, nullptr, image.ReleaseAndGetAddressOf()))
                 || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.local_light_outputs[index].ReleaseAndGetAddressOf()))
                 || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.local_light_inputs[index].ReleaseAndGetAddressOf()));
      }
      // A row per bin of the volume's cells, an entry per kept light: the
      // light and the share of it the bin takes. The bins pass only writes it.
      created.Format = DXGI_FORMAT_R32G32_UINT;
      created.Width = BIN_LIGHTS;
      created.Height = (((description.Width / 32u) + BIN_CELLS - 1u) / BIN_CELLS) * (((description.Height / 4u) + BIN_CELLS - 1u) / BIN_CELLS) * (128u / BIN_SLICES);
      failed = failed
               || FAILED(device->CreateTexture2D(&created, nullptr, image.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.light_bins_output.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.light_bins_input.ReleaseAndGetAddressOf()));
      if (failed) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvFog: could not create the fog volume images; the game's fog stays.");
        }
        state.volume.Reset();
        return;
      }
    }
    if (const uint32_t revision = rendering::live_shaders::Revision(); state.volume_shader == nullptr || state.shader_revision != revision) {
      struct Source {
        const char* name;
        std::span<const uint8_t> embedded;
        Microsoft::WRL::ComPtr<ID3D11ComputeShader>* shader;
      };
      const std::array<Source, 8> sources = {{
          {.name = "fog_visibility", .embedded = __fog_visibility, .shader = &state.visibility_shader},
          {.name = "fog_history", .embedded = __fog_history, .shader = &state.history_shader},
          {.name = "fog_volume", .embedded = __fog_volume, .shader = &state.volume_shader},
          {.name = "fog_terrain_heights", .embedded = __fog_terrain_heights, .shader = &state.terrain_heights_shader},
          {.name = "fog_terrain_shadow", .embedded = __fog_terrain_shadow, .shader = &state.terrain_shadow_shader},
          {.name = "fog_light_bins", .embedded = __fog_light_bins, .shader = &state.light_bins_shader},
          {.name = "fog_local_lights", .embedded = __fog_local_lights, .shader = &state.local_lights_shader},
          {.name = "fog_spot_shadow", .embedded = __fog_spot_shadow, .shader = &state.spot_shadow_shader},
      }};
      std::array<Microsoft::WRL::ComPtr<ID3D11ComputeShader>, 8> created;
      bool failed = false;
      for (size_t index = 0u; index < sources.size() && !failed; ++index) {
        const auto code = rendering::live_shaders::Bytes(sources[index].name, sources[index].embedded);
        failed = FAILED(device->CreateComputeShader(code.data(), code.size(), nullptr, &created[index]));
      }
      if (failed) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvFog: could not create the fog shaders.");
        }
      } else {
        for (size_t index = 0u; index < sources.size(); ++index) {
          *sources[index].shader = std::move(created[index]);
        }
      }
      // Replacement shaders that fail keep the ones they would have replaced.
      state.shader_revision = revision;
    }
    if (state.linear_clamp == nullptr) {
      D3D11_SAMPLER_DESC sampler = {
          .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
          .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
          .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
          .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
          .ComparisonFunc = D3D11_COMPARISON_NEVER,
          .MaxLOD = D3D11_FLOAT32_MAX,
      };
      const D3D11_BUFFER_DESC previous_scene = {.ByteWidth = FOG_DRAW_RANGES[1].bytes, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_BUFFER_DESC pass_constants = {.ByteWidth = sizeof(PassConstants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      bool failed = FAILED(device->CreateSamplerState(&sampler, &state.linear_clamp))
                    || FAILED(device->CreateBuffer(&previous_scene, nullptr, state.previous_scene.ReleaseAndGetAddressOf()))
                    || FAILED(device->CreateBuffer(&pass_constants, nullptr, state.pass_constants.ReleaseAndGetAddressOf()));
      sampler.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
      sampler.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
      sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
      failed = failed || FAILED(device->CreateSamplerState(&sampler, state.linear_wrap.ReleaseAndGetAddressOf()));
      // The game compares its shadow maps the same way: a lookup returns the
      // share of the footprint whose stored depth is greater than the
      // reference, which is nearer the light.
      sampler.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
      sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler.ComparisonFunc = D3D11_COMPARISON_LESS;
      failed = failed || FAILED(device->CreateSamplerState(&sampler, state.less_linear_clamp.ReleaseAndGetAddressOf()));
      // Heights as the engine's atlas stores them, and the shadow's top in
      // the same measure beside the distance to the ground that casts it.
      D3D11_TEXTURE2D_DESC terrain = {
          .Width = TERRAIN_TEXELS,
          .Height = TERRAIN_TEXELS,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16_UNORM,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
      };
      Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
      failed = failed
               || FAILED(device->CreateTexture2D(&terrain, nullptr, image.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.terrain_heights_output.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.terrain_heights_input.ReleaseAndGetAddressOf()));
      terrain.Format = DXGI_FORMAT_R16G16_UNORM;
      failed = failed
               || FAILED(device->CreateTexture2D(&terrain, nullptr, image.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.terrain_shadow_output.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.terrain_shadow_input.ReleaseAndGetAddressOf()));
      // The spot shadow atlas: stored depths as the game's maps hold them,
      // which are small and close together far from the light, so half
      // floats. Then its records, zeroed, and each tile's index.
      D3D11_TEXTURE2D_DESC atlas = terrain;
      atlas.Width = SPOT_SHADOW_TILES * SPOT_SHADOW_TEXELS;
      atlas.Height = SPOT_SHADOW_TILES * SPOT_SHADOW_TEXELS;
      atlas.Format = DXGI_FORMAT_R16_FLOAT;
      failed = failed
               || FAILED(device->CreateTexture2D(&atlas, nullptr, image.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.spot_shadows_output.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.spot_shadows_input.ReleaseAndGetAddressOf()));
      const std::array<float, SPOT_SHADOWS * SPOT_SHADOW_RECORD_BYTES / 4u> no_records = {};
      const D3D11_BUFFER_DESC records = {.ByteWidth = sizeof(no_records), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      const D3D11_SUBRESOURCE_DATA records_data = {.pSysMem = no_records.data()};
      D3D11_SHADER_RESOURCE_VIEW_DESC records_view = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
      records_view.Buffer.NumElements = sizeof(no_records) / 16u;
      failed = failed
               || FAILED(device->CreateBuffer(&records, &records_data, state.spot_shadow_records.ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(state.spot_shadow_records.Get(), &records_view, state.spot_shadow_records_input.ReleaseAndGetAddressOf()));
      for (uint32_t tile = 0u; tile < SPOT_SHADOWS && !failed; ++tile) {
        const std::array<uint32_t, 4> index = {tile};
        const D3D11_BUFFER_DESC constants = {.ByteWidth = sizeof(index), .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
        const D3D11_SUBRESOURCE_DATA constants_data = {.pSysMem = index.data()};
        failed = FAILED(device->CreateBuffer(&constants, &constants_data, state.spot_shadow_tiles[tile].ReleaseAndGetAddressOf()));
      }

      // The noise for uneven fog: a volume that repeats in every direction,
      // with its smaller copies. Three layers of smooth random values on
      // lattices of 8, 16 and 32 points a side, the finer ones weaker, then
      // stretched about a mean of a half.
      // Kept if something else here fails and this block runs again.
      if (state.noise == nullptr) {
        std::vector<float> values(size_t{NOISE_TEXELS} * NOISE_TEXELS * NOISE_TEXELS);
        double sum = 0.;
        for (uint32_t z = 0u; z < NOISE_TEXELS; ++z) {
          for (uint32_t y = 0u; y < NOISE_TEXELS; ++y) {
            for (uint32_t x = 0u; x < NOISE_TEXELS; ++x) {
              float value = 0.f;
              float weight = 4.f / 7.f;
              for (uint32_t period = 8u; period <= 32u; period *= 2u) {
                const float scale = static_cast<float>(period) / static_cast<float>(NOISE_TEXELS);
                const std::array<float, 3> place = {static_cast<float>(x) * scale, static_cast<float>(y) * scale, static_cast<float>(z) * scale};
                const std::array<uint32_t, 3> corner = {static_cast<uint32_t>(place[0]), static_cast<uint32_t>(place[1]), static_cast<uint32_t>(place[2])};
                std::array<float, 3> blend = {};
                for (size_t axis = 0u; axis < blend.size(); ++axis) {
                  const float fraction = place[axis] - static_cast<float>(corner[axis]);
                  blend[axis] = fraction * fraction * (3.f - (2.f * fraction));
                }
                float layer = 0.f;
                for (uint32_t offset = 0u; offset < 8u; ++offset) {
                  // The lattice point's random value: a hash of its place,
                  // wrapped at the lattice's side so the volume repeats.
                  uint32_t hash = (((corner[0] + (offset & 1u)) % period) * 73856093u)
                                  ^ (((corner[1] + ((offset >> 1u) & 1u)) % period) * 19349663u)
                                  ^ (((corner[2] + (offset >> 2u)) % period) * 83492791u)
                                  ^ (period * 2654435761u);
                  hash ^= hash >> 15u;
                  hash *= 0x2C1B3C6Du;
                  hash ^= hash >> 12u;
                  hash *= 0x297A2D39u;
                  hash ^= hash >> 15u;
                  layer += (static_cast<float>(hash & 0xFFFFFFu) / 16777215.f)
                           * ((offset & 1u) != 0u ? blend[0] : 1.f - blend[0])
                           * (((offset >> 1u) & 1u) != 0u ? blend[1] : 1.f - blend[1])
                           * ((offset >> 2u) != 0u ? blend[2] : 1.f - blend[2]);
                }
                value += layer * weight;
                weight *= 0.5f;
              }
              values[(((size_t{z} * NOISE_TEXELS) + y) * NOISE_TEXELS) + x] = value;
              sum += value;
            }
          }
        }
        const auto mean = static_cast<float>(sum / static_cast<double>(values.size()));
        std::vector<std::vector<uint8_t>> levels;
        std::vector<D3D11_SUBRESOURCE_DATA> level_data;
        for (uint32_t side = NOISE_TEXELS; side != 0u; side /= 2u) {
          auto& level = levels.emplace_back(size_t{side} * side * side);
          for (size_t texel = 0u; texel < level.size(); ++texel) {
            level[texel] = static_cast<uint8_t>(std::lround(std::clamp(0.5f + ((values[texel] - mean) * 2.5f), 0.f, 1.f) * 255.f));
          }
          level_data.push_back({.pSysMem = level.data(), .SysMemPitch = side, .SysMemSlicePitch = side * side});
          // The next level's values: each the mean of eight of this level's.
          const uint32_t half = side / 2u;
          for (uint32_t z = 0u; z < half; ++z) {
            for (uint32_t y = 0u; y < half; ++y) {
              for (uint32_t x = 0u; x < half; ++x) {
                float total = 0.f;
                for (uint32_t offset = 0u; offset < 8u; ++offset) {
                  total += values[(((size_t{(2u * z) + (offset >> 2u)} * side) + (2u * y) + ((offset >> 1u) & 1u)) * side) + (2u * x) + (offset & 1u)];
                }
                values[(((size_t{z} * half) + y) * half) + x] = total / 8.f;
              }
            }
          }
        }
        const D3D11_TEXTURE3D_DESC noise = {
            .Width = NOISE_TEXELS,
            .Height = NOISE_TEXELS,
            .Depth = NOISE_TEXELS,
            .MipLevels = static_cast<UINT>(levels.size()),
            .Format = DXGI_FORMAT_R8_UNORM,
            .Usage = D3D11_USAGE_IMMUTABLE,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D11Texture3D> noise_volume;
        // Made whatever failed before it, so a later attempt finds it.
        const bool noise_failed = FAILED(device->CreateTexture3D(&noise, level_data.data(), &noise_volume))
                                  || FAILED(device->CreateShaderResourceView(noise_volume.Get(), nullptr, state.noise.ReleaseAndGetAddressOf()));
        failed = failed || noise_failed;
      }
      if (failed) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvFog: could not create the fog passes' samplers, buffers, noise or terrain and shadow images; the game's fog stays.");
        }
        state.linear_clamp.Reset();
      }
    }
    if (state.volume_shader == nullptr || state.linear_clamp == nullptr) return;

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
    const PassConstants constants = {
        .frame = state.frame,
        .flags = (shadow_maps ? FLAG_SHADOW_MAPS : 0u)
                 | (shadow_maps && state.cloud_shadow != nullptr ? FLAG_CLOUD_SHADOW : 0u)
                 | (state.history ? FLAG_HISTORY : 0u)
                 | (shadow_maps && state.world_shadow_mask != nullptr ? FLAG_WORLD_SHADOW_MASK : 0u)
                 | (terrain ? FLAG_TERRAIN : 0u)
                 | (terrain_map ? FLAG_TERRAIN_MAP : 0u)
                 | (lights != nullptr ? FLAG_LOCAL_LIGHTS : 0u)
                 | (state.history && state.local_history ? FLAG_LOCAL_HISTORY : 0u),
        .shadow_strength = state.controls.shadow_strength,
        .debug_view = state.controls.debug_view,
        .local_lights = state.controls.local_lights,
        .cells_x = description.Width / 32u,
        .cells_y = description.Height / 4u,
        .height_falloff = state.controls.height_falloff,
        // Wrapped where a float still counts hundredths of a second.
        .time = static_cast<float>(std::fmod(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), 131072.)),
        .unevenness = state.controls.unevenness,
        .fog_exposure = engine::sky_state::FogExposure(),
    };
    context->UpdateSubresource(state.pass_constants.Get(), 0u, nullptr, &constants, 0u, 0u);
    // The sky environment map takes its far fog from the same constants.
    {
      const std::unique_lock environment_lock(sky::environment.mutex);
      sky::environment.fog_constants = {state.fog_constants[2], state.fog_constants[3], terrain_map ? terrain_inputs.constants[1] : nullptr, state.pass_constants};
    }

    // 3. The passes. Registers follow fog_volume.hlsli and the shaders.
    const auto saved = rendering::d3d11_compute_state::Capture(immediate);
    const size_t result = state.frame & 1u;
    const std::array<ID3D11Buffer*, 11> buffers = {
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
    if (terrain) {
      run(state.terrain_heights_shader.Get(), {terrain_inputs.tiles.Get(), terrain_inputs.atlas.Get()}, {state.terrain_heights_output.Get()}, TERRAIN_TEXELS, TERRAIN_TEXELS);
      run(state.terrain_shadow_shader.Get(), {state.terrain_heights_input.Get()}, {state.terrain_shadow_output.Get()}, TERRAIN_TEXELS, TERRAIN_TEXELS);
    }
    run(state.visibility_shader.Get(),
        {state.shadow_map.Get(), state.cloud_shadow.Get(), clouds::GetShadowMap().Get(), nullptr, nullptr, state.world_shadow_mask.Get(), state.terrain_shadow_input.Get(), nullptr,
         nullptr, nullptr, nullptr, state.noise.Get()},
        {state.estimate_output.Get()}, description.Width, description.Height);
    if (lights != nullptr) {
      // One thread per bin: the bins along x and those along depth side by
      // side, by the bins along y.
      run(state.light_bins_shader.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, lights.Get(), nullptr, state.spot_shadow_records_input.Get()},
          {state.light_bins_output.Get()},
          (((description.Width / 32u) + BIN_CELLS - 1u) / BIN_CELLS) * (128u / BIN_SLICES), ((description.Height / 4u) + BIN_CELLS - 1u) / BIN_CELLS);
      run(state.local_lights_shader.Get(),
          {nullptr, nullptr, nullptr, state.estimate_input.Get(), state.rain_cover.Get(), nullptr, nullptr, lights.Get(), state.light_bins_input.Get(),
           state.spot_shadow_records_input.Get(), state.spot_shadows_input.Get()},
          {state.local_estimate_output.Get()}, description.Width, description.Height);
    }
    // A thread group per block of 8 x 8 cells and run of 8 slices: the
    // blocks of a slice side by side, the runs along x.
    run(state.history_shader.Get(),
        {nullptr, nullptr, state.visibility_inputs[1u - result].Get(), state.estimate_input.Get(), nullptr,
         lights != nullptr ? state.local_estimate_input.Get() : nullptr, lights != nullptr ? state.local_light_inputs[1u - result].Get() : nullptr},
        {nullptr, state.visibility_outputs[result].Get(), lights != nullptr ? state.local_light_outputs[result].Get() : nullptr},
        (((description.Width / 32u) + HISTORY_BLOCK_CELLS - 1u) / HISTORY_BLOCK_CELLS) * HISTORY_BLOCK_CELLS * (128u / HISTORY_SLICES),
        (((description.Height / 4u) + HISTORY_BLOCK_CELLS - 1u) / HISTORY_BLOCK_CELLS) * HISTORY_BLOCK_CELLS);
    // One thread per screen column: 32 x 4 tiles of them make the volume.
    run(state.volume_shader.Get(),
        {nullptr, nullptr, state.visibility_inputs[result].Get(), state.estimate_input.Get(), state.rain_cover.Get(), nullptr,
         lights != nullptr ? state.local_light_inputs[result].Get() : nullptr},
        {state.volume_output.Get()}, description.Width / 32u, description.Height / 4u);
    // The particle ports' copy of this frame's visibility.
    Microsoft::WRL::ComPtr<ID3D11Resource> visibility;
    state.visibility_inputs[result]->GetResource(&visibility);
    context->CopyResource(state.particle_visibility.Get(), visibility.Get());
    state.particle_visibility_filled = true;
    // A tile is good for the frame its light drew in: empty the records, so
    // a light that stops drawing leaves no shadow behind.
    const std::array<float, SPOT_SHADOWS * SPOT_SHADOW_RECORD_BYTES / 4u> no_records = {};
    context->UpdateSubresource(state.spot_shadow_records.Get(), 0u, nullptr, no_records.data(), 0u, 0u);

    context->CopySubresourceRegion(state.engine_volume.Get(), 0u, 0u, 0u, 0u, state.volume.Get(), 0u, nullptr);
    context->CopyResource(state.previous_scene.Get(), state.fog_constants[1].Get());
    rendering::d3d11_compute_state::Restore(immediate, saved);
    ++state.frame;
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
