// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_SKY_ENVIRONMENT_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_SKY_ENVIRONMENT_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <utility>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../engine/sky_state.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/live_shaders.hpp"
#include "game_light.hpp"
#include "state.hpp"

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
namespace mgsv::atmosphere::sky {

namespace bridge_api = rendering::d3d12_bridge;
namespace compute = rendering::d3d12_compute;

// ENVIRONMENT_TEXELS in sky_environment.cs_5_0.hlsl.
inline constexpr UINT ENVIRONMENT_TEXELS = 256u;
inline constexpr UINT ENVIRONMENT_MIPS = 9u;
// The level texel, the map's light, one 4x4 matrix per channel by rows, the
// ground's light, the light of the sea under Mother Base's platforms, and the
// change of the light on surfaces that face up and down.
inline constexpr UINT ENVIRONMENT_LEVEL_TEXELS = 17u;
inline constexpr UINT AMBIENT_CHANGE_TEXEL = 15u;
// The location ID of Mother Base, and the height below which its surfaces take
// the sea's light from below in place of the ground's: its main decks'.
inline constexpr uint16_t MOTHER_BASE_LOCATION = 50u;
inline constexpr float SEA_LIGHT_HEIGHT = 0.f;

struct Environment {
  std::mutex mutex;
  // Copied in the main view's sky draw list, ahead of the cloud draw's.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SKY_DRAW_RANGES.size()> sky_constants;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, ENVIRONMENT_MIPS> mip_uavs;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> mip0_source;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mip0_source_srv;
  Microsoft::WRL::ComPtr<ID3D11Buffer> prefilter_constants;
  rendering::live_shaders::ComputeShader prefilter_shader;
  // The map with its mips and the level texels, for D3D12; the level texels
  // also for D3D11.
  compute::SharedInput shared_map;
  compute::SharedInput level;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> level_input;
  // The scene's mean ground color, one texel, which the ambient light's pass
  // measures (lighting/indirect/compose/gtvbgi_add.cs_5_0.hlsl) and the fill
  // reads.
  rendering::d3d11_resources::Image ground;
  // The fog's constants for the map's far fog (sky_environment.cs_5_0.hlsl, b7
  // to b10): the fog draw's material and object, a terrain draw's object on a
  // map with terrain, and the fog passes'. The fog sets them at each fill of
  // its volume and empties them when Fog leaves Enhanced
  // (atmosphere/fog/volume.hpp).
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 4> fog_constants;
  // The fill's constants (EnvironmentPass in sky_environment.cs_5_0.hlsl).
  Microsoft::WRL::ComPtr<ID3D11Buffer> pass_constants;
  // The sky change map and its pass (sky_change.cs_5_0.hlsl).
  rendering::d3d11_resources::Image change;
  rendering::live_shaders::ComputeShader change_shader;
  // A CPU copy of the ambient change's two texels, and whether one is on its way.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> change_readback;
  bool change_pending = false;
  // Fills so far, and per reader (the reflections, the ambient light, the CPU)
  // the count at each of its last two reads.
  uint64_t fills = 0u;
  std::array<std::array<uint64_t, 2>, 3> read_fills = {};
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp;
  rendering::live_shaders::ComputeShader shader;
};
static Environment environment;

inline void DestroyEnvironment() {
  const std::unique_lock lock(environment.mutex);
  environment.sky_constants = {};
  environment.image.Reset();
  environment.input.Reset();
  environment.mip_uavs = {};
  environment.mip0_source.Reset();
  environment.mip0_source_srv.Reset();
  environment.prefilter_constants.Reset();
  environment.prefilter_shader = {};
  environment.shared_map = {};
  environment.level = {};
  environment.level_input.Reset();
  environment.ground = {};
  environment.fog_constants = {};
  environment.pass_constants.Reset();
  environment.linear_clamp.Reset();
  environment.change = {};
  environment.change_shader = {};
  environment.change_readback.Reset();
  environment.change_pending = false;
  environment.shader = {};
}

// The sampler of the environment's passes, made in the first main view sky
// draw of either kind. The caller holds the environment's mutex.
inline void CreateLinearClamp(ID3D11Device* device) {
  if (environment.linear_clamp != nullptr) return;
  rendering::d3d11_resources::CreateSampler(device, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, &environment.linear_clamp);
}

// Fills the environment map in the cloud draw's command list, on each
// execution, from that draw's constants (scene, material, object), the sun
// draw's (scene, light), the fog's and the cloud draw's inputs (two noise
// textures, the fog volume and the clouds' shadow map) and the sky change map.
// The fog-only sky draw's list fills it from that draw's scene and fog volume,
// with the clouds' constants, noise textures and shadow map null.
// cloud_sun_share is the share of the sun's or moon's light in the cloud draw's
// constants. The caller saves and restores the compute state. Without the
// tables or the sky draw's material the map keeps what it holds.
inline void FillEnvironment(ID3D11DeviceContext* context, std::span<ID3D11Buffer* const, 5> draw_constants,
                            std::span<ID3D11ShaderResourceView* const, 4> cloud_inputs, ID3D11SamplerState* linear_wrap, float cloud_sun_share) {
  BoundViews tables;
  {
    const std::shared_lock lock(published.mutex);
    tables = published.views;
  }
  if (tables[0] == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11Buffer> game_sky_light;
  {
    const std::shared_lock lock(game_light.mutex);
    game_sky_light = game_light.buffer;
  }
  const std::unique_lock lock(environment.mutex);
  // Both from the main view's sky draw.
  if (environment.sky_constants[0] == nullptr || environment.linear_clamp == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (environment.mip_uavs[0] == nullptr) {
    try {
      const D3D11_TEXTURE2D_DESC map = {
          .Width = ENVIRONMENT_TEXELS,
          .Height = ENVIRONMENT_TEXELS,
          .MipLevels = ENVIRONMENT_MIPS,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
          .MiscFlags = 0u,
      };
      bridge_api::Check(device->CreateTexture2D(&map, nullptr, environment.image.ReleaseAndGetAddressOf()), "Create the sky environment map");
      bridge_api::Check(device->CreateShaderResourceView(environment.image.Get(), nullptr, environment.input.ReleaseAndGetAddressOf()), "Create the sky environment map's view");
      const D3D11_TEXTURE2D_DESC mip0_desc = {
          .Width = ENVIRONMENT_TEXELS,
          .Height = ENVIRONMENT_TEXELS,
          .MipLevels = 1u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE,
      };
      bridge_api::Check(device->CreateTexture2D(&mip0_desc, nullptr, environment.mip0_source.ReleaseAndGetAddressOf()), "Create the sky prefilter source");
      bridge_api::Check(device->CreateShaderResourceView(environment.mip0_source.Get(), nullptr, environment.mip0_source_srv.ReleaseAndGetAddressOf()), "Create the sky prefilter source view");
      const D3D11_BUFFER_DESC prefilter_buffer = {.ByteWidth = 16u, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      bridge_api::Check(device->CreateBuffer(&prefilter_buffer, nullptr, environment.prefilter_constants.ReleaseAndGetAddressOf()), "Create the sky prefilter constants");
      auto& bridge = bridge_api::Get(device.Get());
      environment.shared_map = compute::CreateSharedInput(&bridge, ENVIRONMENT_TEXELS, ENVIRONMENT_TEXELS, DXGI_FORMAT_R16G16B16A16_FLOAT, ENVIRONMENT_MIPS);
      environment.level = compute::CreateSharedInput(&bridge, ENVIRONMENT_LEVEL_TEXELS, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT);
      bridge_api::Check(device->CreateShaderResourceView(environment.level.texture.Get(), nullptr, environment.level_input.ReleaseAndGetAddressOf()), "Create the sky light's view");
      // Zero alpha until the first measurement.
      const std::array<uint16_t, 4> unmeasured = {};
      const D3D11_SUBRESOURCE_DATA ground = {.pSysMem = unmeasured.data(), .SysMemPitch = sizeof(unmeasured)};
      if (!rendering::d3d11_resources::CreateImage(device.Get(), 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, &environment.ground, &ground)) throw std::runtime_error("Create the ground color");
      const D3D11_BUFFER_DESC pass_buffer = {.ByteWidth = 16u, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      bridge_api::Check(device->CreateBuffer(&pass_buffer, nullptr, environment.pass_constants.ReleaseAndGetAddressOf()), "Create the sky environment fill's constants");
      for (UINT mip = 1u; mip < ENVIRONMENT_MIPS; ++mip) {
        const D3D11_UNORDERED_ACCESS_VIEW_DESC mip_uav_desc = {
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
            .Texture2D = {.MipSlice = mip},
        };
        bridge_api::Check(device->CreateUnorderedAccessView(environment.image.Get(), &mip_uav_desc, environment.mip_uavs[mip].ReleaseAndGetAddressOf()), "Create a sky environment mip UAV");
      }
      // Last, so its presence says the rest exists.
      const D3D11_UNORDERED_ACCESS_VIEW_DESC mip0_uav_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
          .Texture2D = {.MipSlice = 0u},
      };
      bridge_api::Check(device->CreateUnorderedAccessView(environment.image.Get(), &mip0_uav_desc, environment.mip_uavs[0].ReleaseAndGetAddressOf()), "Create the sky environment map's output");
    } catch (const std::exception& error) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::error, std::format("MgsvSky: could not create the sky environment map: {}", error.what()).c_str());
      }
      return;
    }
  }
  rendering::live_shaders::Update(device.Get(), "sky_environment", __sky_environment, &environment.shader);
  rendering::live_shaders::Update(device.Get(), "sky_environment_prefilter", __sky_environment_prefilter, &environment.prefilter_shader);
  if (environment.shader.shader == nullptr || environment.prefilter_shader.shader == nullptr) return;
  std::array<float, 4> pass_constants = {
      engine::sky_state::FogExposure(),
      engine::sky_state::Get().location == MOTHER_BASE_LOCATION ? SEA_LIGHT_HEIGHT : std::numeric_limits<float>::lowest(),
      cloud_sun_share,
      1.f,
  };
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
  const std::array inputs = {cloud_inputs[0], cloud_inputs[1], cloud_inputs[2], tables[0].Get(), tables[1].Get(), tables[3].Get(), environment.ground.input.Get(), cloud_inputs[3], environment.change.input.Get()};
  context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  const std::array samplers = {linear_wrap, environment.linear_clamp.Get()};
  context->CSSetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
  const std::array outputs = {environment.mip_uavs[0].Get(), environment.level.uav.Get()};
  context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
  context->CSSetShader(environment.shader.shader.Get(), nullptr, 0u);
  // First reduce the level texels (including ground radiance texel 13) in one
  // group so the octahedral fill below has no cross-threadgroup UAV race.
  context->UpdateSubresource(environment.pass_constants.Get(), 0u, nullptr, pass_constants.data(), 0u, 0u);
  context->Dispatch(1u, 1u, 1u);
  pass_constants[3] = 0.f;
  context->UpdateSubresource(environment.pass_constants.Get(), 0u, nullptr, pass_constants.data(), 0u, 0u);
  context->Dispatch(ENVIRONMENT_TEXELS / 8u, ENVIRONMENT_TEXELS / 8u, 1u);
  const std::array<ID3D11UnorderedAccessView*, outputs.size()> no_outputs = {};
  context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
  context->CopySubresourceRegion(environment.mip0_source.Get(), 0u, 0u, 0u, 0u, environment.image.Get(), 0u, nullptr);
  struct PrefilterConstants {
    uint32_t mip_size;
    float alpha;
    uint32_t mip_level;
    float padding;
  };
  ID3D11ShaderResourceView* prefilter_src = environment.mip0_source_srv.Get();
  ID3D11Buffer* prefilter_cb = environment.prefilter_constants.Get();
  ID3D11SamplerState* prefilter_sampler = environment.linear_clamp.Get();
  context->CSSetShader(environment.prefilter_shader.shader.Get(), nullptr, 0u);
  context->CSSetConstantBuffers(0u, 1u, &prefilter_cb);
  context->CSSetShaderResources(0u, 1u, &prefilter_src);
  context->CSSetSamplers(0u, 1u, &prefilter_sampler);
  for (UINT mip = 1u; mip < ENVIRONMENT_MIPS; ++mip) {
    const uint32_t mip_size = ENVIRONMENT_TEXELS >> mip;
    const PrefilterConstants constants = {
        .mip_size = mip_size,
        .alpha = std::min(std::exp2(static_cast<float>(mip) - 6.f), 1.f),
        .mip_level = mip,
        .padding = 0.f,
    };
    context->UpdateSubresource(environment.prefilter_constants.Get(), 0u, nullptr, &constants, 0u, 0u);
    ID3D11UnorderedAccessView* mip_uav = environment.mip_uavs[mip].Get();
    context->CSSetUnorderedAccessViews(0u, 1u, &mip_uav, nullptr);
    context->Dispatch((mip_size + 7u) / 8u, (mip_size + 7u) / 8u, 1u);
  }
  ID3D11UnorderedAccessView* null_uav = nullptr;
  ID3D11ShaderResourceView* null_srv = nullptr;
  context->CSSetUnorderedAccessViews(0u, 1u, &null_uav, nullptr);
  context->CSSetShaderResources(0u, 1u, &null_srv);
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
  const bool fresh = environment.mip_uavs[0] != nullptr && environment.fills != reads[0];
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

// The map and its level texels for D3D11 draws, once filled while the sky draws
// show the physical sky; else null.
struct EnvironmentInputs {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> map;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> level;
};

inline EnvironmentInputs GetEnvironmentInputs() {
  if (!engine::sky_state::physical_sky_drawn.load(std::memory_order_acquire)) return {};
  const std::unique_lock lock(environment.mutex);
  if (environment.fills == 0u) return {};
  return {.map = environment.input, .level = environment.level_input};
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
  return {.level = environment.level_input, .ground = environment.ground.output};
}

// Called at each Present. The engine lights what it draws forward from the CPU,
// so the change of its ambient light is read back, a few frames late, while the
// ambient light follows the sky (ReadFresh); without a sky there is none.
inline void UpdateForwardAmbientLight(ID3D11DeviceContext* context) {
  const std::unique_lock lock(environment.mutex);
  if (!ReadFresh(2u) || !engine::sky_state::physical_sky_drawn.load(std::memory_order_acquire) || !engine::sky_state::ambient_follows_sky.load(std::memory_order_acquire)) {
    environment.change_pending = false;
    engine::sky_state::SetAmbientChange({});
    return;
  }
  if (environment.change_readback == nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const D3D11_TEXTURE2D_DESC readback = {
        .Width = 2u,
        .Height = 1u,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    if (FAILED(device->CreateTexture2D(&readback, nullptr, &environment.change_readback))) return;
  }
  if (environment.change_pending) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(environment.change_readback.Get(), 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) return;
    std::array<std::array<float, 4>, 2> texels;
    std::memcpy(texels.data(), mapped.pData, sizeof(texels));
    context->Unmap(environment.change_readback.Get(), 0u);
    const auto& [up, down] = texels;
    engine::sky_state::SetAmbientChange({.up = {up[0], up[1], up[2]}, .down = {down[0], down[1], down[2]}});
  }
  const D3D11_BOX box = {.left = AMBIENT_CHANGE_TEXEL, .top = 0u, .front = 0u, .right = AMBIENT_CHANGE_TEXEL + 2u, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(environment.change_readback.Get(), 0u, 0u, 0u, 0u, environment.level.texture.Get(), 0u, &box);
  environment.change_pending = true;
}

}  // namespace mgsv::atmosphere::sky

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_SKY_ENVIRONMENT_HPP_
