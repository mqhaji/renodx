// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_TEXTURE_MAPS_HPP_
#define RENODX_GAMES_MGSV_RENDERING_TEXTURE_MAPS_HPP_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "d3d11_resources.hpp"
#include "d3d11_state.hpp"
#include "live_shaders.hpp"

// What a compute pass makes once from one of the game's textures for the draws that read
// it. A map is kept with its texture as private data, so it lives as long.
namespace mgsv::rendering::texture_maps {

enum TextureMap : uint8_t {
  // Where a cube shows sky (lighting/reflections/cube_sky.cs_5_0.hlsl).
  CUBE_SKY,
  // The same for a cube whose view decodes sRGB. Find chooses between the two.
  SRGB_CUBE_SKY,
  // What a normal map's levels lose (water/river_ripple_loss.cs_5_0.hlsl).
  RIPPLE_LOSS,
  TEXTURE_MAPS,
};

struct Definition {
  GUID guid;
  const char* shader_name;
  std::span<const uint8_t> shader;
  const char* failure;
};

inline constexpr std::array<Definition, TEXTURE_MAPS> DEFINITIONS = {{
    {
        .guid = {.Data1 = 0x7c2e9b14, .Data2 = 0x5a3d, .Data3 = 0x4e61, .Data4 = {0x8f, 0x07, 0xb2, 0x4c, 0x91, 0xd6, 0x3a, 0x58}},
        .shader_name = "cube_sky",
        .shader = __cube_sky,
        .failure = "MgsvTextureMaps: could not mark where a river's cube shows sky; rivers keep the game's cube where rays miss.",
    },
    {
        .guid = {.Data1 = 0x51b80c3e, .Data2 = 0x0d97, .Data3 = 0x4a26, .Data4 = {0xb1, 0x6a, 0x3d, 0xe5, 0x70, 0x18, 0xc4, 0x9f}},
        .shader_name = "cube_sky_srgb",
        .shader = __cube_sky_srgb,
        .failure = "MgsvTextureMaps: could not mark where a glass cube shows sky; glass keeps the game's cube.",
    },
    {
        .guid = {.Data1 = 0x2f61d0a8, .Data2 = 0x93c7, .Data3 = 0x4b1f, .Data4 = {0xa5, 0x3e, 0x6d, 0x08, 0xf4, 0x7b, 0x21, 0xc9}},
        .shader_name = "river_ripple_loss",
        .shader = __river_ripple_loss,
        .failure = "MgsvTextureMaps: could not measure a river's normal map; far ripples do not blur its reflections.",
    },
}};

// Texels along a side of a cube's sky (cube_sky.cs_5_0.hlsl); its seven levels end at one
// texel (CUBE_SKY_LAST_LEVEL in lighting/reflections/area_cube.hlsli).
inline constexpr UINT CUBE_SKY_TEXELS = 64u;

struct State {
  std::shared_mutex mutex;
  // The textures the draws found without their map, for the next Present.
  std::array<std::vector<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>>, TEXTURE_MAPS> unmapped;
  std::array<live_shaders::ComputeShader, TEXTURE_MAPS> shaders;
  std::array<bool, TEXTURE_MAPS> failed = {};
  Microsoft::WRL::ComPtr<ID3D11SamplerState> point_clamp;
};
inline State state;

inline void Destroy() {
  const std::unique_lock lock(state.mutex);
  state.unmapped = {};
  state.shaders = {};
  state.failed = {};
  state.point_clamp.Reset();
}

// The map of the texture a draw reads at slot, or null until it is made, at the next
// Present.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> Find(ID3D11DeviceContext* context, UINT slot, TextureMap map) {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source;
  context->PSGetShaderResources(slot, 1u, &source);
  if (source == nullptr) return nullptr;
  if (map == CUBE_SKY) {
    D3D11_SHADER_RESOURCE_VIEW_DESC view;
    source->GetDesc(&view);
    const auto format = static_cast<reshade::api::format>(view.Format);
    if (reshade::api::format_to_default_typed(format, 0) != format) {
      map = SRGB_CUBE_SKY;
    }
  }
  Microsoft::WRL::ComPtr<ID3D11Resource> texture;
  source->GetResource(&texture);
  Microsoft::WRL::ComPtr<IUnknown> made;
  UINT bytes = sizeof(IUnknown*);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  if (SUCCEEDED(texture->GetPrivateData(DEFINITIONS[map].guid, &bytes, made.GetAddressOf()))) {
    made.As(&input);
    return input;
  }
  const std::unique_lock lock(state.mutex);
  auto& unmapped = state.unmapped[map];
  if (!state.failed[map] && std::ranges::find(unmapped, source) == unmapped.end()) {
    unmapped.push_back(std::move(source));
  }
  return nullptr;
}

// Makes the maps of the textures the draws found without one, once per texture, in the
// immediate context at Present: a list the game executes again would make them again.
inline void MakeMissing(reshade::api::command_list* cmd_list) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const std::unique_lock lock(state.mutex);
  if (std::ranges::all_of(state.unmapped, [](const auto& sources) { return sources.empty(); })) return;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (state.point_clamp == nullptr) {
    const bool failed = !d3d11_resources::CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, &state.point_clamp);
    state.failed[CUBE_SKY] = failed;
    state.failed[SRGB_CUBE_SKY] = failed;
  }
  const auto saved = d3d11_compute_state::Capture(cmd_list);
  context->CSSetSamplers(0u, 1u, state.point_clamp.GetAddressOf());
  for (size_t map = 0u; map < TEXTURE_MAPS; ++map) {
    const auto sources = std::exchange(state.unmapped[map], {});
    if (sources.empty()) continue;
    const auto& definition = DEFINITIONS[map];
    live_shaders::Update(device.Get(), definition.shader_name, definition.shader, &state.shaders[map]);
    state.failed[map] = state.failed[map] || state.shaders[map].shader == nullptr;
    context->CSSetShader(state.shaders[map].shader.Get(), nullptr, 0u);
    for (const auto& source : sources) {
      if (state.failed[map]) break;
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      source->GetResource(&resource);
      // A draw recorded before the texture's map was made asked for it again.
      UINT bytes = 0u;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      if (SUCCEEDED(resource->GetPrivateData(definition.guid, &bytes, nullptr)) && bytes != 0u) continue;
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
      if (map != RIPPLE_LOSS) {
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
      state.failed[map] = FAILED(device->CreateTexture2D(&description, nullptr, &made))
                          || FAILED(device->CreateShaderResourceView(made.Get(), nullptr, &input))
                          || FAILED(device->CreateUnorderedAccessView(made.Get(), nullptr, &output));
      if (state.failed[map]) break;
      context->CSSetShaderResources(0u, 1u, source.GetAddressOf());
      context->CSSetUnorderedAccessViews(0u, 1u, output.GetAddressOf(), nullptr);
      context->Dispatch(groups[0], groups[1], groups[2]);
      ID3D11UnorderedAccessView* const no_output = nullptr;
      context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
      if (map != RIPPLE_LOSS) {
        context->GenerateMips(input.Get());
      }
      resource->SetPrivateDataInterface(definition.guid, input.Get());
    }
    if (state.failed[map]) {
      reshade::log::message(reshade::log::level::error, definition.failure);
    }
  }
  d3d11_compute_state::Restore(cmd_list, saved);
}

}  // namespace mgsv::rendering::texture_maps

#endif  // RENODX_GAMES_MGSV_RENDERING_TEXTURE_MAPS_HPP_
