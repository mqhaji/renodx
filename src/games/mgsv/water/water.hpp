// SPDX-License-Identifier: MIT
#ifndef MGSV_WATER_WATER_HPP_
#define MGSV_WATER_WATER_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../../utils/settings.hpp"
#include "../atmosphere/clouds/runtime.hpp"
#include "../engine/render_targets.hpp"
#include "../engine/river_scroll.hpp"
#include "../engine/sky_state.hpp"
#include "../engine/views.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../shared.h"
#include "../sky/runtime.hpp"
#include "surface_record.hpp"

// The game draws rivers, ponds, puddles and a helicopter's downwash on water
// with one shader family (water/river.hlsli). The ports match the game's
// shaders and replace them in the presented main view only. The Fourier ocean's
// ports (water/ocean.hlsli) replace the game's in every view.
namespace mgsv::water {

struct RiverShader {
  const char* name;
  // The port's hash, then its twin's.
  std::array<uint32_t, 2> hashes;
  std::span<const uint8_t> code;
  // On Enhanced, traces mirror rays and writes the surface record (river.hlsli).
  bool traces = false;
};

// The variants that read normal maps with x in alpha and y in green; the six
// that read plain normal maps never draw on PC.
inline constexpr auto RIVER_SHADERS = std::to_array<RiverShader>({
    {.name = "Prim_TppRiverModelShHnmRpl", .hashes = {0x66C42673u, 0xA9707908u}, .code = __0x66C42673, .traces = true},
    {.name = "Prim_TppPrimRiverModelShHnm", .hashes = {0xB2A25A29u, 0x58320B3Du}, .code = __0xB2A25A29, .traces = true},
    {.name = "Prim_TppPrimRiverTlHnmRpl", .hashes = {0x923A5659u, 0x29608C84u}, .code = __0x923A5659, .traces = true},
    {.name = "Prim_TppPrimRiverTlHnm", .hashes = {0x8BE28A89u, 0xE5F7F3CEu}, .code = __0x8BE28A89, .traces = true},
    {.name = "Prim_TppPrimRiverOlHnm", .hashes = {0x4B890532u, 0x4EB7421Fu}, .code = __0x4B890532},
    {.name = "Prim_TppPrimRiverDownwHnm", .hashes = {0x8BA31473u, 0x3172782Du}, .code = __0x8BA31473},
});

inline bool UsesRiverPort(reshade::api::command_list* /*cmd_list*/) {
  return engine::views::IsPresentedMainView(engine::views::GetScope().owner);
}

// CUSTOM_MGSV_ENHANCED_WATER on the host, set at each Present.
inline std::atomic<bool> enhanced = false;

// The pixel shader input slots of the river draws (river.hlsli): the game's
// cube, scene copy and scene depth, and from DEPTH_PYRAMID_SLOT on the inputs
// the mod adds on Enhanced, in AddedInput's order. The ocean draws take the
// sky environment map, its level texels and the clouds' shadow of them.
inline constexpr UINT CUBE_SLOT = 2u;
inline constexpr UINT SCENE_COPY_SLOT = 3u;
inline constexpr UINT SCENE_DEPTH_SLOT = 13u;
inline constexpr UINT DEPTH_PYRAMID_SLOT = 16u;
enum AddedInput : uint8_t {
  DEPTH_PYRAMID,
  SKY_ENVIRONMENT,
  SKY_LEVEL,
  CLOUD_SHADOW,
  CUBE_SKY,
  FLOW_STEPS,
  PANORAMA,
  ADDED_INPUTS,
};
// The surface record's place among a river draw's outputs: after the two the
// river shaders write (the draws bind one render target or two), as a pixel
// shader's unordered-access views come after its render targets.
inline constexpr UINT SURFACE_RECORD_SLOT = 2u;
// Levels above the scene depth; a cell of the last is 128 pixels wide.
inline constexpr UINT DEPTH_PYRAMID_LEVELS = 7u;
// Texels along a side of a cube's sky (river_cube_sky.cs_5_0.hlsl); its seven
// levels end at one texel (CUBE_SKY_LAST_LEVEL in river.hlsli).
inline constexpr UINT CUBE_SKY_TEXELS = 64u;
// Texels along a side of the panorama (panorama.hlsli): about 290 per radian.
inline constexpr UINT PANORAMA_TEXELS = 1024u;
// The river draws' pixel shader constant buffers that the panorama's update
// reads too (water_constants.hlsli): b0 to b5.
inline constexpr UINT PANORAMA_CONSTANT_BUFFERS = 6u;
// A cube's sky is kept with the cube's texture, so it lives as long.
inline constexpr GUID CUBE_SKY_GUID = {.Data1 = 0x7c2e9b14, .Data2 = 0x5a3d, .Data3 = 0x4e61, .Data4 = {0x8f, 0x07, 0xb2, 0x4c, 0x91, 0xd6, 0x3a, 0x58}};

using AddedInputs = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ADDED_INPUTS>;
using DepthPyramidInputs = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, DEPTH_PYRAMID_LEVELS>;
using DepthPyramidOutputs = std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, DEPTH_PYRAMID_LEVELS>;

// An image of the panorama: what is kept, which its update and the rivers
// read, and the update's output, copied over it in the same list. A list the
// game executes again so carries on from what the last execution kept.
struct PanoramaImage {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> kept;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> updated;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
};

struct State {
  std::shared_mutex mutex;
  // Water's depth pyramid: per cell, the nearest and the farthest raw depth.
  // Its mip 0 is half the scene depth's size. Empty when it could not be
  // created at that size.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
  DepthPyramidInputs level_inputs;
  DepthPyramidOutputs level_outputs;
  UINT depth_width = 0u;
  UINT depth_height = 0u;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
  uint32_t shader_revision = 0u;
  // Cubes the river draws found without their sky, for the next Present.
  std::vector<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> unmarked_cubes;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> cube_sky_shader;
  uint32_t cube_sky_shader_revision = 0u;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> point_clamp;
  bool cube_sky_failed = false;
  // The scroll steps the river draws look their offsets up in (FlowSteps).
  Microsoft::WRL::ComPtr<ID3D11Buffer> flow_steps;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> flow_steps_input;
  bool flow_steps_failed = false;
  // The panorama (panorama.hlsli), and one texel that holds the camera's
  // position at its last update.
  PanoramaImage panorama;
  PanoramaImage panorama_center;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> panorama_shader;
  uint32_t panorama_shader_revision = 0u;
  bool panorama_failed = false;
};
inline State state;

// The engine's latest scroll steps as the river draws read them (flow_steps in
// river.hlsli): the count of steps kept in the first of four floats, then
// each step's offsets and change, newest first.
struct FlowSteps {
  std::array<float, 4> count = {};
  std::array<engine::river_scroll::Step, engine::river_scroll::STEPS> steps = {};
};

// The pyramid a command list built, and for which view build. Each list builds
// its own, so a list the game executes again rebuilds it from that frame's depth.
// With it, the panorama the list updated and, while temporal reconstruction
// runs, the surface record and the scroll steps the list uploaded.
struct __declspec(uuid("3D6E2A57-9C41-4B8E-A0F2-5B7C1E94D863")) ListState {
  uint64_t scene = 0u;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> panorama_input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> record_output;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> flow_steps_input;
  // The ocean draws' added inputs and the view build they were found for.
  uint64_t ocean_scene = 0u;
  AddedInputs ocean_inputs;
};

// The views the water draw in progress on this thread had from
// DEPTH_PYRAMID_SLOT on.
inline thread_local std::optional<AddedInputs> displaced_inputs;
// Whether that draw bound the surface record.
inline thread_local bool record_bound = false;

// Recorded lists and each context's ListState hold the pyramid, the panorama
// and the surface record until recorded again.
inline void Destroy() {
  {
    const std::unique_lock lock(surface_record::state.mutex);
    surface_record::state.input.Reset();
    surface_record::state.output.Reset();
    surface_record::state.width = 0u;
    surface_record::state.height = 0u;
  }
  const std::unique_lock lock(state.mutex);
  state.pyramid_input.Reset();
  state.level_inputs = {};
  state.level_outputs = {};
  state.depth_width = 0u;
  state.depth_height = 0u;
  state.shader.Reset();
  state.unmarked_cubes.clear();
  state.cube_sky_shader.Reset();
  state.point_clamp.Reset();
  state.cube_sky_failed = false;
  state.flow_steps.Reset();
  state.flow_steps_input.Reset();
  state.flow_steps_failed = false;
  state.panorama = {};
  state.panorama_center = {};
  state.panorama_shader.Reset();
  state.panorama_failed = false;
}

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->create_private_data<ListState>();
  }
}

// A deferred context starts its next list.
inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* list_state = cmd_list->get_private_data<ListState>(); list_state != nullptr) {
    *list_state = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->destroy_private_data<ListState>();
  }
}

// Water on Enhanced needs the RenoDX tone mapper (CUSTOM_MGSV_ENHANCED_WATER):
// under the Vanilla tone mapper the scene copy holds the game's tone curve.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "WaterMode"; })) return;
  const auto is_enabled = [shader_injection] { return shader_injection->tone_map_type != 0.f; };
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Options"; }),
      {
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::TEXT,
              .label = "Water needs the RenoDX tone mapper. Set Tone Mapper to RenoDX to use these settings.",
              .section = "Water",
              .tint = 0xFF0000,
              .is_visible = [shader_injection] { return shader_injection->tone_map_type == 0.f; },
          },
          new renodx::utils::settings::Setting{
              .key = "WaterMode",
              .binding = &shader_injection->water_mode,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Water",
              .section = "Water",
              .tooltip = "Enhanced makes rivers, ponds and puddles look like water. Shallow water shows its bed, darker and bent by the surface, and deep water hides it. Water reflects what is on screen, the banks, trees, people and sky, more at a low angle and less when looking down into it; with Sky on Enhanced, it reflects the actual sky beyond the screen too. It also keeps what the screen has shown around you, so reflections carry on behind your character and past the screen's edge where you have looked before. Sunlight on water follows the clouds and weather, and in sunlit shallow water the ripples cast moving bright patches on the bed. Fog over water is as smooth as over land. With Sky on Enhanced, the sea takes its color from the sun, the moon and the sky, and mirrors the sky.",
              .labels = {"Vanilla", "Enhanced"},
              .is_enabled = is_enabled,
          },
          new renodx::utils::settings::Setting{
              .key = "WaterCaustics",
              .binding = &shader_injection->water_caustics,
              .default_value = 100.f,
              .label = "Caustics",
              .section = "Water (Advanced)",
              .tooltip = "How strongly ripples focus sunlight into moving bright patches on the bed of shallow water. 0% turns them off.",
              .max = 100.f,
              .format = "%.0f%%",
              .is_enabled = is_enabled,
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = [shader_injection] { return shader_injection->water_mode >= 0.5f; },
          },
          new renodx::utils::settings::Setting{
              .key = "WaterDebugView",
              .binding = &shader_injection->water_debug_view,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 0.f,
              .label = "Water Debug View",
              .section = "Water (Advanced)",
              .tooltip = "Reflections shows what rivers, ponds and puddles reflect: the scene where a ray met it, tinted yellow where the screen no longer shows it and what it showed earlier is used, green where a ray ran behind something and what shows beside it stands in, red where a ray ended behind something and the sky or the game's reflection stands in, blue where a ray missed and the sky stands in, and dark blue where the game's reflection stands in. Panorama shows only what the screen showed earlier, for every ray: red where nothing is known, blue for the sky. Caustics shows how much the ripples focus the sun's light on the bed, in shade too: mid gray is no change.",
              .labels = {"Off", "Reflections", "Panorama", "Caustics"},
              .is_enabled = is_enabled,
              .is_visible = [shader_injection] { return shader_injection->water_mode >= 0.5f; },
          },
      });
}

// The clouds' shadow and, once filled while the sky draws show the physical
// sky, the sky environment map with its level texels.
inline AddedInputs LightInputs() {
  AddedInputs inputs = {};
  inputs[CLOUD_SHADOW] = atmosphere::clouds::GetShadowMap();
  if (engine::sky_state::physical_sky_drawn.load(std::memory_order_acquire)) {
    const std::unique_lock lock(sky::environment.mutex);
    if (sky::environment.fills != 0u) {
      inputs[SKY_ENVIRONMENT] = sky::environment.input;
      inputs[SKY_LEVEL] = sky::environment.level_input;
    }
  }
  return inputs;
}

// Binds a water draw's added inputs and keeps the views they displace for
// OnWaterDrawn.
inline void BindAddedInputs(ID3D11DeviceContext* context, const AddedInputs& inputs) {
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> previous = {};
  context->PSGetShaderResources(DEPTH_PYRAMID_SLOT, ADDED_INPUTS, previous.data());
  auto& saved = displaced_inputs.emplace();
  for (size_t index = 0u; index < previous.size(); ++index) {
    saved[index].Attach(previous[index]);
  }
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> bound = {};
  std::ranges::transform(inputs, bound.begin(), [](const auto& view) { return view.Get(); });
  context->PSSetShaderResources(DEPTH_PYRAMID_SLOT, ADDED_INPUTS, bound.data());
}

// On Enhanced the ocean ports read the added inputs in every view, so each
// draw binds them: none outside the presented main view, which keeps the
// game's sea there (ocean.hlsli), and in it the light's, which a list's first
// ocean draw for a view build finds for the hundreds that follow.
inline bool OnOceanDraw(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire)) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* list_state = cmd_list->get_private_data<ListState>();
  const auto owner = engine::views::GetScope().owner;
  if (list_state == nullptr || !engine::views::IsPresentedMainView(owner)) {
    BindAddedInputs(context, {});
    return true;
  }
  if (list_state->ocean_scene != owner.scene) {
    list_state->ocean_scene = owner.scene;
    list_state->ocean_inputs = LightInputs();
  }
  BindAddedInputs(context, list_state->ocean_inputs);
  return true;
}

// Logs each hash's first draw: most variants have not been seen drawing, and
// which hash of a pair the game runs is not known in advance. On Enhanced in
// the presented main view, binds the inputs the mod adds. A cube the draws
// read without its sky waits for MarkCubeSkies. A list's first tracing draw
// for a view build records the pyramid's build from the scene depth the draw
// reads; without a pyramid the trace steps from pixel to pixel. It also
// records the panorama's update (panorama.cs_5_0.hlsl). While temporal
// reconstruction runs, that draw also uploads the engine's scroll steps, and
// every tracing draw writes the surface record.
inline void OnRiverDraw(reshade::api::command_list* cmd_list, size_t shader, size_t hash_index) {
  static std::array<std::array<std::atomic_flag, 2>, RIVER_SHADERS.size()> drawn = {};
  if (!drawn[shader][hash_index].test_and_set(std::memory_order_relaxed)) {
    reshade::log::message(reshade::log::level::info, std::format("MgsvWater: {} (0x{:08X}) drew for the first time.", RIVER_SHADERS[shader].name, RIVER_SHADERS[shader].hashes[hash_index]).c_str());
  }
  if (!enhanced.load(std::memory_order_acquire) || !UsesRiverPort(cmd_list)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const bool traces = RIVER_SHADERS[shader].traces;
  AddedInputs inputs = LightInputs();
  // The cube's sky goes with the map.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cube;
  if (traces && inputs[SKY_ENVIRONMENT] != nullptr) {
    context->PSGetShaderResources(CUBE_SLOT, 1u, &cube);
  }
  if (cube != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> cube_resource;
    cube->GetResource(&cube_resource);
    Microsoft::WRL::ComPtr<IUnknown> cube_sky;
    UINT bytes = sizeof(IUnknown*);
    if (SUCCEEDED(cube_resource->GetPrivateData(CUBE_SKY_GUID, &bytes, cube_sky.ReleaseAndGetAddressOf()))) {
      cube_sky.As(&inputs[CUBE_SKY]);
    } else {
      const std::unique_lock lock(state.mutex);
      // Setting Water to Vanilla since the check above has released the state.
      if (enhanced.load(std::memory_order_acquire) && !state.cube_sky_failed && std::ranges::find(state.unmarked_cubes, cube) == state.unmarked_cubes.end()) {
        state.unmarked_cubes.push_back(cube);
      }
    }
  }
  BindAddedInputs(context, inputs);

  if (!traces) return;
  auto* list_state = cmd_list->get_private_data<ListState>();
  if (list_state == nullptr) return;
  const uint64_t scene = engine::views::GetScope().owner.scene;
  const bool first_draw = list_state->scene != scene;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy;
  D3D11_TEXTURE2D_DESC depth_description = {};
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  if (first_draw) {
    context->PSGetShaderResources(SCENE_DEPTH_SLOT, 1u, &scene_depth);
    if (scene_depth == nullptr) return;
    context->PSGetShaderResources(SCENE_COPY_SLOT, 1u, &scene_copy);
    list_state->scene = scene;
    list_state->pyramid_input.Reset();
    list_state->panorama_input.Reset();
    list_state->record_output.Reset();
    list_state->flow_steps_input.Reset();
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    scene_depth->GetResource(&depth_resource);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    if (FAILED(depth_resource.As(&depth_texture))) return;
    depth_texture->GetDesc(&depth_description);
    context->GetDevice(&device);
  }
  if (first_draw && reconstruction::state::IsEnabled()) {
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> record_output;
    bool record_created = false;
    {
      const std::unique_lock lock(surface_record::state.mutex);
      // Setting Water to Vanilla since the check above has released the record.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (surface_record::state.width != depth_description.Width || surface_record::state.height != depth_description.Height) {
        surface_record::state.width = depth_description.Width;
        surface_record::state.height = depth_description.Height;
        surface_record::state.input.Reset();
        surface_record::state.output.Reset();
        const D3D11_TEXTURE2D_DESC record_description = {
            .Width = depth_description.Width,
            .Height = depth_description.Height,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D11Texture2D> record;
        record_created = SUCCEEDED(device->CreateTexture2D(&record_description, nullptr, &record))
                         && SUCCEEDED(device->CreateShaderResourceView(record.Get(), nullptr, &surface_record::state.input))
                         && SUCCEEDED(device->CreateUnorderedAccessView(record.Get(), nullptr, &surface_record::state.output));
        if (!record_created) {
          surface_record::state.input.Reset();
          surface_record::state.output.Reset();
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the surface record; flowing water keeps motion vectors that say it is still.");
        }
      }
      record_output = surface_record::state.output;
    }
    // A new texture's contents are undefined, and Present clears only from the
    // next frame on.
    if (record_created) {
      const std::array<float, 4> no_water = {};
      context->ClearUnorderedAccessViewFloat(record_output.Get(), no_water.data());
    }
    Microsoft::WRL::ComPtr<ID3D11Buffer> flow_steps;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> flow_steps_input;
    {
      const std::unique_lock lock(state.mutex);
      // Setting Water to Vanilla since the check above has released the state.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (state.flow_steps == nullptr && !state.flow_steps_failed) {
        const D3D11_BUFFER_DESC steps_description = {.ByteWidth = sizeof(FlowSteps), .Usage = D3D11_USAGE_DYNAMIC, .BindFlags = D3D11_BIND_SHADER_RESOURCE, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
        D3D11_SHADER_RESOURCE_VIEW_DESC steps_view = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
        steps_view.Buffer.NumElements = sizeof(FlowSteps) / (4u * sizeof(float));
        if (FAILED(device->CreateBuffer(&steps_description, nullptr, &state.flow_steps))
            || FAILED(device->CreateShaderResourceView(state.flow_steps.Get(), &steps_view, &state.flow_steps_input))) {
          state.flow_steps.Reset();
          state.flow_steps_input.Reset();
          state.flow_steps_failed = true;
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the scroll steps; flowing water keeps motion vectors that say it is still.");
        }
      }
      flow_steps = state.flow_steps;
      flow_steps_input = state.flow_steps_input;
    }
    // The draws' offsets are this frame's, which the engine has updated by now.
    // A deferred context may map a dynamic buffer only to discard or append.
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (record_output != nullptr && flow_steps != nullptr && SUCCEEDED(context->Map(flow_steps.Get(), 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      FlowSteps uploaded;
      {
        const std::shared_lock lock(engine::river_scroll::history.mutex);
        uploaded.count = {static_cast<float>(std::min<uint64_t>(engine::river_scroll::history.updates, uploaded.steps.size()))};
        for (size_t index = 0u; index < uploaded.steps.size(); ++index) {
          uploaded.steps[index] = engine::river_scroll::history.steps[(engine::river_scroll::history.next + uploaded.steps.size() - 1u - index) % uploaded.steps.size()];
        }
      }
      std::memcpy(mapped.pData, &uploaded, sizeof(uploaded));
      context->Unmap(flow_steps.Get(), 0u);
      list_state->record_output = std::move(record_output);
      list_state->flow_steps_input = std::move(flow_steps_input);
    }
  }
  if (list_state->record_output != nullptr) {
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
    context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), nullptr);
    const bool slot_free = std::ranges::all_of(targets.begin() + SURFACE_RECORD_SLOT, targets.end(), [](const auto* target) { return target == nullptr; });
    for (auto* target : targets) {
      if (target != nullptr) {
        target->Release();
      }
    }
    if (slot_free) {
      context->PSSetShaderResources(DEPTH_PYRAMID_SLOT + FLOW_STEPS, 1u, list_state->flow_steps_input.GetAddressOf());
      context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, list_state->record_output.GetAddressOf(), nullptr);
      record_bound = true;
    }
  }
  if (first_draw) {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
    DepthPyramidInputs level_inputs;
    DepthPyramidOutputs level_outputs;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> pyramid_shader;
    PanoramaImage panorama;
    PanoramaImage panorama_center;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> panorama_shader;
    {
      const std::unique_lock lock(state.mutex);
      // Setting Water to Vanilla since the check above has released the state.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (state.depth_width != depth_description.Width || state.depth_height != depth_description.Height) {
        // Kept on failure too, so the next attempt waits for another size.
        state.depth_width = depth_description.Width;
        state.depth_height = depth_description.Height;
        state.pyramid_input.Reset();
        state.level_inputs = {};
        state.level_outputs = {};
        const D3D11_TEXTURE2D_DESC pyramid_description = {
            .Width = std::max(depth_description.Width >> 1u, 1u),
            .Height = std::max(depth_description.Height >> 1u, 1u),
            .MipLevels = std::clamp(static_cast<UINT>(std::bit_width(std::max(depth_description.Width >> 1u, depth_description.Height >> 1u))), 1u, DEPTH_PYRAMID_LEVELS),
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R32G32_FLOAT,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D11Texture2D> pyramid;
        bool failed = FAILED(device->CreateTexture2D(&pyramid_description, nullptr, &pyramid))
                      || FAILED(device->CreateShaderResourceView(pyramid.Get(), nullptr, &state.pyramid_input));
        for (UINT level = 0u; level < pyramid_description.MipLevels && !failed; ++level) {
          const D3D11_SHADER_RESOURCE_VIEW_DESC level_input = {.Format = pyramid_description.Format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = level, .MipLevels = 1u}};
          const D3D11_UNORDERED_ACCESS_VIEW_DESC level_output = {.Format = pyramid_description.Format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D, .Texture2D = {.MipSlice = level}};
          failed = FAILED(device->CreateShaderResourceView(pyramid.Get(), &level_input, &state.level_inputs[level]))
                   || FAILED(device->CreateUnorderedAccessView(pyramid.Get(), &level_output, &state.level_outputs[level]));
        }
        if (failed) {
          state.pyramid_input.Reset();
          state.level_inputs = {};
          state.level_outputs = {};
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the depth pyramid; water traces from pixel to pixel.");
        }
      }
      if (const uint32_t revision = rendering::live_shaders::Revision(); state.shader == nullptr || state.shader_revision != revision) {
        const auto code = rendering::live_shaders::Bytes("river_depth_mips", __river_depth_mips);
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> created;
        // A replacement that fails keeps the shader it would have replaced.
        if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &created))) {
          state.shader = std::move(created);
        } else {
          static std::atomic_flag reported = {};
          if (!reported.test_and_set()) {
            reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the depth pyramid shader.");
          }
        }
        state.shader_revision = revision;
      }
      pyramid_input = state.pyramid_input;
      level_inputs = state.level_inputs;
      level_outputs = state.level_outputs;
      pyramid_shader = state.shader;
      if (state.panorama.input == nullptr && !state.panorama_failed) {
        // Zeros: nothing seen yet, and no position.
        const std::vector<uint8_t> zeros(static_cast<size_t>(PANORAMA_TEXELS) * PANORAMA_TEXELS * 16u);
        const D3D11_SUBRESOURCE_DATA nothing_seen = {.pSysMem = zeros.data(), .SysMemPitch = PANORAMA_TEXELS * 16u};
        for (auto* image : {&state.panorama, &state.panorama_center}) {
          const UINT texels = image == &state.panorama ? PANORAMA_TEXELS : 1u;
          // Full floats: half floats hold neither a position in the game's
          // world nor a far distance finely enough to follow a slow camera.
          const D3D11_TEXTURE2D_DESC description = {
              .Width = texels,
              .Height = texels,
              .MipLevels = 1u,
              .ArraySize = 1u,
              .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
          };
          state.panorama_failed = state.panorama_failed
                                  || FAILED(device->CreateTexture2D(&description, &nothing_seen, &image->kept))
                                  || FAILED(device->CreateShaderResourceView(image->kept.Get(), nullptr, &image->input))
                                  || FAILED(device->CreateTexture2D(&description, &nothing_seen, &image->updated))
                                  || FAILED(device->CreateUnorderedAccessView(image->updated.Get(), nullptr, &image->output));
        }
        if (state.panorama_failed) {
          state.panorama = {};
          state.panorama_center = {};
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the panorama; water reflects only what is on screen.");
        }
      }
      if (const uint32_t revision = rendering::live_shaders::Revision(); state.panorama_shader == nullptr || state.panorama_shader_revision != revision) {
        const auto code = rendering::live_shaders::Bytes("panorama", __panorama);
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> created;
        // A replacement that fails keeps the shader it would have replaced.
        if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &created))) {
          state.panorama_shader = std::move(created);
        } else {
          static std::atomic_flag reported = {};
          if (!reported.test_and_set()) {
            reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the panorama shader.");
          }
        }
        state.panorama_shader_revision = revision;
      }
      if (scene_copy != nullptr && state.panorama.input != nullptr && state.panorama_shader != nullptr) {
        panorama = state.panorama;
        panorama_center = state.panorama_center;
        panorama_shader = state.panorama_shader;
      }
    }
    const auto compute_state = rendering::d3d11_compute_state::Capture(cmd_list);
    if (pyramid_input != nullptr && pyramid_shader != nullptr) {
      ID3D11UnorderedAccessView* const no_output = nullptr;
      context->CSSetShader(pyramid_shader.Get(), nullptr, 0u);
      for (UINT level = 0u; level < level_outputs.size() && level_outputs[level] != nullptr; ++level) {
        // The first level reads the scene depth, the others the level below.
        const std::array<ID3D11ShaderResourceView*, 2> level_sources = {(level == 0u ? scene_depth.Get() : nullptr), (level == 0u ? nullptr : level_inputs[level - 1u].Get())};
        context->CSSetShaderResources(0u, static_cast<UINT>(level_sources.size()), level_sources.data());
        context->CSSetUnorderedAccessViews(0u, 1u, level_outputs[level].GetAddressOf(), nullptr);
        const UINT width = std::max(depth_description.Width >> (level + 1u), 1u);
        const UINT height = std::max(depth_description.Height >> (level + 1u), 1u);
        context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
      }
      list_state->pyramid_input = std::move(pyramid_input);
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
    if (panorama_shader != nullptr && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
      const std::array<ID3D11UnorderedAccessView*, 2> outputs = {panorama.output.Get(), panorama_center.output.Get()};
      // The draw's constants, each from where its bound range starts.
      std::array<ID3D11Buffer*, PANORAMA_CONSTANT_BUFFERS> constants = {};
      std::array<UINT, PANORAMA_CONSTANT_BUFFERS> first_constants = {};
      std::array<UINT, PANORAMA_CONSTANT_BUFFERS> constant_counts = {};
      ranged->PSGetConstantBuffers1(0u, PANORAMA_CONSTANT_BUFFERS, constants.data(), first_constants.data(), constant_counts.data());
      ranged->CSSetConstantBuffers1(0u, PANORAMA_CONSTANT_BUFFERS, constants.data(), first_constants.data(), constant_counts.data());
      for (auto* buffer : constants) {
        if (buffer != nullptr) {
          buffer->Release();
        }
      }
      // The engine draws its object motion image while temporal reconstruction is on (engine/motion_vectors.hpp).
      const auto object_motion = reconstruction::state::IsEnabled()
                                     ? engine::render_targets::ReadFrameImages()[static_cast<size_t>(engine::render_targets::FrameTarget::OBJECT_VELOCITY)].shader_view
                                     : Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>();
      const std::array<ID3D11ShaderResourceView*, 5> sources = {scene_copy.Get(), scene_depth.Get(), panorama.input.Get(), panorama_center.input.Get(), object_motion.Get()};
      context->CSSetShader(panorama_shader.Get(), nullptr, 0u);
      context->CSSetShaderResources(0u, static_cast<UINT>(sources.size()), sources.data());
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      context->Dispatch(PANORAMA_TEXELS / 8u, PANORAMA_TEXELS / 8u, 1u);
      context->CopyResource(panorama.kept.Get(), panorama.updated.Get());
      context->CopyResource(panorama_center.kept.Get(), panorama_center.updated.Get());
      list_state->panorama_input = std::move(panorama.input);
    }
    rendering::d3d11_compute_state::Restore(cmd_list, compute_state);
  }
  context->PSSetShaderResources(DEPTH_PYRAMID_SLOT, 1u, list_state->pyramid_input.GetAddressOf());
  context->PSSetShaderResources(DEPTH_PYRAMID_SLOT + PANORAMA, 1u, list_state->panorama_input.GetAddressOf());
}

inline void OnWaterDrawn(reshade::api::command_list* cmd_list) {
  if (!displaced_inputs.has_value()) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> previous = {};
  std::ranges::transform(*displaced_inputs, previous.begin(), [](const auto& view) { return view.Get(); });
  context->PSSetShaderResources(DEPTH_PYRAMID_SLOT, ADDED_INPUTS, previous.data());
  displaced_inputs.reset();
  if (record_bound) {
    ID3D11UnorderedAccessView* const no_output = nullptr;
    context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, &no_output, nullptr);
    record_bound = false;
  }
}

// Marks where each cube the river draws found unmarked shows sky
// (river_cube_sky.cs_5_0.hlsl), once per cube, in the immediate context at
// Present: a list the game executes again would mark it again.
inline void MarkCubeSkies(reshade::api::command_list* cmd_list) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  std::vector<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> cubes;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> point_clamp;
  {
    const std::unique_lock lock(state.mutex);
    if (state.unmarked_cubes.empty()) return;
    cubes.swap(state.unmarked_cubes);
    context->GetDevice(&device);
    if (const uint32_t revision = rendering::live_shaders::Revision(); state.cube_sky_shader == nullptr || state.cube_sky_shader_revision != revision) {
      const auto code = rendering::live_shaders::Bytes("river_cube_sky", __river_cube_sky);
      Microsoft::WRL::ComPtr<ID3D11ComputeShader> created;
      // A replacement that fails keeps the shader it would have replaced.
      if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &created))) {
        state.cube_sky_shader = std::move(created);
      } else {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the cube sky shader.");
        }
      }
      state.cube_sky_shader_revision = revision;
    }
    // The draws queue the cubes again.
    if (state.cube_sky_shader == nullptr) return;
    if (state.point_clamp == nullptr) {
      const D3D11_SAMPLER_DESC sampler = {
          .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
          .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
          .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
          .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
          .ComparisonFunc = D3D11_COMPARISON_NEVER,
          .MaxLOD = D3D11_FLOAT32_MAX,
      };
      if (FAILED(device->CreateSamplerState(&sampler, &state.point_clamp))) {
        state.cube_sky_failed = true;
        reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the cube sky sampler; rivers keep the game's cube where rays miss.");
        return;
      }
    }
    shader = state.cube_sky_shader;
    point_clamp = state.point_clamp;
  }
  const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
  context->CSSetShader(shader.Get(), nullptr, 0u);
  context->CSSetSamplers(0u, 1u, point_clamp.GetAddressOf());
  for (const auto& cube : cubes) {
    Microsoft::WRL::ComPtr<ID3D11Resource> cube_resource;
    cube->GetResource(&cube_resource);
    // A draw recorded before the cube's mark queued it again.
    Microsoft::WRL::ComPtr<IUnknown> marked;
    UINT bytes = sizeof(IUnknown*);
    if (SUCCEEDED(cube_resource->GetPrivateData(CUBE_SKY_GUID, &bytes, marked.GetAddressOf()))) continue;
    const D3D11_TEXTURE2D_DESC description = {
        .Width = CUBE_SKY_TEXELS,
        .Height = CUBE_SKY_TEXELS,
        .MipLevels = 0u,
        .ArraySize = 6u,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET,
        .MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS,
    };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC first_level = {.Format = description.Format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY, .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = 6u}};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> sky;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sky_input;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> sky_output;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &sky))
        || FAILED(device->CreateShaderResourceView(sky.Get(), nullptr, &sky_input))
        || FAILED(device->CreateUnorderedAccessView(sky.Get(), &first_level, &sky_output))) {
      const std::unique_lock lock(state.mutex);
      state.cube_sky_failed = true;
      reshade::log::message(reshade::log::level::error, "MgsvWater: could not create a cube's sky; rivers keep the game's cube where rays miss.");
      break;
    }
    context->CSSetShaderResources(0u, 1u, cube.GetAddressOf());
    context->CSSetUnorderedAccessViews(0u, 1u, sky_output.GetAddressOf(), nullptr);
    context->Dispatch(CUBE_SKY_TEXELS / 8u, CUBE_SKY_TEXELS / 8u, 6u);
    ID3D11UnorderedAccessView* const no_output = nullptr;
    context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
    context->GenerateMips(sky_input.Get());
    cube_resource->SetPrivateDataInterface(CUBE_SKY_GUID, sky_input.Get());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cube_texture;
    D3D11_TEXTURE2D_DESC cube_texture_description = {};
    if (SUCCEEDED(cube_resource.As(&cube_texture))) {
      cube_texture->GetDesc(&cube_texture_description);
    }
    reshade::log::message(reshade::log::level::info, std::format("MgsvWater: marked where a {0}x{0} river cube shows sky.", cube_texture_description.Width).c_str());
  }
  rendering::d3d11_compute_state::Restore(cmd_list, saved);
}

}  // namespace mgsv::water

#endif  // MGSV_WATER_WATER_HPP_
