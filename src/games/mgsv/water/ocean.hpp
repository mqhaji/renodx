// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_OCEAN_HPP_
#define RENODX_GAMES_MGSV_WATER_OCEAN_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../engine/frame_state.hpp"
#include "../engine/render_targets.hpp"
#include "../engine/views.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "panorama.hpp"
#include "state.hpp"

// The game's Fourier ocean. Its ports (ocean.hlsli) replace the game's shaders in
// every view.
namespace mgsv::water {

struct OceanShader {
  // The port's hash, then its twin's.
  std::array<uint32_t, 2> hashes;
  std::span<const uint8_t> code;
  bool reads_scene_depth = false;
};

inline constexpr auto OCEAN_SHADERS = std::to_array<OceanShader>({
    {.hashes = {0x1A96649Eu, 0xBA3880D3u}, .code = __0x1A96649E, .reads_scene_depth = true},  // Primitive_TppFourierOceanHQ
    {.hashes = {0x42D27394u, 0xE2A104C7u}, .code = __0x42D27394, .reads_scene_depth = true},  // Primitive_TppFourierOceanLQ
    {.hashes = {0xEBCBED4Eu, 0xE4387947u}, .code = __0xEBCBED4E},                             // Primitive_TppFourierOceanFill
});

// Texels along a side of the structures' shadow on the sea
// (panorama_shadow.cs_5_0.hlsl): SEA_SHADOW_TEXELS in panorama.hlsli.
inline constexpr UINT SEA_SHADOW_TEXELS = 1024u;

// On Enhanced the ocean ports read the added inputs in every view, so each
// draw binds them: none outside the presented main view, which keeps the
// game's sea there (ocean.hlsli), and in it the light's and the structures'
// shadow, which a list's first ocean draws for a view build find for the
// hundreds that follow. reads_scene_depth: whether the draw's shader does; the
// far sea's does not.
inline bool OnOceanDraw(reshade::api::command_list* cmd_list, bool reads_scene_depth) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* list_state = cmd_list->get_private_data<ListState>();
  const auto owner = engine::views::GetScope().owner;
  const bool presented_main_view = list_state != nullptr && engine::views::IsPresentedMainView(owner);
  // Record ocean reverse-Z depth whenever reconstruction is on, even on
  // Vanilla Water, so upscalers and frame generation do not see depth 0.0.
  if (presented_main_view && reconstruction::state::IsEnabled()) {
    if (list_state->ocean_record_scene != owner.scene) {
      list_state->ocean_record_scene = owner.scene;
      list_state->ocean_record_output.Reset();
      Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
      context->OMGetRenderTargets(1u, &target, nullptr);
      if (target != nullptr) {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        target->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(resource.As(&texture))) {
          D3D11_TEXTURE2D_DESC description = {};
          texture->GetDesc(&description);
          Microsoft::WRL::ComPtr<ID3D11Device> device;
          context->GetDevice(&device);
          list_state->ocean_record_output = EnsureSurfaceRecord(device.Get(), context, description.Width, description.Height, false);
        }
      }
    }
    BindSurfaceRecord(context, list_state->ocean_record_output.Get());
  }
  if (!enhanced.load(std::memory_order_acquire)) return true;
  if (!presented_main_view) {
    BindAddedInputs(context, {});
    return true;
  }
  if (list_state->ocean_scene != owner.scene) {
    list_state->ocean_scene = owner.scene;
    list_state->ocean_inputs = LightInputs();
  }
  // The sea reads the shadow, reflection pyramid, and deck map only where it
  // reflects the sky environment map. The engine copied the scene before the
  // reflections, so the copy holds it as it is behind the sea.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fog_volume;
  if (reads_scene_depth && list_state->ocean_panorama_scene != owner.scene && list_state->ocean_inputs[SKY_ENVIRONMENT] != nullptr) {
    context->PSGetShaderResources(SCENE_DEPTH_SLOT, 1u, &scene_depth);
    context->PSGetShaderResources(12u, 1u, &fog_volume);
    scene_copy = engine::render_targets::ReadFrameImages()[static_cast<size_t>(engine::render_targets::FrameTarget::TEMPORARY_OUTPUT)].shader_view;
  }
  if (scene_depth != nullptr && scene_copy != nullptr) {
    list_state->ocean_panorama_scene = owner.scene;
    const auto compute_state = rendering::d3d11_compute_state::Capture(cmd_list);
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_TEXTURE2D_DESC depth_description = {};
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    scene_depth->GetResource(&depth_resource);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    if (SUCCEEDED(depth_resource.As(&depth_texture))) {
      depth_texture->GetDesc(&depth_description);
    }
    const auto linear_clamp = EnsureLinearClampSampler(device.Get());
    if (linear_clamp != nullptr) {
      context->CSSetSamplers(11u, 1u, linear_clamp.GetAddressOf());
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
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
    }
    if (depth_description.Width > 0u && depth_description.Height > 0u) {
      list_state->ocean_inputs[DEPTH_PYRAMID] = BuildDepthPyramid(context, scene_depth.Get(), depth_description.Width, depth_description.Height);
      // Build half-res confidence-weighted prefiltered HDR reflection pyramid.
      const UINT refl_width = std::max(depth_description.Width >> 1u, 1u);
      const UINT refl_height = std::max(depth_description.Height >> 1u, 1u);
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> refl_input;
      OceanReflectionInputs refl_level_inputs;
      OceanReflectionOutputs refl_level_outputs;
      Microsoft::WRL::ComPtr<ID3D11ComputeShader> refl_shader;
      {
        const std::unique_lock lock(state.mutex);
        const bool keeps_state = enhanced.load(std::memory_order_acquire);
        if (keeps_state && (state.ocean_refl_width != refl_width || state.ocean_refl_height != refl_height)) {
          state.ocean_refl_width = refl_width;
          state.ocean_refl_height = refl_height;
          state.ocean_refl_input.Reset();
          state.ocean_refl_level_inputs = {};
          state.ocean_refl_level_outputs = {};
          state.ocean_refl_failed = false;
          const UINT mips = std::clamp(static_cast<UINT>(std::bit_width(std::max(refl_width, refl_height))), 1u, OCEAN_REFLECTION_MIPS);
          const D3D11_TEXTURE2D_DESC refl_desc = {
              .Width = refl_width,
              .Height = refl_height,
              .MipLevels = mips,
              .ArraySize = 1u,
              .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
          };
          Microsoft::WRL::ComPtr<ID3D11Texture2D> refl_tex;
          bool failed = FAILED(device->CreateTexture2D(&refl_desc, nullptr, &refl_tex))
                        || FAILED(device->CreateShaderResourceView(refl_tex.Get(), nullptr, &state.ocean_refl_input));
          for (UINT level = 0u; level < mips && !failed; ++level) {
            const D3D11_SHADER_RESOURCE_VIEW_DESC level_input = {
                .Format = refl_desc.Format,
                .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
                .Texture2D = {.MostDetailedMip = level, .MipLevels = 1u},
            };
            const D3D11_UNORDERED_ACCESS_VIEW_DESC level_output = {
                .Format = refl_desc.Format,
                .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
                .Texture2D = {.MipSlice = level},
            };
            failed = FAILED(device->CreateShaderResourceView(refl_tex.Get(), &level_input, &state.ocean_refl_level_inputs[level]))
                     || FAILED(device->CreateUnorderedAccessView(refl_tex.Get(), &level_output, &state.ocean_refl_level_outputs[level]));
          }
          if (failed) {
            state.ocean_refl_input.Reset();
            state.ocean_refl_level_inputs = {};
            state.ocean_refl_level_outputs = {};
            state.ocean_refl_failed = true;
            reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the ocean reflection pyramid; sea reflects only the sky.");
          }
        }
        if (keeps_state && !state.ocean_refl_failed) {
          rendering::live_shaders::Update(device.Get(), "ocean_reflection_mips", __ocean_reflection_mips, &state.ocean_refl_shader);
          refl_input = state.ocean_refl_input;
          refl_level_inputs = state.ocean_refl_level_inputs;
          refl_level_outputs = state.ocean_refl_level_outputs;
          refl_shader = state.ocean_refl_shader.shader;
        }
      }
      if (refl_input != nullptr && refl_shader != nullptr) {
        ID3D11UnorderedAccessView* const no_output = nullptr;
        context->CSSetShader(refl_shader.Get(), nullptr, 0u);
        for (UINT level = 0u; level < refl_level_outputs.size() && refl_level_outputs[level] != nullptr; ++level) {
          const std::array<ID3D11ShaderResourceView*, 4> level_sources = {
              (level == 0u ? scene_copy.Get() : nullptr),
              (level == 0u ? scene_depth.Get() : nullptr),
              (level == 0u ? fog_volume.Get() : nullptr),
              (level == 0u ? nullptr : refl_level_inputs[level - 1u].Get()),
          };
          context->CSSetShaderResources(0u, static_cast<UINT>(level_sources.size()), level_sources.data());
          context->CSSetUnorderedAccessViews(0u, 1u, refl_level_outputs[level].GetAddressOf(), nullptr);
          const UINT width = std::max(refl_width >> level, 1u);
          const UINT height = std::max(refl_height >> level, 1u);
          context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
          context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
        }
        list_state->ocean_inputs[OCEAN_REFLECTION_PYRAMID] = std::move(refl_input);
      }

      // Update world-space XZ overhead deck height map for stable under-deck sky occlusion.
      Microsoft::WRL::ComPtr<ID3D11Texture2D> deck_kept;
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> deck_input;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> deck_updated;
      Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> deck_output;
      PanoramaImage deck_origin;
      Microsoft::WRL::ComPtr<ID3D11ComputeShader> deck_shader;
      const uint64_t cut_generation = engine::frame_state::Get().cut_generation;
      {
        const std::unique_lock lock(state.mutex);
        const bool keeps_state = enhanced.load(std::memory_order_acquire);
        if (keeps_state && state.ocean_deck_input == nullptr && !state.ocean_deck_failed) {
          const std::vector<uint8_t> zeros(static_cast<size_t>(OCEAN_DECK_MAP_TEXELS) * OCEAN_DECK_MAP_TEXELS * sizeof(UINT));
          const D3D11_SUBRESOURCE_DATA empty_data = {.pSysMem = zeros.data(), .SysMemPitch = OCEAN_DECK_MAP_TEXELS * sizeof(UINT)};
          const D3D11_TEXTURE2D_DESC deck_desc = {
              .Width = OCEAN_DECK_MAP_TEXELS,
              .Height = OCEAN_DECK_MAP_TEXELS,
              .MipLevels = 1u,
              .ArraySize = 1u,
              .Format = DXGI_FORMAT_R32_TYPELESS,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
          };
          const D3D11_SHADER_RESOURCE_VIEW_DESC deck_srv = {
              .Format = DXGI_FORMAT_R32_FLOAT,
              .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
              .Texture2D = {.MipLevels = 1u},
          };
          const D3D11_UNORDERED_ACCESS_VIEW_DESC deck_uav = {
              .Format = DXGI_FORMAT_R32_UINT,
              .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
          };
          const std::array<float, 4> origin_zero = {};
          const D3D11_SUBRESOURCE_DATA origin_data = {.pSysMem = origin_zero.data(), .SysMemPitch = sizeof(origin_zero)};
          const D3D11_TEXTURE2D_DESC origin_desc = {
              .Width = 1u,
              .Height = 1u,
              .MipLevels = 1u,
              .ArraySize = 1u,
              .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
          };
          state.ocean_deck_failed = FAILED(device->CreateTexture2D(&deck_desc, &empty_data, &state.ocean_deck_kept))
                                    || FAILED(device->CreateShaderResourceView(state.ocean_deck_kept.Get(), &deck_srv, &state.ocean_deck_input))
                                    || FAILED(device->CreateTexture2D(&deck_desc, &empty_data, &state.ocean_deck_updated))
                                    || FAILED(device->CreateUnorderedAccessView(state.ocean_deck_updated.Get(), &deck_uav, &state.ocean_deck_output))
                                    || FAILED(device->CreateTexture2D(&origin_desc, &origin_data, &state.ocean_deck_origin.kept))
                                    || FAILED(device->CreateShaderResourceView(state.ocean_deck_origin.kept.Get(), nullptr, &state.ocean_deck_origin.input))
                                    || FAILED(device->CreateTexture2D(&origin_desc, &origin_data, &state.ocean_deck_origin.updated))
                                    || FAILED(device->CreateUnorderedAccessView(state.ocean_deck_origin.updated.Get(), nullptr, &state.ocean_deck_origin.output));
          if (state.ocean_deck_failed) {
            state.ocean_deck_kept.Reset();
            state.ocean_deck_input.Reset();
            state.ocean_deck_updated.Reset();
            state.ocean_deck_output.Reset();
            state.ocean_deck_origin = {};
            reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the ocean deck occlusion map.");
          } else {
            state.ocean_deck_clear_cut_generation = cut_generation;
          }
        }
        if (keeps_state && !state.ocean_deck_failed) {
          rendering::live_shaders::Update(device.Get(), "ocean_deck_map", __ocean_deck_map, &state.ocean_deck_shader);
          deck_kept = state.ocean_deck_kept;
          deck_input = state.ocean_deck_input;
          deck_updated = state.ocean_deck_updated;
          deck_output = state.ocean_deck_output;
          deck_origin = state.ocean_deck_origin;
          deck_shader = state.ocean_deck_shader.shader;
        }
      }
      if (deck_input != nullptr && deck_shader != nullptr) {
        const auto object_motion = reconstruction::state::IsEnabled()
                                       ? engine::render_targets::ReadFrameImages()[static_cast<size_t>(engine::render_targets::FrameTarget::OBJECT_VELOCITY)].shader_view
                                       : Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>();
        const std::array<ID3D11UnorderedAccessView*, 2> deck_outputs = {deck_output.Get(), deck_origin.output.Get()};
        const std::array<ID3D11ShaderResourceView*, 4> shift_sources = {deck_input.Get(), nullptr, nullptr, deck_origin.input.Get()};
        context->CSSetShader(deck_shader.Get(), nullptr, 0u);
        context->CSSetShaderResources(0u, static_cast<UINT>(shift_sources.size()), shift_sources.data());
        context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(deck_outputs.size()), deck_outputs.data(), nullptr);
        context->Dispatch(OCEAN_DECK_MAP_TEXELS / 8u, OCEAN_DECK_MAP_TEXELS / 8u, 1u);

        const std::array<ID3D11ShaderResourceView*, 4> stamp_sources = {nullptr, scene_depth.Get(), object_motion.Get(), nullptr};
        context->CSSetShaderResources(0u, static_cast<UINT>(stamp_sources.size()), stamp_sources.data());
        const UINT sub_w = (depth_description.Width + 3u) / 4u;
        const UINT sub_h = (depth_description.Height + 3u) / 4u;
        context->Dispatch((sub_w + 7u) / 8u, (sub_h + 7u) / 8u, 1u);

        const std::array<ID3D11UnorderedAccessView*, 2> no_outputs = {};
        context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
        context->CopyResource(deck_kept.Get(), deck_updated.Get());
        context->CopyResource(deck_origin.kept.Get(), deck_origin.updated.Get());
        list_state->ocean_inputs[OCEAN_DECK_MAP] = std::move(deck_input);
      }
    }

    const auto panorama = UpdatePanorama(context, scene_depth.Get(), scene_copy.Get(), list_state->ocean_inputs[SKY_LEVEL].Get(), fog_volume.Get());
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sea_shadow_input;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> sea_shadow_output;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> sea_shadow_shader;
    if (panorama != nullptr) {
      const std::unique_lock lock(state.mutex);
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      // Setting Water to Vanilla since the check above has released the state.
      const bool keeps_state = enhanced.load(std::memory_order_acquire);
      if (keeps_state && state.sea_shadow_input == nullptr && !state.sea_shadow_failed) {
        // Written as integers, which atomic writes need, and read as the floats
        // whose bits they are.
        const D3D11_TEXTURE2D_DESC sea_shadow_description = {
            .Width = SEA_SHADOW_TEXELS,
            .Height = SEA_SHADOW_TEXELS,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R32_TYPELESS,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
        };
        const D3D11_SHADER_RESOURCE_VIEW_DESC sea_shadow_input_description = {.Format = DXGI_FORMAT_R32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MipLevels = 1u}};
        const D3D11_UNORDERED_ACCESS_VIEW_DESC sea_shadow_output_description = {.Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> sea_shadow;
        state.sea_shadow_failed = FAILED(device->CreateTexture2D(&sea_shadow_description, nullptr, &sea_shadow))
                                  || FAILED(device->CreateShaderResourceView(sea_shadow.Get(), &sea_shadow_input_description, &state.sea_shadow_input))
                                  || FAILED(device->CreateUnorderedAccessView(sea_shadow.Get(), &sea_shadow_output_description, &state.sea_shadow_output));
        if (state.sea_shadow_failed) {
          state.sea_shadow_input.Reset();
          state.sea_shadow_output.Reset();
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the structures' shadow on the sea; far platforms cast none on it.");
        }
      }
      if (keeps_state) {
        rendering::live_shaders::Update(device.Get(), "panorama_shadow", __panorama_shadow, &state.sea_shadow_shader);
      }
      sea_shadow_input = state.sea_shadow_input;
      sea_shadow_output = state.sea_shadow_output;
      sea_shadow_shader = state.sea_shadow_shader.shader;
    }
    if (sea_shadow_input != nullptr && sea_shadow_shader != nullptr) {
      const std::array<UINT, 4> nothing_in_the_way = {};
      context->ClearUnorderedAccessViewUint(sea_shadow_output.Get(), nothing_in_the_way.data());
      context->CSSetShader(sea_shadow_shader.Get(), nullptr, 0u);
      context->CSSetShaderResources(0u, 1u, panorama.GetAddressOf());
      context->CSSetUnorderedAccessViews(0u, 1u, sea_shadow_output.GetAddressOf(), nullptr);
      context->Dispatch(PANORAMA_TEXELS / 8u, PANORAMA_TEXELS / 8u, 1u);
      ID3D11UnorderedAccessView* const no_output = nullptr;
      context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
      list_state->ocean_inputs[SEA_SHADOW] = std::move(sea_shadow_input);
    }
    rendering::d3d11_compute_state::Restore(cmd_list, compute_state);
  }
  BindAddedInputs(context, list_state->ocean_inputs);
  return true;
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_OCEAN_HPP_
