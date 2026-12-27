// SPDX-License-Identifier: MIT
#ifndef MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HPP_
#define MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HPP_

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../engine/views.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/terrain.hpp"

// The terrain's sun and moon shadow beyond the cascades, from the engine's
// height pages (rendering/terrain.hpp). At the first sun draw of each main
// view sun pass in a command list, terrain_sweep runs twice in that list: once
// over the whole map, then around the camera, each a grid of lines along the
// light's horizontal direction (terrain_shadows.hlsli). The sun draws of that
// pass read both levels and their record at t21 to t23. Running in the sun
// draw's list keeps them in step with its light, in every replay of the list.
namespace mgsv::lighting::shadows::terrain {

// Present stores here whether Shadows is Enhanced.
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
  std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, 2> level_outputs;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> level_inputs;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> record_output;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> record_input;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SUN_DRAW_RANGES.size()> sun_constants;
  Microsoft::WRL::ComPtr<ID3D11Buffer> sweep_constants;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
  uint32_t shader_revision = 0u;
  bool failed = false;
};
inline State state;

inline void Destroy() {
  const std::unique_lock lock(state.mutex);
  state.level_outputs = {};
  state.level_inputs = {};
  state.record_output.Reset();
  state.record_input.Reset();
  state.sun_constants = {};
  state.sweep_constants.Reset();
  state.linear_clamp.Reset();
  state.shader.Reset();
  state.failed = false;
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
  if (state.failed) return {};
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (state.record_output == nullptr) {
    // Each texel: the shadow's top in world height and the world distance to
    // the ground that sets it.
    D3D11_TEXTURE2D_DESC level = {
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R32G32_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
    };
    bool failed = false;
    for (size_t index = 0u; index < state.level_outputs.size() && !failed; ++index) {
      level.Width = (index == 0u ? FAR_TEXELS : NEAR_TEXELS);
      level.Height = level.Width;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
      failed = FAILED(device->CreateTexture2D(&level, nullptr, &image))
               || FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, state.level_outputs[index].ReleaseAndGetAddressOf()))
               || FAILED(device->CreateShaderResourceView(image.Get(), nullptr, state.level_inputs[index].ReleaseAndGetAddressOf()));
    }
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
    const D3D11_SAMPLER_DESC sampler = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    failed = failed
             || FAILED(device->CreateBuffer(&record, &record_data, &record_buffer))
             || FAILED(device->CreateUnorderedAccessView(record_buffer.Get(), nullptr, state.record_output.ReleaseAndGetAddressOf()))
             || FAILED(device->CreateShaderResourceView(record_buffer.Get(), nullptr, state.record_input.ReleaseAndGetAddressOf()))
             || FAILED(device->CreateBuffer(&sweep, nullptr, state.sweep_constants.ReleaseAndGetAddressOf()))
             || FAILED(device->CreateSamplerState(&sampler, state.linear_clamp.ReleaseAndGetAddressOf()));
    if (failed) {
      state.failed = true;
      state.record_output.Reset();
      reshade::log::message(reshade::log::level::error, "MgsvShadows: could not create the terrain shadow images; terrain sun shadows stay off.");
      return {};
    }
  }
  if (const uint32_t revision = rendering::live_shaders::Revision(); state.shader == nullptr || state.shader_revision != revision) {
    const auto code = rendering::live_shaders::Bytes("terrain_sweep", __terrain_sweep);
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    // A replacement that fails keeps the shader it would have replaced.
    if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &shader))) {
      state.shader = std::move(shader);
    } else {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::error, "MgsvShadows: could not create the terrain shadow shader.");
      }
    }
    state.shader_revision = revision;
  }
  if (state.shader == nullptr
      || !rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, SUN_DRAW_RANGES, state.sun_constants)) return {};

  const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
  const std::array<ID3D11Buffer*, 5> buffers = {
      state.sweep_constants.Get(), state.sun_constants[0].Get(), state.sun_constants[1].Get(), terrain.constants[0].Get(), terrain.constants[1].Get()};
  const std::array<ID3D11UnorderedAccessView*, 2> no_outputs = {};
  context->CSSetShader(state.shader.Get(), nullptr, 0u);
  context->CSSetConstantBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data());
  context->CSSetSamplers(0u, 1u, state.linear_clamp.GetAddressOf());
  for (uint32_t level = 1u; level <= 2u; ++level) {
    const SweepConstants constants = {
        .level = level,
        .mark = static_cast<uint32_t>(owner.scene),
        .texels = (level == 1u ? FAR_TEXELS : NEAR_TEXELS),
        .spacing = NEAR_SPACING,
    };
    context->UpdateSubresource(state.sweep_constants.Get(), 0u, nullptr, &constants, 0u, 0u);
    const std::array<ID3D11ShaderResourceView*, 4> inputs = {
        terrain.tiles.Get(), terrain.atlas.Get(), level == 2u ? state.level_inputs[0].Get() : nullptr, terrain.mark.Get()};
    const std::array<ID3D11UnorderedAccessView*, 2> outputs = {state.level_outputs[level - 1u].Get(), state.record_output.Get()};
    context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
    // A thread group per line.
    context->Dispatch(constants.texels, 1u, 1u);
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
  }
  rendering::d3d11_compute_state::Restore(cmd_list, saved);
  static std::atomic_flag reported = {};
  if (!reported.test_and_set()) {
    reshade::log::message(reshade::log::level::info, "MgsvShadows: the main view's sun pass sweeps the terrain for its shadow.");
  }
  return {state.level_inputs[1], state.level_inputs[0], state.record_input};
}

}  // namespace mgsv::lighting::shadows::terrain

#endif  // MGSV_LIGHTING_SHADOWS_TERRAIN_SHADOWS_HPP_
