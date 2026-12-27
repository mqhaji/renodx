// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_SKY_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_SKY_RUNTIME_HPP_

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <limits>
#include <mutex>
#include <numbers>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <utility>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../../utils/settings.hpp"
#include "../engine/sky_state.hpp"
#include "../engine/views.hpp"
#include "../lighting/indirect/ambient_diffuse.hpp"
#include "../lighting/indirect_lighting_mode.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/d3d12_bridge.hpp"
#include "../rendering/d3d12_compute.hpp"
#include "../rendering/live_shaders.hpp"
#include "../rendering/submission.hpp"
#include "../shared.h"

// The Sky setting, and with it on Enhanced the physical sky (Hillaire 2020),
// which takes the place of the game's baked table and sprite in the sky draw's
// port; on Vanilla the port draws the game's sky. Its tables are computed on
// D3D12 from the engine's sun, moon, weather and level scale
// (engine/sky_state.hpp), only when those change: in the main block when
// Global Illumination runs (lighting/indirect/runtime.hpp calls Prepare, Record
// and Finish), otherwise in a submission of their own cut in ahead of the main
// view's sky draw, which runs each time the game replays the list. The sky
// draw stays on D3D11 and reads the shared tables (sky.hlsli). Until the first
// tables exist, or without the engine's state or D3D12, the port draws the
// game's sky. The setting also selects Enhanced clouds
// (atmosphere/clouds/runtime.hpp).
//
// The sky environment map holds the sky and the generative clouds over the
// whole sphere (sky_environment.cs_5_0.hlsl). It is filled on D3D11 in the
// main view's cloud draw list, on each execution, where that draw's constants
// and noise textures are at hand, with a copy of the sky draw's material. In
// fog and sandstorm weather the game draws its far fog in place of the sky
// and no clouds, and that draw's list fills the map without clouds. Its
// mips, and a level texel comparing it with the game's sky light, are shared
// with the reflections, which read them on D3D12 (ReadEnvironment). The map's
// light in the game's sky light form follows the level texel; the ambient
// light reads it on D3D11 and measures the ground's color for it
// (ReadSkyLight).
//
// The sky change map holds the physical sky's light over the light of the
// game's baked sky along each direction (sky_change.cs_5_0.hlsl). Its pass is
// recorded in the sky draw's list ahead of the draw, from that draw's
// in-scatter table and constants, so each execution fills it for the sky the
// list draws. The clouds' light is scaled by it, in the cloud ports
// (atmosphere/clouds/runtime.hpp) and in the environment map's fill.
namespace mgsv::sky {

namespace bridge_api = rendering::d3d12_bridge;
namespace compute = rendering::d3d12_compute;

// Set at Present: Sky is on Enhanced, D3D12 runs Shader Model 6.8 and the
// sky state hooks are installed.
inline std::atomic<bool> enhanced = false;

// The sky draw's slots for the sky view, Mie view, transmittance and values tables (sky.hlsli).
inline constexpr UINT TABLE_SLOT = 4u;
inline constexpr size_t BOUND_TABLES = 4u;
using BoundViews = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, BOUND_TABLES>;
// The slot past the game's t8 the sky draw reads the environment map at, for
// the Sky Debug View; the draw's slots from TABLE_SLOT up to it are saved and
// restored together.
inline constexpr UINT ENVIRONMENT_SLOT = 9u;
using DisplacedViews = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ENVIRONMENT_SLOT - TABLE_SLOT + 1u>;
// The sky draw's slot with the game's in-scatter table (inInscattering in sky.hlsli).
inline constexpr UINT GAME_TABLE_SLOT = 3u;
// ENVIRONMENT_TEXELS in sky_environment.cs_5_0.hlsl.
inline constexpr UINT ENVIRONMENT_TEXELS = 256u;
inline constexpr UINT ENVIRONMENT_MIPS = 9u;
// The level texel, the map's light, one 4x4 matrix per channel by rows, the
// ground's light, and the light of the sea under Mother Base's platforms.
inline constexpr UINT ENVIRONMENT_LEVEL_TEXELS = 15u;
// The location ID of Mother Base, and the height below which its surfaces take
// the sea's light from below in place of the ground's: its main decks'.
inline constexpr uint16_t MOTHER_BASE_LOCATION = 50u;
inline constexpr float SEA_LIGHT_HEIGHT = 0.f;
// SKY_CHANGE_TEXELS in sky_change.cs_5_0.hlsl.
inline constexpr UINT CHANGE_TEXELS = 32u;
// The sky draw's cPSMaterial, for the map's flat floor and far fog, then, for
// the game's sky in the sky change map, its cPSObject down to localParam[1]
// and its cPSScene down to the exposure.
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 3> SKY_DRAW_RANGES = {{{.slot = 4u, .bytes = 128u}, {.slot = 5u, .bytes = 176u}, {.slot = 2u, .bytes = 384u}}};
// The main block refreshes the tables in the main view. When it has not for
// this long (no skin scatter, an error), the sky draw cuts in its own passes.
inline constexpr auto BLOCK_TABLES_LIFETIME = std::chrono::milliseconds(250);

// The sky view pass's constants (sky_view.cs_6_8.hlsl); the other two table
// passes read none. The air lives in the shaders; the engine gives the sun, the bodies' lux, the weather, the level
// scale, the light a closed sky keeps off surfaces and the camera's height.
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

// What the sky draws read, published once tables were submitted.
struct Published {
  std::shared_mutex mutex;
  BoundViews views;
  std::chrono::steady_clock::time_point block_submission;
};
static Published published;

struct Environment {
  std::mutex mutex;
  // Copied in the main view's sky draw list, ahead of the cloud draw's.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SKY_DRAW_RANGES.size()> sky_constants;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
  // The map with its mips and the level texels, for D3D12; the level texels
  // also for D3D11.
  compute::SharedInput shared_map;
  compute::SharedInput level;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> level_input;
  // The scene's mean ground color, one texel, which the ambient light's pass
  // measures (lighting/indirect/compose/gtvbgi_add.cs_5_0.hlsl) and the fill
  // reads.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ground_input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> ground_output;
  // The fog's constants for the map's far fog (sky_environment.cs_5_0.hlsl, b7
  // to b10): the fog draw's material and object, a terrain draw's object on a
  // map with terrain, and the fog passes'. The fog sets them at each fill of
  // its volume and empties them when Fog leaves Enhanced
  // (atmosphere/fog/volume.hpp).
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 4> fog_constants;
  // The fill's constants (EnvironmentPass in sky_environment.cs_5_0.hlsl).
  Microsoft::WRL::ComPtr<ID3D11Buffer> pass_constants;
  // The sky change map and its pass (sky_change.cs_5_0.hlsl).
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> change_input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> change_output;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> change_shader;
  uint32_t change_revision = 0u;
  // Fills so far, and per reader (the reflections, the ambient light) the
  // count at each of its last two reads.
  uint64_t fills = 0u;
  std::array<std::array<uint64_t, 2>, 2> read_fills = {};
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
  uint32_t shader_revision = 0u;
};
static Environment environment;

// The views the sky draw in progress on this thread had at TABLE_SLOT. The draw
// and its callbacks run in sequence on the thread that records it.
inline thread_local std::optional<DisplacedViews> displaced;

// Adds Sky after Fog, ahead of the fog's advanced controls.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "AtmosphereSkyMode"; })) return;
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Atmosphere (Advanced)"; }),
      new renodx::utils::settings::Setting{
          .key = "AtmosphereSkyMode",
          .binding = &shader_injection->sky_mode,
          .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
          .default_value = 1.f,
          .label = "Sky",
          .section = "Atmosphere",
          .tooltip = "Enhanced draws a physically based sky for the time of day and weather, with the sun and moon as lit discs, blends the clouds with it in linear light, which keeps their bright edges, and lets the clouds cast moving shadows on the world and in the fog. With Global Illumination on Enhanced, the sun's and moon's light under an overcast sky, in rain, fog and sandstorms arrives as soft light from the sky, without shadows. Vanilla draws the game's sky and clouds.",
          .labels = {"Vanilla", "Enhanced"},
      });
  // Last under Atmosphere (Advanced).
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Atmosphere (Advanced)"; })
          + std::ranges::count_if(*registry, [](const auto* setting) { return setting->section == "Atmosphere (Advanced)"; }),
      new renodx::utils::settings::Setting{
          .key = "AtmosphereSkyDebugView",
          .binding = &shader_injection->sky_debug_view,
          .value_type = renodx::utils::settings::SettingValueType::INTEGER,
          .default_value = 0.f,
          .label = "Sky Debug View",
          .section = "Atmosphere (Advanced)",
          .tooltip = "Environment Map draws the sky from the sky environment map, which should look like the sky without the sun and moon, and shows the whole map in the top left corner.",
          .labels = {"Off", "Environment Map"},
          .is_visible = [shader_injection] { return shader_injection->sky_mode >= 0.5f; },
      });
}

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
  const std::unique_lock lock(environment.mutex);
  environment.sky_constants = {};
  environment.image.Reset();
  environment.input.Reset();
  environment.output.Reset();
  environment.shared_map = {};
  environment.level = {};
  environment.level_input.Reset();
  environment.ground_input.Reset();
  environment.ground_output.Reset();
  environment.fog_constants = {};
  environment.pass_constants.Reset();
  environment.linear_clamp.Reset();
  environment.change_input.Reset();
  environment.change_output.Reset();
  environment.change_shader.Reset();
  environment.shader.Reset();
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

// The sampler of the environment's passes, made in the first main view sky
// draw of either kind. The caller holds the environment's mutex.
inline void CreateLinearClamp(ID3D11Device* device) {
  if (environment.linear_clamp != nullptr) return;
  const D3D11_SAMPLER_DESC sampler = {
      .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
      .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
      .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
      .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
      .ComparisonFunc = D3D11_COMPARISON_NEVER,
      .MaxLOD = D3D11_FLOAT32_MAX,
  };
  device->CreateSamplerState(&sampler, &environment.linear_clamp);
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
  if (physical_sky && engine::views::IsPresentedMainView(owner) && !(block_fresh && lighting::indirect_lighting_enhanced.load(std::memory_order_acquire))) {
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

// Fills the environment map in the cloud draw's command list, on each
// execution, from that draw's constants (scene, material, object), the sun
// draw's (scene, light), the fog's and the cloud draw's inputs (two noise
// textures, the fog volume and the clouds' shadow map) and the sky change map.
// The fog-only sky draw's list fills it from that draw's scene and fog volume,
// with the clouds' constants, noise textures and shadow map null. The caller
// saves and restores the compute state. Without the tables or the sky draw's
// material the map keeps what it holds.
inline void FillEnvironment(ID3D11DeviceContext* context, std::span<ID3D11Buffer* const, 5> draw_constants,
                            std::span<ID3D11ShaderResourceView* const, 4> cloud_inputs, ID3D11SamplerState* linear_wrap) {
  BoundViews tables;
  {
    const std::shared_lock lock(published.mutex);
    tables = published.views;
  }
  if (tables[0] == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11Buffer> game_sky_light;
  {
    const std::shared_lock lock(lighting::ambient_diffuse::sky_record.mutex);
    game_sky_light = lighting::ambient_diffuse::sky_record.buffer;
  }
  const std::unique_lock lock(environment.mutex);
  // Both from the main view's sky draw.
  if (environment.sky_constants[0] == nullptr || environment.linear_clamp == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (environment.output == nullptr) {
    try {
      const D3D11_TEXTURE2D_DESC map = {
          .Width = ENVIRONMENT_TEXELS,
          .Height = ENVIRONMENT_TEXELS,
          .MipLevels = ENVIRONMENT_MIPS,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
          .MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS,
      };
      bridge_api::Check(device->CreateTexture2D(&map, nullptr, environment.image.ReleaseAndGetAddressOf()), "Create the sky environment map");
      bridge_api::Check(device->CreateShaderResourceView(environment.image.Get(), nullptr, environment.input.ReleaseAndGetAddressOf()), "Create the sky environment map's view");
      auto& bridge = bridge_api::Get(device.Get());
      environment.shared_map = compute::CreateSharedInput(&bridge, ENVIRONMENT_TEXELS, ENVIRONMENT_TEXELS, DXGI_FORMAT_R16G16B16A16_FLOAT, ENVIRONMENT_MIPS);
      environment.level = compute::CreateSharedInput(&bridge, ENVIRONMENT_LEVEL_TEXELS, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT);
      bridge_api::Check(device->CreateShaderResourceView(environment.level.texture.Get(), nullptr, environment.level_input.ReleaseAndGetAddressOf()), "Create the sky light's view");
      // Zero alpha until the first measurement.
      const D3D11_TEXTURE2D_DESC ground = {
          .Width = 1u,
          .Height = 1u,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
      };
      const std::array<uint16_t, 4> unmeasured = {};
      const D3D11_SUBRESOURCE_DATA ground_data = {.pSysMem = unmeasured.data(), .SysMemPitch = sizeof(unmeasured)};
      Microsoft::WRL::ComPtr<ID3D11Texture2D> ground_image;
      bridge_api::Check(device->CreateTexture2D(&ground, &ground_data, &ground_image), "Create the ground color");
      bridge_api::Check(device->CreateShaderResourceView(ground_image.Get(), nullptr, environment.ground_input.ReleaseAndGetAddressOf()), "Create the ground color's view");
      bridge_api::Check(device->CreateUnorderedAccessView(ground_image.Get(), nullptr, environment.ground_output.ReleaseAndGetAddressOf()), "Create the ground color's output");
      const D3D11_BUFFER_DESC pass_buffer = {.ByteWidth = 16u, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      bridge_api::Check(device->CreateBuffer(&pass_buffer, nullptr, environment.pass_constants.ReleaseAndGetAddressOf()), "Create the sky environment fill's constants");
      // Last, so its presence says the rest exists.
      bridge_api::Check(device->CreateUnorderedAccessView(environment.image.Get(), nullptr, environment.output.ReleaseAndGetAddressOf()), "Create the sky environment map's output");
    } catch (const std::exception& error) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::error, std::format("MgsvSky: could not create the sky environment map: {}", error.what()).c_str());
      }
      return;
    }
  }
  if (const uint32_t revision = rendering::live_shaders::Revision(); environment.shader == nullptr || environment.shader_revision != revision) {
    const auto code = rendering::live_shaders::Bytes("sky_environment", __sky_environment);
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &shader))) {
      environment.shader = std::move(shader);
    } else {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::error, "MgsvSky: could not create the sky environment shader.");
      }
    }
    // A replacement shader that fails keeps the one it would have replaced.
    environment.shader_revision = revision;
  }
  if (environment.shader == nullptr) return;
  const std::array<float, 4> pass_constants = {
      engine::sky_state::FogExposure(),
      engine::sky_state::Get().location == MOTHER_BASE_LOCATION ? SEA_LIGHT_HEIGHT : std::numeric_limits<float>::lowest(),
  };
  context->UpdateSubresource(environment.pass_constants.Get(), 0u, nullptr, pass_constants.data(), 0u, 0u);
  const std::array buffers = {
      draw_constants[0],
      draw_constants[1],
      draw_constants[2],
      environment.sky_constants[0].Get(),
      game_sky_light.Get(),
      draw_constants[3],
      draw_constants[4],
      environment.fog_constants[0].Get(),
      environment.fog_constants[1].Get(),
      environment.fog_constants[2].Get(),
      environment.fog_constants[3].Get(),
      environment.pass_constants.Get(),
  };
  context->CSSetConstantBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data());
  const std::array inputs = {cloud_inputs[0], cloud_inputs[1], cloud_inputs[2], tables[0].Get(), tables[1].Get(), tables[3].Get(), environment.ground_input.Get(), cloud_inputs[3], environment.change_input.Get()};
  context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  const std::array samplers = {linear_wrap, environment.linear_clamp.Get()};
  context->CSSetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
  const std::array outputs = {environment.output.Get(), environment.level.uav.Get()};
  context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
  context->CSSetShader(environment.shader.Get(), nullptr, 0u);
  context->Dispatch(ENVIRONMENT_TEXELS / 8u, ENVIRONMENT_TEXELS / 8u, 1u);
  const std::array<ID3D11UnorderedAccessView*, outputs.size()> no_outputs = {};
  context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
  context->GenerateMips(environment.input.Get());
  context->CopyResource(environment.shared_map.texture.Get(), environment.image.Get());
  ++environment.fills;
}

struct EnvironmentImages {
  Microsoft::WRL::ComPtr<ID3D12Resource> map;
  Microsoft::WRL::ComPtr<ID3D12Resource> level;
};

// Whether the map was filled since this reader's read before last, so a
// frame that misses the fill keeps it and a view without the sky drops it.
// The caller holds the environment's mutex.
inline bool ReadFresh(size_t reader) {
  auto& reads = environment.read_fills[reader];
  const bool fresh = environment.output != nullptr && environment.fills != reads[0];
  reads = {reads[1], environment.fills};
  return fresh;
}

// The map and its level texel for the reflections, once per frame; empty
// unless fresh (ReadFresh).
inline EnvironmentImages ReadEnvironment() {
  const std::unique_lock lock(environment.mutex);
  const bool fresh = ReadFresh(0u);
  static std::atomic<bool> reported_fresh = false;
  if (reported_fresh.exchange(fresh) != fresh) {
    reshade::log::message(reshade::log::level::info, fresh ? "MgsvSky: the reflections read the sky environment map." : "MgsvSky: the sky is not drawn; the reflections keep the game's environment light.");
  }
  if (!fresh) return {};
  return {.map = environment.shared_map.image.resource, .level = environment.level.image.resource};
}

struct SkyLight {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> level;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> ground;
};

// For the ambient light, once per frame; empty unless fresh (ReadFresh). The
// level texels, 1 to 12 of which hold the map's light in the game's sky light
// form (sky_environment.cs_5_0.hlsl), and where it writes the ground's color.
inline SkyLight ReadSkyLight() {
  const std::unique_lock lock(environment.mutex);
  const bool fresh = ReadFresh(1u);
  static std::atomic<bool> reported_fresh = false;
  if (reported_fresh.exchange(fresh) != fresh) {
    reshade::log::message(reshade::log::level::info, fresh ? "MgsvSky: the ambient light follows the physical sky." : "MgsvSky: the sky is not drawn; the ambient light keeps the game's sky light.");
  }
  if (!fresh) return {};
  return {.level = environment.level_input, .ground = environment.ground_output};
}

}  // namespace mgsv::sky

#endif  // RENODX_GAMES_MGSV_SKY_RUNTIME_HPP_
