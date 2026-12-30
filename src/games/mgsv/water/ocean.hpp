// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_OCEAN_HPP_
#define RENODX_GAMES_MGSV_WATER_OCEAN_HPP_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <utility>

#include <d3d11.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../engine/render_targets.hpp"
#include "../engine/views.hpp"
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
  // The sea reads the shadow only where it reflects the sky environment map.
  // The engine copied the scene before the reflections, so the copy holds it as
  // it is behind the sea.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy;
  if (reads_scene_depth && list_state->ocean_panorama_scene != owner.scene && list_state->ocean_inputs[SKY_ENVIRONMENT] != nullptr) {
    context->PSGetShaderResources(SCENE_DEPTH_SLOT, 1u, &scene_depth);
    scene_copy = engine::render_targets::ReadFrameImages()[static_cast<size_t>(engine::render_targets::FrameTarget::TEMPORARY_OUTPUT)].shader_view;
  }
  if (scene_depth != nullptr && scene_copy != nullptr) {
    list_state->ocean_panorama_scene = owner.scene;
    const auto compute_state = rendering::d3d11_compute_state::Capture(cmd_list);
    const auto panorama = UpdatePanorama(context, scene_depth.Get(), scene_copy.Get(), list_state->ocean_inputs[SKY_LEVEL].Get());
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
