// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_SKY_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_SKY_RUNTIME_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <mutex>
#include <numbers>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include <d3d11_1.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../engine/sky_state.hpp"
#include "../../engine/views.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/submission.hpp"
#include "environment.hpp"
#include "state.hpp"

// The Sky setting, and with it on Enhanced the physical sky (Hillaire 2020),
// which takes the place of the game's baked table and sprite in the sky draw's
// port; on Vanilla the port draws the game's sky. Its tables are computed on
// D3D12 from the engine's sun, moon, weather and level scale
// (engine/sky_state.hpp), only when those change: in the main block when
// Global Illumination runs (lighting/indirect/chain.hpp calls Prepare, Record
// and Finish), otherwise in a submission of their own cut in ahead of the main
// view's sky draw, which runs each time the game replays the list. The sky
// draw stays on D3D11 and reads the shared tables (sky.hlsli). Until the first
// tables exist, or without the engine's state or D3D12, the port draws the
// game's sky. The setting also selects Enhanced clouds
// (atmosphere/clouds/runtime.hpp), whose draw fills the sky environment map
// (environment.hpp).
//
// The sky change map holds the physical sky's light over the light of the
// game's baked sky along each direction (sky_change.cs_5_0.hlsl). Its pass is
// recorded in the sky draw's list ahead of the draw, from that draw's
// in-scatter table and constants, so each execution fills it for the sky the
// list draws. The clouds' light is scaled by it, in the cloud ports
// (atmosphere/clouds/runtime.hpp) and in the environment map's fill.
namespace mgsv::atmosphere::sky {

// The sky draw's slots for the sky view, Mie view, transmittance and values tables (sky.hlsli).
inline constexpr UINT TABLE_SLOT = 4u;
// The slot past the game's t8 the sky draw reads the environment map at, for
// the Sky Debug View; the draw's slots from TABLE_SLOT up to it are saved and
// restored together.
inline constexpr UINT ENVIRONMENT_SLOT = 9u;
using DisplacedViews = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ENVIRONMENT_SLOT - TABLE_SLOT + 1u>;
// The sky draw's slot with the game's in-scatter table (inInscattering in sky.hlsli).
inline constexpr UINT GAME_TABLE_SLOT = 3u;
// SKY_CHANGE_TEXELS in sky_change.cs_5_0.hlsl.
inline constexpr UINT CHANGE_TEXELS = 32u;
// The main block refreshes the tables in the main view. When it has not for
// this long (no skin scatter, an error), the sky draw cuts in its own passes.
inline constexpr auto BLOCK_TABLES_LIFETIME = std::chrono::milliseconds(250);

// The sky view pass's constants (sky_view.cs_6_8.hlsl); the other two table
// passes read none. The air lives in the shaders; the engine gives the sun, the
// bodies' lux, the weather, the level scale, the light a closed sky keeps off
// surfaces and the camera's height.
struct alignas(16) TableConstants {
  std::array<float, 3> toward_sun = {};
  // 0 in sunny weather, 1 overcast.
  float cloudiness = 0.f;
  // pi x lux x the weather's sky color sun scale, as the engine levels its sky.
  float sun_level = 0.f;
  float moon_level = 0.f;
  float sun_lux = 0.f;
  float moon_lux = 0.f;
  // engine::sky_state::WithheldLight, which the deck passes on as sky light.
  std::array<float, 3> withheld_light = {};
  // From the planet's center, in km.
  float camera_radius = 0.f;

  bool operator==(const TableConstants&) const = default;
};

// Used under the submission execution lock, which both paths hold.
struct Runtime {
  enum Pass : uint8_t {
    TRANSMITTANCE_PASS,
    MULTIPLE_SCATTERING_PASS,
    VIEW_PASS,
    PASS_COUNT,
  };
  // Shared with D3D11.
  enum Table : uint8_t {
    TRANSMITTANCE,
    SKY_VIEW,
    MIE_VIEW,
    VALUES,
    TABLE_COUNT,
  };

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  std::array<compute::Pipeline, PASS_COUNT> pipelines;
  uint32_t shader_revision = 0u;
  bool pipelines_ready = false;
  Microsoft::WRL::ComPtr<ID3D12Resource> multiple_scattering;
  std::array<compute::SharedInput, TABLE_COUNT> tables;
  // In the sky draw's order: sky view, Mie view, transmittance, values.
  BoundViews views;
  // What the tables hold, and what the list being recorded will write.
  std::optional<TableConstants> recorded;
  std::optional<TableConstants> pending;
  // The command slots and constants of the sky's separate submission.
  bridge_api::Bridge::WorkPool commands;
  std::array<compute::Frame, bridge_api::Bridge::MAX_IN_FLIGHT> frames;
  // Set by an error; lists recorded from then on draw the game's sky until
  // the device ends.
  bool failed = false;
};
static Runtime runtime;

// The views the sky draw in progress on this thread had at TABLE_SLOT. The draw
// and its callbacks run in sequence on the thread that records it.
inline thread_local std::optional<DisplacedViews> displaced;

// Zeroes what lists the game replays read: the values table, whose flag the
// sky draw and the sky change map's pass check, so they draw the game's sky
// (sky.hlsli), and the sky change map, so replayed cloud draws keep the
// game's light.
inline void ClearReplayedInputs(ID3D11DeviceContext* immediate) {
  const std::array<float, 4> zero = {};
  if (const auto& uav = runtime.tables[Runtime::VALUES].uav; uav != nullptr) {
    immediate->ClearUnorderedAccessViewFloat(uav.Get(), zero.data());
  }
  const std::unique_lock lock(environment.mutex);
  if (environment.change_output != nullptr) {
    immediate->ClearUnorderedAccessViewFloat(environment.change_output.Get(), zero.data());
  }
}

inline void Fail(const std::string& message) {
  runtime.failed = true;
  engine::sky_state::physical_sky_drawn.store(false, std::memory_order_release);
  {
    const std::unique_lock lock(published.mutex);
    published.views = {};
  }
  reshade::log::message(reshade::log::level::error, message.c_str());
}

// With the immediate context (Sky set to Vanilla, not device teardown), lists
// the game replays fall back to its sky.
inline void Destroy(ID3D11DeviceContext* immediate) {
  engine::sky_state::physical_sky_drawn.store(false, std::memory_order_release);
  try {
    bridge_api::Drain();
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::warning, std::format("MgsvSky: the sky tables stay allocated: {}", error.what()).c_str());
    return;
  }
  if (immediate != nullptr) {
    ClearReplayedInputs(immediate);
  }
  runtime = {};
  {
    const std::unique_lock lock(published.mutex);
    published.views = {};
  }
  DestroyEnvironment();
}

// Readies the pipelines and tables; false leaves the tables as they are.
inline bool Prepare(bridge_api::Bridge* bridge) {
  if (!enhanced.load(std::memory_order_acquire) || engine::sky_state::Get().updates == 0u) return false;
  if (runtime.device != bridge->device12) {
    // The bridge drains its queue before releasing an old device.
    engine::sky_state::physical_sky_drawn.store(false, std::memory_order_release);
    {
      const std::unique_lock lock(published.mutex);
      published.views = {};
    }
    runtime = {};
    runtime.device = bridge->device12;
  }
  if (runtime.failed) return false;
  try {
    auto* device12 = bridge->device12.Get();
    if (const auto revision = rendering::live_shaders::Revision(); !runtime.pipelines_ready || runtime.shader_revision != revision) {
      // A live reload may stall once: drain before releasing the old pipelines.
      bridge_api::Drain();
      const std::array<std::pair<const char*, std::span<const uint8_t>>, Runtime::PASS_COUNT> shaders = {{
          {"sky_transmittance", __sky_transmittance},
          {"sky_multiple_scattering", __sky_multiple_scattering},
          {"sky_view", __sky_view},
      }};
      constexpr std::array<std::array<UINT, 2>, Runtime::PASS_COUNT> views = {{{0u, 1u}, {1u, 1u}, {2u, 3u}}};
      for (size_t index = 0u; index < shaders.size(); ++index) {
        runtime.pipelines[index] = {};
        runtime.pipelines[index].Create(device12, rendering::live_shaders::Bytes(shaders[index].first, shaders[index].second), views[index][0], views[index][1]);
      }
      runtime.shader_revision = revision;
      runtime.pipelines_ready = true;
      runtime.recorded.reset();
    }
    if (runtime.multiple_scattering == nullptr) {
      // Twilight values fall below half-float precision.
      runtime.tables[Runtime::TRANSMITTANCE] = compute::CreateSharedInput(bridge, 256u, 64u, DXGI_FORMAT_R32G32B32A32_FLOAT);
      runtime.tables[Runtime::SKY_VIEW] = compute::CreateSharedInput(bridge, 192u, 108u, DXGI_FORMAT_R32G32B32A32_FLOAT);
      runtime.tables[Runtime::MIE_VIEW] = compute::CreateSharedInput(bridge, 192u, 108u, DXGI_FORMAT_R32G32B32A32_FLOAT);
      runtime.tables[Runtime::VALUES] = compute::CreateSharedInput(bridge, 3u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT);
      constexpr std::array<Runtime::Table, BOUND_TABLES> bound = {Runtime::SKY_VIEW, Runtime::MIE_VIEW, Runtime::TRANSMITTANCE, Runtime::VALUES};
      for (size_t index = 0u; index < bound.size(); ++index) {
        bridge_api::Check(bridge->device11->CreateShaderResourceView(runtime.tables[bound[index]].texture.Get(), nullptr, &runtime.views[index]),
                          "Create sky table view");
      }
      runtime.multiple_scattering = compute::CreateTexture(device12, 32u, 32u, DXGI_FORMAT_R32G32B32A32_FLOAT);
    }
  } catch (const std::exception& error) {
    Fail(std::format("MgsvSky: the sky tables could not be created; the game's sky stays: {}", error.what()));
    return false;
  }
  return true;
}

// Records the table passes into a D3D12 list whose arena the caller reset,
// unless the tables already hold the engine's state. The transmittance and
// multiple scattering tables depend only on the air, the same in every
// weather, so they are computed once. Returns whether it recorded; an error
// is logged and leaves the game's sky.
inline bool Record(bridge_api::Bridge* bridge, const bridge_api::Dispatch& dispatch, compute::Frame* arena) {
  // Passes recorded into a list that was never submitted leave the tables unknown.
  if (runtime.pending.has_value()) {
    runtime.pending.reset();
    runtime.recorded.reset();
  }
  const auto state = engine::sky_state::Get();
  const float level_scale = std::numbers::pi_v<float> * state.sky_color_sun_scale;
  const TableConstants constants = {
      .toward_sun = state.toward_sun,
      .cloudiness = std::clamp(state.cloudiness, 0.f, 1.f),
      .sun_level = level_scale * state.sun_lux,
      .moon_level = level_scale * state.moon_lux,
      .sun_lux = state.sun_lux,
      .moon_lux = state.moon_lux,
      .withheld_light = engine::sky_state::WithheldLight(state),
      // The world's y is height over the map's zero, taken as the ground
      // (sea level at Mother Base); at least SKY_CAMERA_RADIUS's 10 m
      // (atmosphere.hlsli, ground radius 6360 km).
      .camera_radius = 6360.f + (std::max(state.camera_height, 9.77f) / 1000.f),
  };
  const auto& recorded = runtime.recorded;
  if (recorded == constants) return false;
  try {
    const std::array buffers = {arena->Upload(&constants, sizeof(constants))};
    auto* device12 = bridge->device12.Get();
    const auto image = [](const auto& resource) { return compute::ImageView{.resource = resource.Get()}; };
    const auto transmittance = image(runtime.tables[Runtime::TRANSMITTANCE].image.resource);
    const auto multiple_scattering = image(runtime.multiple_scattering);
    if (!recorded.has_value()) {
      compute::DispatchPass(device12, dispatch.commands, arena, runtime.pipelines[Runtime::TRANSMITTANCE_PASS], buffers, {}, std::array{transmittance}, 256u, 64u);
      compute::DispatchPass(device12, dispatch.commands, arena, runtime.pipelines[Runtime::MULTIPLE_SCATTERING_PASS], buffers,
                            std::array{transmittance}, std::array{multiple_scattering}, 32u, 32u);
    }
    // Only the sky rows and the first row under the horizon are read: below
    // the horizon the sky draw repeats it.
    compute::DispatchPass(device12, dispatch.commands, arena, runtime.pipelines[Runtime::VIEW_PASS], buffers, std::array{transmittance, multiple_scattering},
                          std::array{image(runtime.tables[Runtime::SKY_VIEW].image.resource), image(runtime.tables[Runtime::MIE_VIEW].image.resource),
                                     image(runtime.tables[Runtime::VALUES].image.resource)},
                          192u, 55u);
  } catch (const std::exception& error) {
    Fail(std::format("MgsvSky: the sky's table passes could not be recorded; the game's sky stays: {}", error.what()));
    return false;
  }
  dispatch.Mark("sky tables");
  runtime.pending = constants;
  return true;
}

// After a submission that may have recorded the table passes.
inline void Finish(bool in_block) {
  if (runtime.failed) return;
  if (runtime.pending.has_value()) {
    runtime.recorded = std::exchange(runtime.pending, std::nullopt);
  }
  engine::sky_state::physical_sky_drawn.store(true, std::memory_order_release);
  const std::unique_lock lock(published.mutex);
  if (published.views[0] == nullptr) {
    published.views = runtime.views;
    reshade::log::message(reshade::log::level::info, in_block ? "MgsvSky: the physical sky's tables run in the main D3D12 block."
                                                              : "MgsvSky: the physical sky's tables run in their own D3D12 submission.");
  }
  if (in_block) {
    published.block_submission = std::chrono::steady_clock::now();
  }
}

// Draw callback of the game's sky shaders; the draw always goes ahead. The
// port draws the physical sky when the tables are bound at TABLE_SLOT, so the
// slot holds them or nothing. In the main view, unless the main block keeps
// the tables fresh, the table passes are cut into the list ahead of the draw;
// they submit only when the engine's state changed. The main view's list
// also gets the sky change map's pass, ahead of the draw. baked_table: the
// draw is Sky_Draw_TppBaked's, whose in-scatter table that pass reads.
inline bool OnSkyDraw(reshade::api::command_list* cmd_list, bool baked_table) {
  BoundViews tables;
  bool block_fresh = false;
  const bool physical_sky = enhanced.load(std::memory_order_acquire);
  if (physical_sky) {
    const std::shared_lock lock(published.mutex);
    tables = published.views;
    block_fresh = std::chrono::steady_clock::now() - published.block_submission < BLOCK_TABLES_LIFETIME;
  }
  const auto owner = engine::views::GetScope().owner;
  if (physical_sky && engine::views::IsPresentedMainView(owner) && !(block_fresh && main_block_enabled.load(std::memory_order_acquire))) {
    // Cutting the list needs the submission bridge; the next Present installs it.
    rendering::submission::install_requested.store(true, std::memory_order_release);
    const auto run = [owner](reshade::api::command_list* immediate, const rendering::submission::Execution& /*execution*/) {
      try {
        auto& bridge = bridge_api::Get(reinterpret_cast<ID3D11Device*>(immediate->get_device()->get_native()));  // NOLINT(performance-no-int-to-ptr)
        if (!Prepare(&bridge)) return;
        const auto record = [&bridge](const bridge_api::Dispatch& dispatch) {
          auto& arena = runtime.frames[dispatch.slot_index];
          arena.Reset(bridge.device12.Get());
          return Record(&bridge, dispatch, &arena);
        };
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native());  // NOLINT(performance-no-int-to-ptr)
        if (bridge.ExecuteWork(context, {.id = owner.scene, .generation = owner.generation}, &runtime.commands, record, [] {}, [] {}, false, rendering::d3d12_timing::Stream::DIFFUSE)) {
          Finish(false);
        }
      } catch (const std::exception& error) {
        ClearReplayedInputs(reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
        Fail(std::format("MgsvSky: the sky's separate submission failed; the game's sky stays: {}", error.what()));
      }
    };
    if (rendering::submission::Device() != nullptr && !rendering::submission::Schedule(cmd_list, {.run = run})) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::warning, "MgsvSky: could not cut the sky's table passes into a command list; that list's sky keeps the last tables.");
      }
    }
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> map;
  if (physical_sky && engine::views::IsPresentedMainView(owner)) {
    engine::sky_state::ReadCameraHeight(owner.viewport);
    const std::unique_lock lock(environment.mutex);
    const bool copied = rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, SKY_DRAW_RANGES, environment.sky_constants);
    map = environment.input;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (environment.change_input == nullptr) {
      const D3D11_TEXTURE2D_DESC change = {
          .Width = CHANGE_TEXELS,
          .Height = CHANGE_TEXELS,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
      };
      // Empty until its first pass has run.
      const std::array<uint16_t, static_cast<size_t>(CHANGE_TEXELS) * CHANGE_TEXELS * 4u> empty = {};
      const D3D11_SUBRESOURCE_DATA change_data = {.pSysMem = empty.data(), .SysMemPitch = CHANGE_TEXELS * 4u * sizeof(uint16_t)};
      Microsoft::WRL::ComPtr<ID3D11Texture2D> change_image;
      if (FAILED(device->CreateTexture2D(&change, &change_data, &change_image))
          || FAILED(device->CreateUnorderedAccessView(change_image.Get(), nullptr, environment.change_output.ReleaseAndGetAddressOf()))
          // Last, so its presence says the rest exists.
          || FAILED(device->CreateShaderResourceView(change_image.Get(), nullptr, environment.change_input.ReleaseAndGetAddressOf()))) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvSky: could not create the sky change map; the clouds keep the game's light.");
        }
      }
    }
    CreateLinearClamp(device.Get());
    if (const uint32_t revision = rendering::live_shaders::Revision(); environment.change_shader == nullptr || environment.change_revision != revision) {
      const auto code = rendering::live_shaders::Bytes("sky_change", __sky_change);
      Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
      if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &shader))) {
        environment.change_shader = std::move(shader);
      } else {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvSky: could not create the sky change shader; the clouds keep the game's light.");
        }
      }
      // A replacement shader that fails keeps the one it would have replaced.
      environment.change_revision = revision;
    }
    if (environment.change_input != nullptr) {
      // Recorded, so each execution of the list fills the map for the sky it
      // then draws, ahead of the clouds that read it. A sky the pass cannot
      // compare leaves the map empty.
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> game_table;
      if (baked_table) {
        context->PSGetShaderResources(GAME_TABLE_SLOT, 1u, &game_table);
      }
      if (copied && tables[0] != nullptr && game_table != nullptr && environment.linear_clamp != nullptr && environment.change_shader != nullptr) {
        const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
        const std::array buffers = {environment.sky_constants[2].Get(), environment.sky_constants[0].Get(), environment.sky_constants[1].Get()};
        context->CSSetConstantBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data());
        const std::array inputs = {tables[0].Get(), tables[1].Get(), tables[3].Get(), game_table.Get()};
        context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
        context->CSSetSamplers(0u, 1u, environment.linear_clamp.GetAddressOf());
        context->CSSetUnorderedAccessViews(0u, 1u, environment.change_output.GetAddressOf(), nullptr);
        context->CSSetShader(environment.change_shader.Get(), nullptr, 0u);
        context->Dispatch(CHANGE_TEXELS / 8u, CHANGE_TEXELS / 8u, 1u);
        rendering::d3d11_compute_state::Restore(cmd_list, saved);
      } else {
        const std::array<float, 4> no_change = {};
        context->ClearUnorderedAccessViewFloat(environment.change_output.Get(), no_change.data());
      }
    }
  }
  std::array<ID3D11ShaderResourceView*, std::tuple_size_v<DisplacedViews>> previous = {};
  context->PSGetShaderResources(TABLE_SLOT, static_cast<UINT>(previous.size()), previous.data());
  auto& saved = displaced.emplace();
  for (size_t index = 0u; index < previous.size(); ++index) {
    saved[index].Attach(previous[index]);
  }
  const std::array bound = {tables[0].Get(), tables[1].Get(), tables[2].Get(), tables[3].Get(), saved[ENVIRONMENT_SLOT - TABLE_SLOT - 1u].Get(), map.Get()};
  context->PSSetShaderResources(TABLE_SLOT, static_cast<UINT>(bound.size()), bound.data());
  return true;
}

// Draw callback of Sky_Draw_TppNoSky, the far fog that fog and sandstorm
// weather draw in place of the sky and clouds. Keeps the draw's material for
// the environment map's fill (atmosphere/clouds) and empties the change map.
inline void OnFogSkyDraw(reshade::api::command_list* cmd_list) {
  const auto owner = engine::views::GetScope().owner;
  if (!enhanced.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(owner)) return;
  engine::sky_state::ReadCameraHeight(owner.viewport);
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(environment.mutex);
  // A failed copy leaves the last sky draw's material to the fill.
  rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, std::span(SKY_DRAW_RANGES).first(1u),
                                            std::span(environment.sky_constants).first(1u));
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  CreateLinearClamp(device.Get());
  if (environment.change_output == nullptr) return;
  const std::array<float, 4> no_change = {};
  context->ClearUnorderedAccessViewFloat(environment.change_output.Get(), no_change.data());
}

inline void OnSkyDrawn(reshade::api::command_list* cmd_list) {
  if (!displaced.has_value()) return;
  std::array<ID3D11ShaderResourceView*, std::tuple_size_v<DisplacedViews>> previous = {};
  std::ranges::transform(*displaced, previous.begin(), [](const auto& view) { return view.Get(); });
  reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->PSSetShaderResources(TABLE_SLOT, static_cast<UINT>(previous.size()), previous.data());  // NOLINT(performance-no-int-to-ptr)
  displaced.reset();
}

}  // namespace mgsv::atmosphere::sky

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_SKY_RUNTIME_HPP_
