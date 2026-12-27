// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_RIVER_HPP_
#define RENODX_GAMES_MGSV_WATER_RIVER_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <utility>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../engine/river_scroll.hpp"
#include "../engine/views.hpp"
#include "../lighting/shadows/terrain_shadows.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../rendering/surface_record.hpp"
#include "panorama.hpp"
#include "state.hpp"

// The game draws rivers, ponds, puddles and a helicopter's downwash on water
// with one shader family (river.hlsli). The ports match the game's shaders and
// replace them in the presented main view only.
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

// The river draws' pixel shader input slots for the game's normal map, cube
// and scene copy.
inline constexpr UINT NORMAL_MAP_SLOT = 1u;
inline constexpr UINT CUBE_SLOT = 2u;
inline constexpr UINT SCENE_COPY_SLOT = 3u;
// Texels along a side of a cube's sky (river_cube_sky.cs_5_0.hlsl); its seven
// levels end at one texel (CUBE_SKY_LAST_LEVEL in river.hlsli).
inline constexpr UINT CUBE_SKY_TEXELS = 64u;
// Where the game's fog draw binds the rain cover map, and its material, whose
// fifth constant is the map's place (atmosphere/rain_cover.hlsli).
inline constexpr UINT FOG_RAIN_COVER_SLOT = 0u;
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 1> FOG_MATERIAL_RANGE = {{{.slot = 4u, .bytes = 80u}}};
inline constexpr UINT FOG_RAIN_COVER_PLACE = 64u;
inline constexpr std::array<GUID, TEXTURE_MAPS> TEXTURE_MAP_GUIDS = {
    GUID{.Data1 = 0x7c2e9b14, .Data2 = 0x5a3d, .Data3 = 0x4e61, .Data4 = {0x8f, 0x07, 0xb2, 0x4c, 0x91, 0xd6, 0x3a, 0x58}},
    GUID{.Data1 = 0x2f61d0a8, .Data2 = 0x93c7, .Data3 = 0x4b1f, .Data4 = {0xa5, 0x3e, 0x6d, 0x08, 0xf4, 0x7b, 0x21, 0xc9}},
};

// river_frame in river.hlsli: what a frame brings to the river draws. The rain
// cover's place is copied in on the GPU, from the frame's fog draw. The
// engine's latest scroll steps are counted only while the surface record is
// kept, newest first.
struct RiverFrame {
  float step_count = 0.f;
  float rain_strength = 0.f;
  float seconds = 0.f;
  float padding = 0.f;
  std::array<float, 4> rain_cover_place = {};
  std::array<engine::river_scroll::Step, engine::river_scroll::STEPS> steps = {};
};

// Keeps the rain cover map and its place from the presented main view's fog
// draw. The game draws the map while it rains, from the camera of each frame,
// and the fog early in the frame, before any water.
inline void OnFogDraw(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rain_cover;
  context->PSGetShaderResources(FOG_RAIN_COVER_SLOT, 1u, &rain_cover);
  const std::unique_lock lock(state.mutex);
  // Setting Water to Vanilla since the check above has released the state.
  if (!enhanced.load(std::memory_order_acquire) || rain_cover == nullptr) return;
  if (!rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, FOG_MATERIAL_RANGE, state.rain_cover_material)) return;
  state.rain_cover_input = std::move(rain_cover);
}

// Logs each hash's first draw: most variants have not been seen drawing, and
// which hash of a pair the game runs is not known in advance. On Enhanced in
// the presented main view, binds the inputs the mod adds; what a list's first
// tracing draw makes for the others is in ListState.
inline void OnRiverDraw(reshade::api::command_list* cmd_list, size_t shader, size_t hash_index) {
  static std::array<std::array<std::atomic_flag, 2>, RIVER_SHADERS.size()> drawn = {};
  if (!drawn[shader][hash_index].test_and_set(std::memory_order_relaxed)) {
    reshade::log::message(reshade::log::level::info, std::format("MgsvWater: {} (0x{:08X}) drew for the first time.", RIVER_SHADERS[shader].name, RIVER_SHADERS[shader].hashes[hash_index]).c_str());
  }
  if (!enhanced.load(std::memory_order_acquire) || !UsesRiverPort(cmd_list)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const bool traces = RIVER_SHADERS[shader].traces;
  AddedInputs inputs = LightInputs();
  if (lighting::shadows::terrain::enabled.load(std::memory_order_acquire)) {
    const std::shared_lock lock(lighting::shadows::terrain::state.mutex);
    inputs[TERRAIN_SHADOW_NEAR] = lighting::shadows::terrain::state.level_inputs[1];
    inputs[TERRAIN_SHADOW_FAR] = lighting::shadows::terrain::state.level_inputs[0];
    inputs[TERRAIN_SHADOW_RECORD] = lighting::shadows::terrain::state.record_input;
  }
  {
    const std::shared_lock lock(state.mutex);
    inputs[RAIN_COVER] = state.rain_cover_input;
  }
  for (size_t map = 0u; map < TEXTURE_MAPS && traces; ++map) {
    // A cube's sky goes with the sky environment map.
    if (map == CUBE_SKY_MAP && inputs[SKY_ENVIRONMENT] == nullptr) continue;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source;
    context->PSGetShaderResources(map == CUBE_SKY_MAP ? CUBE_SLOT : NORMAL_MAP_SLOT, 1u, &source);
    if (source == nullptr) continue;
    Microsoft::WRL::ComPtr<ID3D11Resource> texture;
    source->GetResource(&texture);
    Microsoft::WRL::ComPtr<IUnknown> made;
    UINT bytes = sizeof(IUnknown*);
    if (SUCCEEDED(texture->GetPrivateData(TEXTURE_MAP_GUIDS[map], &bytes, made.ReleaseAndGetAddressOf()))) {
      made.As(&inputs[map == CUBE_SKY_MAP ? CUBE_SKY : RIPPLE_LOSS]);
    } else {
      const std::unique_lock lock(state.mutex);
      auto& unmapped = state.unmapped[map];
      // Setting Water to Vanilla since the check above has released the state.
      if (enhanced.load(std::memory_order_acquire) && !state.maps_failed[map] && std::ranges::find(unmapped, source) == unmapped.end()) {
        unmapped.push_back(source);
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
    list_state->river_frame_input.Reset();
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    scene_depth->GetResource(&depth_resource);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    if (FAILED(depth_resource.As(&depth_texture))) return;
    depth_texture->GetDesc(&depth_description);
    context->GetDevice(&device);
  }
  if (first_draw && reconstruction::state::IsEnabled()) {
    bool record_created = false;
    {
      const std::unique_lock lock(rendering::surface_record::state.mutex);
      // Setting Water to Vanilla since the check above has released the record.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (rendering::surface_record::state.width != depth_description.Width || rendering::surface_record::state.height != depth_description.Height) {
        rendering::surface_record::state.width = depth_description.Width;
        rendering::surface_record::state.height = depth_description.Height;
        rendering::surface_record::state.input.Reset();
        rendering::surface_record::state.output.Reset();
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
                         && SUCCEEDED(device->CreateShaderResourceView(record.Get(), nullptr, &rendering::surface_record::state.input))
                         && SUCCEEDED(device->CreateUnorderedAccessView(record.Get(), nullptr, &rendering::surface_record::state.output));
        if (!record_created) {
          rendering::surface_record::state.input.Reset();
          rendering::surface_record::state.output.Reset();
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the surface record; flowing water keeps motion vectors that say it is still.");
        }
      }
      list_state->record_output = rendering::surface_record::state.output;
    }
    // A new texture's contents are undefined, and Present clears only from the
    // next frame on.
    if (record_created) {
      const std::array<float, 4> no_water = {};
      context->ClearUnorderedAccessViewFloat(list_state->record_output.Get(), no_water.data());
    }
  }
  if (first_draw) {
    Microsoft::WRL::ComPtr<ID3D11Buffer> river_frame;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> river_frame_input;
    Microsoft::WRL::ComPtr<ID3D11Buffer> rain_cover_material;
    {
      const std::unique_lock lock(state.mutex);
      // Setting Water to Vanilla since the check above has released the state.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (state.river_frame == nullptr && !state.river_frame_failed) {
        const D3D11_BUFFER_DESC frame_description = {.ByteWidth = sizeof(RiverFrame), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        D3D11_SHADER_RESOURCE_VIEW_DESC frame_view = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
        frame_view.Buffer.NumElements = sizeof(RiverFrame) / (4u * sizeof(float));
        if (FAILED(device->CreateBuffer(&frame_description, nullptr, &state.river_frame))
            || FAILED(device->CreateShaderResourceView(state.river_frame.Get(), &frame_view, &state.river_frame_input))) {
          state.river_frame.Reset();
          state.river_frame_input.Reset();
          state.river_frame_failed = true;
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the river frame; flowing water keeps motion vectors that say it is still, and rain leaves no rings.");
        }
      }
      river_frame = state.river_frame;
      river_frame_input = state.river_frame_input;
      rain_cover_material = state.rain_cover_material[0];
    }
    // The draws' offsets are this frame's, which the engine has updated by now.
    if (river_frame != nullptr) {
      RiverFrame uploaded;
      {
        const auto& history = engine::river_scroll::history;
        const std::shared_lock lock(engine::river_scroll::history.mutex);
        // Without the cover, rain would fall under roofs.
        uploaded.rain_strength = rain_cover_material != nullptr ? history.rain_strength : 0.f;
        uploaded.seconds = history.seconds;
        if (list_state->record_output != nullptr) {
          uploaded.step_count = static_cast<float>(std::min<uint64_t>(history.updates, uploaded.steps.size()));
        }
        for (size_t index = 0u; index < uploaded.steps.size(); ++index) {
          uploaded.steps[index] = history.steps[(history.next + uploaded.steps.size() - 1u - index) % uploaded.steps.size()];
        }
      }
      context->UpdateSubresource(river_frame.Get(), 0u, nullptr, &uploaded, 0u, 0u);
      if (rain_cover_material != nullptr) {
        const D3D11_BOX place = {.left = FOG_RAIN_COVER_PLACE, .top = 0u, .front = 0u, .right = FOG_RAIN_COVER_PLACE + sizeof(RiverFrame::rain_cover_place), .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(river_frame.Get(), 0u, offsetof(RiverFrame, rain_cover_place), 0u, 0u, rain_cover_material.Get(), 0u, &place);
      }
      list_state->river_frame_input = std::move(river_frame_input);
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
      context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, list_state->record_output.GetAddressOf(), nullptr);
      record_bound = true;
    }
  }
  if (first_draw) {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
    DepthPyramidInputs level_inputs;
    DepthPyramidOutputs level_outputs;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> pyramid_shader;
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
      rendering::live_shaders::Update(device.Get(), "river_depth_mips", __river_depth_mips, &state.pyramid_shader);
      pyramid_input = state.pyramid_input;
      level_inputs = state.level_inputs;
      level_outputs = state.level_outputs;
      pyramid_shader = state.pyramid_shader.shader;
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
    if (scene_copy != nullptr) {
      list_state->panorama_input = UpdatePanorama(context, scene_depth.Get(), scene_copy.Get(), nullptr);
    }
    rendering::d3d11_compute_state::Restore(cmd_list, compute_state);
  }
  context->PSSetShaderResources(ADDED_INPUT_SLOT + DEPTH_PYRAMID, 1u, list_state->pyramid_input.GetAddressOf());
  context->PSSetShaderResources(ADDED_INPUT_SLOT + PANORAMA, 1u, list_state->panorama_input.GetAddressOf());
  context->PSSetShaderResources(ADDED_INPUT_SLOT + RIVER_FRAME, 1u, list_state->river_frame_input.GetAddressOf());
}

// Makes the maps of the textures the river draws found without one, once per
// texture, in the immediate context at Present: a list the game executes again
// would make them again.
inline void MakeTextureMaps(reshade::api::command_list* cmd_list) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  const std::unique_lock lock(state.mutex);
  if (std::ranges::all_of(state.unmapped, [](const auto& sources) { return sources.empty(); })) return;
  if (state.point_clamp == nullptr) {
    const D3D11_SAMPLER_DESC sampler = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    state.maps_failed[CUBE_SKY_MAP] = FAILED(device->CreateSamplerState(&sampler, &state.point_clamp));
  }
  rendering::live_shaders::Update(device.Get(), "river_cube_sky", __river_cube_sky, &state.map_shaders[CUBE_SKY_MAP]);
  rendering::live_shaders::Update(device.Get(), "river_ripple_loss", __river_ripple_loss, &state.map_shaders[RIPPLE_LOSS_MAP]);
  const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
  context->CSSetSamplers(0u, 1u, state.point_clamp.GetAddressOf());
  for (size_t map = 0u; map < TEXTURE_MAPS; ++map) {
    const auto sources = std::exchange(state.unmapped[map], {});
    state.maps_failed[map] = state.maps_failed[map] || state.map_shaders[map].shader == nullptr;
    context->CSSetShader(state.map_shaders[map].shader.Get(), nullptr, 0u);
    for (const auto& source : sources) {
      if (state.maps_failed[map]) break;
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      source->GetResource(&resource);
      // A draw recorded before the texture's map was made asked for it again.
      UINT bytes = 0u;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      if (SUCCEEDED(resource->GetPrivateData(TEXTURE_MAP_GUIDS[map], &bytes, nullptr)) && bytes != 0u) continue;
      if (FAILED(resource.As(&texture))) continue;
      D3D11_TEXTURE2D_DESC source_description;
      texture->GetDesc(&source_description);
      D3D11_TEXTURE2D_DESC description = {
          .Width = source_description.MipLevels,
          .Height = 1u,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R32_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
      };
      std::array<UINT, 3> groups = {source_description.MipLevels, 1u, 1u};
      if (map == CUBE_SKY_MAP) {
        description.Width = CUBE_SKY_TEXELS;
        description.Height = CUBE_SKY_TEXELS;
        description.MipLevels = 0u;
        description.ArraySize = 6u;
        description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        description.BindFlags |= D3D11_BIND_RENDER_TARGET;
        description.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;
        groups = {CUBE_SKY_TEXELS / 8u, CUBE_SKY_TEXELS / 8u, 6u};
      }
      Microsoft::WRL::ComPtr<ID3D11Texture2D> made;
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
      Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
      state.maps_failed[map] = FAILED(device->CreateTexture2D(&description, nullptr, &made))
                               || FAILED(device->CreateShaderResourceView(made.Get(), nullptr, &input))
                               || FAILED(device->CreateUnorderedAccessView(made.Get(), nullptr, &output));
      if (state.maps_failed[map]) break;
      context->CSSetShaderResources(0u, 1u, source.GetAddressOf());
      context->CSSetUnorderedAccessViews(0u, 1u, output.GetAddressOf(), nullptr);
      context->Dispatch(groups[0], groups[1], groups[2]);
      ID3D11UnorderedAccessView* const no_output = nullptr;
      context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
      if (map == CUBE_SKY_MAP) {
        context->GenerateMips(input.Get());
      }
      resource->SetPrivateDataInterface(TEXTURE_MAP_GUIDS[map], input.Get());
    }
    if (state.maps_failed[map] && !sources.empty()) {
      reshade::log::message(reshade::log::level::error, map == CUBE_SKY_MAP
                                                            ? "MgsvWater: could not mark where a river's cube shows sky; rivers keep the game's cube where rays miss."
                                                            : "MgsvWater: could not measure a river's normal map; far ripples do not blur its reflections.");
    }
  }
  rendering::d3d11_compute_state::Restore(cmd_list, saved);
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_RIVER_HPP_
