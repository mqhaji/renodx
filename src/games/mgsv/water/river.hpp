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
#include "../rendering/d3d11_resources.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../rendering/surface_record.hpp"
#include "../rendering/texture_maps.hpp"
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
  // On Enhanced with temporal reconstruction, writes scrolling motion to the surface record.
  bool writes_record = false;
};

// The variants that read normal maps with x in alpha and y in green; the six
// that read plain normal maps never draw on PC.
inline constexpr auto RIVER_SHADERS = std::to_array<RiverShader>({
    {.name = "Prim_TppRiverModelShHnmRpl", .hashes = {0x66C42673u, 0xA9707908u}, .code = __0x66C42673, .traces = true, .writes_record = true},
    {.name = "Prim_TppPrimRiverModelShHnm", .hashes = {0xB2A25A29u, 0x58320B3Du}, .code = __0xB2A25A29, .traces = true, .writes_record = true},
    {.name = "Prim_TppPrimRiverTlHnmRpl", .hashes = {0x923A5659u, 0x29608C84u}, .code = __0x923A5659, .traces = true, .writes_record = true},
    {.name = "Prim_TppPrimRiverTlHnm", .hashes = {0x8BE28A89u, 0xE5F7F3CEu}, .code = __0x8BE28A89, .traces = true, .writes_record = true},
    {.name = "Prim_TppPrimRiverOlHnm", .hashes = {0x4B890532u, 0x4EB7421Fu}, .code = __0x4B890532, .writes_record = true},
    {.name = "Prim_TppPrimRiverDownwHnm", .hashes = {0x8BA31473u, 0x3172782Du}, .code = __0x8BA31473},
});

inline bool UsesRiverPort(reshade::api::command_list* /*cmd_list*/) {
  return engine::views::IsPresentedMainView(engine::views::GetScope().owner);
}

// The river draws' pixel shader input slots for the game's normal map, cube,
// scene copy, and volumetric fog texture.
inline constexpr UINT NORMAL_MAP_SLOT = 1u;
inline constexpr UINT CUBE_SLOT = 2u;
inline constexpr UINT SCENE_COPY_SLOT = 3u;
inline constexpr UINT FOG_VOLUME_SLOT = 12u;
// Where the game's fog draw binds the rain cover map, and its material, whose
// fifth constant is the map's place (atmosphere/rain_cover.hlsli).
inline constexpr UINT FOG_RAIN_COVER_SLOT = 0u;
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 1> FOG_MATERIAL_RANGE = {{{.slot = 4u, .bytes = 80u}}};
inline constexpr UINT FOG_RAIN_COVER_PLACE = 64u;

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
  const bool writes_record = RIVER_SHADERS[shader].writes_record;
  AddedInputs inputs = LightInputs();
  if (lighting::shadows::terrain::enabled.load(std::memory_order_acquire)) {
    const std::shared_lock lock(lighting::shadows::terrain::state.mutex);
    inputs[TERRAIN_SHADOW_NEAR] = lighting::shadows::terrain::state.levels[1].input;
    inputs[TERRAIN_SHADOW_FAR] = lighting::shadows::terrain::state.levels[0].input;
    inputs[TERRAIN_SHADOW_RECORD] = lighting::shadows::terrain::state.record_input;
  }
  {
    const std::shared_lock lock(state.mutex);
    inputs[RAIN_COVER] = state.rain_cover_input;
  }
  if (traces) {
    // A cube's sky goes with the sky environment map.
    if (inputs[SKY_ENVIRONMENT] != nullptr) {
      inputs[CUBE_SKY] = rendering::texture_maps::Find(context, CUBE_SLOT, rendering::texture_maps::CUBE_SKY);
    }
    inputs[RIPPLE_LOSS] = rendering::texture_maps::Find(context, NORMAL_MAP_SLOT, rendering::texture_maps::RIPPLE_LOSS);
  }
  BindAddedInputs(context, inputs);

  if (!writes_record) return;
  auto* list_state = cmd_list->get_private_data<ListState>();
  if (list_state == nullptr) return;
  const uint64_t scene = engine::views::GetScope().owner.scene;
  const bool first_draw = list_state->scene != scene;
  const bool first_trace = traces && (list_state->pyramid_input == nullptr || first_draw);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fog_volume;
  D3D11_TEXTURE2D_DESC depth_description = {};
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  if (first_draw || first_trace) {
    context->PSGetShaderResources(SCENE_DEPTH_SLOT, 1u, &scene_depth);
    if (scene_depth == nullptr) return;
    context->PSGetShaderResources(SCENE_COPY_SLOT, 1u, &scene_copy);
    context->PSGetShaderResources(FOG_VOLUME_SLOT, 1u, &fog_volume);
    if (first_draw) {
      list_state->scene = scene;
      list_state->pyramid_input.Reset();
      list_state->panorama_input.Reset();
      list_state->record_output.Reset();
      list_state->river_frame_input.Reset();
    }
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    scene_depth->GetResource(&depth_resource);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    if (FAILED(depth_resource.As(&depth_texture))) return;
    depth_texture->GetDesc(&depth_description);
    context->GetDevice(&device);
  }
  if (first_draw && reconstruction::state::IsEnabled()) {
    list_state->record_output = EnsureSurfaceRecord(device.Get(), context, depth_description.Width, depth_description.Height, true);
    if (!enhanced.load(std::memory_order_acquire)) return;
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
        const RiverFrame initial_frame = BuildRiverFrame(state.rain_cover_material[0] != nullptr, list_state->record_output != nullptr);
        const D3D11_SUBRESOURCE_DATA initial_data = {.pSysMem = &initial_frame};
        const D3D11_BUFFER_DESC frame_description = {.ByteWidth = sizeof(RiverFrame), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        D3D11_SHADER_RESOURCE_VIEW_DESC frame_view = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
        frame_view.Buffer.NumElements = sizeof(RiverFrame) / (4u * sizeof(float));
        if (FAILED(device->CreateBuffer(&frame_description, &initial_data, &state.river_frame))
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
    // Live CPU fields are updated on the immediate context in water::OnPresent;
    // only the GPU rain cover place is copied inside deferred command lists.
    if (river_frame != nullptr) {
      if (rain_cover_material != nullptr) {
        const D3D11_BOX place = {.left = FOG_RAIN_COVER_PLACE, .top = 0u, .front = 0u, .right = FOG_RAIN_COVER_PLACE + sizeof(RiverFrame::rain_cover_place), .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(river_frame.Get(), 0u, offsetof(RiverFrame, rain_cover_place), 0u, 0u, rain_cover_material.Get(), 0u, &place);
      }
      list_state->river_frame_input = std::move(river_frame_input);
    }
  }
  if (list_state->record_output != nullptr) {
    BindSurfaceRecord(context, list_state->record_output.Get());
  }
  if (first_trace) {
    const auto compute_state = rendering::d3d11_compute_state::Capture(cmd_list);
    list_state->pyramid_input = BuildDepthPyramid(context, scene_depth.Get(), depth_description.Width, depth_description.Height);
    if (scene_copy != nullptr) {
      list_state->panorama_input = UpdatePanorama(context, scene_depth.Get(), scene_copy.Get(), nullptr, fog_volume.Get());
    }
    rendering::d3d11_compute_state::Restore(cmd_list, compute_state);
  }
  context->PSSetShaderResources(ADDED_INPUT_SLOT + RIVER_FRAME, 1u, list_state->river_frame_input.GetAddressOf());
  if (traces) {
    context->PSSetShaderResources(ADDED_INPUT_SLOT + DEPTH_PYRAMID, 1u, list_state->pyramid_input.GetAddressOf());
    context->PSSetShaderResources(ADDED_INPUT_SLOT + PANORAMA, 1u, list_state->panorama_input.GetAddressOf());
  }
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_RIVER_HPP_
