// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HPP_

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../engine/views.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/terrain.hpp"

// The terrain's sun and moon shadow at a distance, from the engine's
// height pages (rendering/terrain.hpp). At the first sun draw of each main
// view sun pass in a command list, terrain_sweep runs twice in that list: once
// over the whole map, then around the camera, each a grid of lines along the
// light's horizontal direction (terrain_shadows.hlsli). The sun draws of that
// pass read both levels and their record at t21 to t23. Running in the sun
// draw's list keeps them in step with its light, in every replay of the list.
namespace mgsv::lighting::shadows::terrain {

// Present stores here whether Direct Shadows or Fog reads the terrain sweep.
inline std::atomic<bool> enabled = false;

// The light draws' input slot of the near level; the whole-map level and the
// record follow it.
inline constexpr UINT INPUT_SLOT = 21u;
// Texels a side of the whole-map level and of the level around the camera,
// and the world distance between the latter's texels: the spacing of the
// map's finest heights.
inline constexpr UINT FAR_TEXELS = 512u;
inline constexpr UINT NEAR_TEXELS = 1024u;
inline constexpr float NEAR_SPACING = 2.f;
// The sun draw's constants the sweep reads: cPSScene up to m_view, and
// cPSLight's direction toward the light.
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 2> SUN_DRAW_RANGES = {{{.slot = 2u, .bytes = 192u}, {.slot = 3u, .bytes = 16u}}};

// TerrainSweep in terrain_sweep.cs_5_0.hlsl.
struct SweepConstants {
  uint32_t level = 0u;
  uint32_t mark = 0u;
  uint32_t texels = 0u;
  float spacing = 0.f;
};

struct State {
  std::shared_mutex mutex;
  // The whole-map level, then the level around the camera.
  std::array<rendering::d3d11_resources::Image, 2> levels;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> record_output;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> record_input;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SUN_DRAW_RANGES.size()> sun_constants;
  Microsoft::WRL::ComPtr<ID3D11Buffer> sweep_constants;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp;
  rendering::live_shaders::ComputeShader shader;
  uint64_t recorded_scene = 0u;
  bool failed = false;
};
inline State state;

inline void Destroy() {
  const std::unique_lock lock(state.mutex);
  state.levels = {};
  state.record_output.Reset();
  state.record_input.Reset();
  state.sun_constants = {};
  state.sweep_constants.Reset();
  state.linear_clamp.Reset();
  state.shader = {};
  state.recorded_scene = 0u;
  state.failed = false;
}

// Runs level 1 (and level 2 when include_near is true) with state.mutex held.
inline std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> RecordLevelsLocked(
    reshade::api::command_list* cmd_list,
    ID3D11DeviceContext* context,
    uint64_t scene,
    ID3D11Buffer* sun_scene,
    ID3D11Buffer* sun_light,
    const rendering::terrain::Inputs& terrain,
    bool include_near) {
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (state.record_output == nullptr) {
    // Zeros, which the light shaders read as no valid levels.
    const std::array<float, 12> no_record = {};
    const D3D11_BUFFER_DESC record = {
        .ByteWidth = sizeof(no_record),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,
        .StructureByteStride = 16u,
    };
    const D3D11_SUBRESOURCE_DATA record_data = {.pSysMem = no_record.data()};
    Microsoft::WRL::ComPtr<ID3D11Buffer> record_buffer;
    const D3D11_BUFFER_DESC sweep = {.ByteWidth = sizeof(SweepConstants), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    // Each texel: the shadow's top in world height and the world distance to
    // the ground that sets it.
    state.failed = !rendering::d3d11_resources::CreateImage(device.Get(), FAR_TEXELS, FAR_TEXELS, DXGI_FORMAT_R32G32_FLOAT, &state.levels[0])
                   || !rendering::d3d11_resources::CreateImage(device.Get(), NEAR_TEXELS, NEAR_TEXELS, DXGI_FORMAT_R32G32_FLOAT, &state.levels[1])
                   || FAILED(device->CreateBuffer(&record, &record_data, &record_buffer))
                   || FAILED(device->CreateUnorderedAccessView(record_buffer.Get(), nullptr, state.record_output.ReleaseAndGetAddressOf()))
                   || FAILED(device->CreateShaderResourceView(record_buffer.Get(), nullptr, state.record_input.ReleaseAndGetAddressOf()))
                   || FAILED(device->CreateBuffer(&sweep, nullptr, state.sweep_constants.ReleaseAndGetAddressOf()))
                   || !rendering::d3d11_resources::CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, state.linear_clamp.ReleaseAndGetAddressOf());
    if (state.failed) {
      state.record_output.Reset();
      reshade::log::message(reshade::log::level::error, "MgsvShadows: could not create the terrain shadow images; terrain sun shadows stay off.");
      return {};
    }
  }
  rendering::live_shaders::Update(device.Get(), "terrain_sweep", __terrain_sweep, &state.shader);
  if (state.shader.shader == nullptr) return {};

  const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
  const std::array<ID3D11Buffer*, 5> buffers = {
      state.sweep_constants.Get(), sun_scene, sun_light, terrain.constants[0].Get(), terrain.constants[1].Get()};
  const std::array<ID3D11UnorderedAccessView*, 2> no_outputs = {};
  context->CSSetShader(state.shader.shader.Get(), nullptr, 0u);
  context->CSSetConstantBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data());
  context->CSSetSamplers(0u, 1u, state.linear_clamp.GetAddressOf());
  const uint32_t last_level = (include_near ? 2u : 1u);
  for (uint32_t level = 1u; level <= last_level; ++level) {
    const SweepConstants constants = {
        .level = level,
        .mark = static_cast<uint32_t>(scene),
        .texels = (level == 1u ? FAR_TEXELS : NEAR_TEXELS),
        .spacing = NEAR_SPACING,
    };
    context->UpdateSubresource(state.sweep_constants.Get(), 0u, nullptr, &constants, 0u, 0u);
    const std::array<ID3D11ShaderResourceView*, 4> inputs = {
        terrain.tiles.Get(), terrain.atlas.Get(), level == 2u ? state.levels[0].input.Get() : nullptr, terrain.mark.Get()};
    const std::array<ID3D11UnorderedAccessView*, 2> outputs = {state.levels[level - 1u].output.Get(), state.record_output.Get()};
    context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
    // A thread group per line.
    context->Dispatch(constants.texels, 1u, 1u);
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
  }
  rendering::d3d11_compute_state::Restore(cmd_list, saved);
  state.recorded_scene = scene;
  return {include_near ? state.levels[1].input : nullptr, state.levels[0].input, state.record_input};
}

// Records both sweeps in the sun draw's list and returns the views its draws
// read at INPUT_SLOT: the near level, the whole-map level and the record. All
// null outside the presented main view or without the inputs, which the light
// shaders read as no terrain shadow.
inline std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> Record(reshade::api::command_list* cmd_list) {
  const auto owner = engine::views::GetScope().owner;
  if (!enabled.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return {};
  const auto terrain = rendering::terrain::Read(owner.scene);
  if (terrain.tiles == nullptr || terrain.mark == nullptr) return {};
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(state.mutex);
  if (!enabled.load(std::memory_order_acquire) || state.failed) return {};
  if (!rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, SUN_DRAW_RANGES, state.sun_constants)) return {};
  const auto views = RecordLevelsLocked(cmd_list, context, owner.scene, state.sun_constants[0].Get(), state.sun_constants[1].Get(), terrain, true);
  if (views[2] != nullptr) {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::info, "MgsvShadows: the main view's sun pass sweeps the terrain for its shadow.");
    }
  }
  return views;
}

// Reuses this scene's sweep when Direct Shadows already ran it; otherwise
// records only the whole-map level on the immediate context for Enhanced fog.
inline std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> EnsureForFog(
    reshade::api::command_list* cmd_list,
    uint64_t scene,
    ID3D11Buffer* sun_scene,
    ID3D11Buffer* sun_light,
    const rendering::terrain::Inputs& terrain) {
  const std::unique_lock lock(state.mutex);
  if (!enabled.load(std::memory_order_acquire) || state.failed) return {};
  if (state.recorded_scene == scene && state.record_input != nullptr) {
    return {state.levels[1].input, state.levels[0].input, state.record_input};
  }
  if (sun_scene == nullptr || sun_light == nullptr || terrain.tiles == nullptr || terrain.mark == nullptr) return {};
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  return RecordLevelsLocked(cmd_list, context, scene, sun_scene, sun_light, terrain, false);
}

}  // namespace mgsv::lighting::shadows::terrain

#endif  // RENODX_GAMES_MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HPP_
