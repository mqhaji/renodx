// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_EFFECTS_LIQUIDS_HPP_
#define RENODX_GAMES_MGSV_EFFECTS_LIQUIDS_HPP_

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>

#include <d3d11.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../atmosphere/clouds/runtime.hpp"
#include "../atmosphere/fog/state.hpp"
#include "../atmosphere/sky/environment.hpp"
#include "../engine/views.hpp"
#include "../lighting/indirect_lighting_mode.hpp"
#include "../lighting/shadows/batch.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/d3d11_resources.hpp"
#include "../rendering/rain_layer.hpp"
#include "../rendering/shared_texture.hpp"

// Gives splashes, spray and raindrops the sky's light (particles/liquid.hlsli). With Global
// Illumination and Sky on Enhanced, the ports in the presented main view reflect it; without
// the inputs bound here they draw as the game does. While temporal reconstruction (DLSS, FSR,
// XeSS, or Analytical TAA) is active, rain streaks (Primitive_TppFxRain_Boost) render exposed
// sRGB-encoded additive rain into a direct-shared RGBA16F overlay composited after srgb::Encode,
// reading the gathered local lights and (when Fog is Enhanced) its light bins and spot-shadow atlas.
namespace mgsv::effects::liquids {

// The game holds each shader twice, for its two ways to read the sun's shadow.
struct LiquidShader {
  std::array<uint32_t, 2> hashes;
  std::span<const uint8_t> code;
  bool is_rain_streak = false;
};

inline constexpr auto LIQUID_SHADERS = std::to_array<LiquidShader>({
    {.hashes = {0x061E2812u, 0xA5CF9E98u}, .code = __0x061E2812},                          // Primitive_Liquid2Final
    {.hashes = {0xF7053A78u, 0xB8A452A8u}, .code = __0xF7053A78},                          // Primitive_LiqSprt2Final
    {.hashes = {0xCB0DD04Eu, 0x4C280302u}, .code = __0xCB0DD04E, .is_rain_streak = true},  // Primitive_TppFxRain_Boost
});

// What the mod adds, from this slot on: sky environment map (t17), its level texels (t18),
// cloud shadow (t19), gathered local lights (t20), rain-layer marker (t21), fog light
// bins (t22), fog spot-shadow records (t23), and fog spot-shadow atlas (t24).
inline constexpr UINT ADDED_INPUT_SLOT = 17u;
inline constexpr UINT ADDED_INPUTS = 8u;
inline thread_local rendering::d3d11_resources::DisplacedInputs<ADDED_INPUT_SLOT, ADDED_INPUTS> displaced_inputs;

struct SavedTargets {
  std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, 2> rtvs;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
  bool active = false;
};
inline thread_local SavedTargets saved_targets;

inline bool OnLiquidDraw(reshade::api::command_list* cmd_list, bool is_rain_streak) {
  const auto owner = engine::views::GetScope().owner;
  if (!engine::views::IsPresentedMainView(owner)) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> linear_marker;

  // Separate linear-HDR rain overlay while temporal reconstruction is active.
  if (is_rain_streak && reconstruction::state::IsEnabled()) {
    std::array<ID3D11RenderTargetView*, 2> raw_rtvs = {};
    ID3D11DepthStencilView* raw_dsv = nullptr;
    context->OMGetRenderTargets(2u, raw_rtvs.data(), &raw_dsv);
    UINT width = 0u;
    UINT height = 0u;
    if (raw_rtvs[0] != nullptr && raw_rtvs[1] == nullptr) {
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      raw_rtvs[0]->GetResource(&resource);
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      if (SUCCEEDED(resource.As(&texture))) {
        D3D11_TEXTURE2D_DESC desc = {};
        texture->GetDesc(&desc);
        width = desc.Width;
        height = desc.Height;
      }
    }
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rain_rtv;
    bool created = false;
    if (width > 0u && height > 0u) {
      {
        const std::shared_lock shared_lock(rendering::rain_layer::state.mutex);
        if (rendering::rain_layer::state.width == width
            && rendering::rain_layer::state.height == height
            && rendering::rain_layer::state.rtv != nullptr
            && rendering::rain_layer::state.linear_marker != nullptr
            && rendering::rain_layer::state.allocation != nullptr
            && rendering::rain_layer::state.active_scene == owner.scene) {
          rain_rtv = rendering::rain_layer::state.rtv;
          linear_marker = rendering::rain_layer::state.linear_marker;
        }
      }
      if (rain_rtv == nullptr) {
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        const std::unique_lock lock(rendering::rain_layer::state.mutex);
        if (rendering::rain_layer::state.linear_marker == nullptr) {
          const uint8_t marker_value = 255u;
          const D3D11_TEXTURE2D_DESC marker_desc = {
              .Width = 1u,
              .Height = 1u,
              .MipLevels = 1u,
              .ArraySize = 1u,
              .Format = DXGI_FORMAT_R8_UNORM,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_IMMUTABLE,
              .BindFlags = D3D11_BIND_SHADER_RESOURCE,
          };
          const D3D11_SUBRESOURCE_DATA marker_data = {.pSysMem = &marker_value, .SysMemPitch = 1u};
          Microsoft::WRL::ComPtr<ID3D11Texture2D> marker_tex;
          if (SUCCEEDED(device->CreateTexture2D(&marker_desc, &marker_data, &marker_tex))) {
            device->CreateShaderResourceView(marker_tex.Get(), nullptr, &rendering::rain_layer::state.linear_marker);
          }
        }
        if (rendering::rain_layer::state.width != width || rendering::rain_layer::state.height != height
            || rendering::rain_layer::state.rtv == nullptr || rendering::rain_layer::state.allocation == nullptr) {
          rendering::rain_layer::state.texture.Reset();
          rendering::rain_layer::state.rtv.Reset();
          rendering::rain_layer::state.srv.Reset();
          rendering::rain_layer::state.allocation.reset();
          rendering::rain_layer::state.width = width;
          rendering::rain_layer::state.height = height;
          const D3D11_TEXTURE2D_DESC tex_desc = {
              .Width = width,
              .Height = height,
              .MipLevels = 1u,
              .ArraySize = 1u,
              .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
              .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
          };
          Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
          Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
          Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
          std::shared_ptr<rendering::SharedTexture> allocation;
          if (SUCCEEDED(device->CreateTexture2D(&tex_desc, nullptr, &tex))
              && SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv))
              && SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv))) {
            allocation = rendering::ExportTexture(tex.Get());
          }
          if (allocation != nullptr) {
            rendering::rain_layer::state.texture = std::move(tex);
            rendering::rain_layer::state.rtv = std::move(rtv);
            rendering::rain_layer::state.srv = std::move(srv);
            rendering::rain_layer::state.allocation = std::move(allocation);
            created = true;
          } else {
            reshade::log::message(reshade::log::level::error, "MgsvLiquids: could not create shared linear HDR rain layer.");
          }
        }
        rendering::rain_layer::state.active_scene = owner.scene;
        rain_rtv = rendering::rain_layer::state.rtv;
        linear_marker = rendering::rain_layer::state.linear_marker;
      }
    }
    if (created && rain_rtv != nullptr) {
      const std::array<float, 4> zeros = {};
      context->ClearRenderTargetView(rain_rtv.Get(), zeros.data());
    }
    if (rain_rtv != nullptr && linear_marker != nullptr) {
      saved_targets.rtvs[0].Attach(raw_rtvs[0]);
      saved_targets.rtvs[1].Attach(raw_rtvs[1]);
      saved_targets.dsv.Attach(raw_dsv);
      saved_targets.active = true;
      context->OMSetRenderTargets(1u, rain_rtv.GetAddressOf(), saved_targets.dsv.Get());
    } else {
      linear_marker.Reset();
      for (auto* rtv : raw_rtvs) {
        if (rtv != nullptr) {
          rtv->Release();
        }
      }
      if (raw_dsv != nullptr) {
        raw_dsv->Release();
      }
    }
  }

  atmosphere::sky::EnvironmentInputs sky;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cloud_shadow;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> local_lights;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> light_bins;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> spot_shadow_records;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> spot_shadows;
  if (lighting::UsesEnhancedIndirectLighting()) {
    sky = atmosphere::sky::GetEnvironmentInputs();
    if (sky.level != nullptr) {
      cloud_shadow = atmosphere::clouds::GetShadowMap();
    }
    if (is_rain_streak) {
      if (auto* gathered = cmd_list->get_device()->get_private_data<lighting::shadows::batch::DeviceState>(); gathered != nullptr) {
        std::shared_ptr<lighting::shadows::batch::Batch> open_batch;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fallback_lights;
        {
          const std::shared_lock gathered_lock(gathered->mutex);
          for (const auto& candidate : gathered->open) {
            if (candidate != nullptr && candidate->scene_id == owner.scene && candidate->owner_generation == owner.generation) {
              open_batch = candidate;
              break;
            }
          }
          if (open_batch == nullptr && gathered->frame_storage != nullptr
              && gathered->frame_storage->lights_scene.load(std::memory_order_acquire) == owner.scene) {
            fallback_lights = gathered->frame_storage->light_srv;
          }
        }
        // Lock the batch after releasing gathered->mutex to preserve batch -> device_state order.
        if (open_batch != nullptr) {
          const std::scoped_lock batch_lock(open_batch->mutex);
          if (open_batch->storage != nullptr) {
            local_lights = open_batch->storage->light_srv;
          }
        } else {
          local_lights = std::move(fallback_lights);
        }
      }
      if (local_lights != nullptr && atmosphere::fog::volumetric.load(std::memory_order_acquire)) {
        const std::shared_lock fog_lock(atmosphere::fog::state.mutex);
        if (atmosphere::fog::state.fog_scenes.Has(owner.scene)
            && atmosphere::fog::state.controls.local_lights > 0.f
            && atmosphere::fog::state.light_bins.input != nullptr
            && atmosphere::fog::state.particle_spot_shadow_records_input != nullptr
            && atmosphere::fog::state.spot_shadows.input != nullptr) {
          light_bins = atmosphere::fog::state.light_bins.input;
          spot_shadow_records = atmosphere::fog::state.particle_spot_shadow_records_input;
          spot_shadows = atmosphere::fog::state.spot_shadows.input;
        }
      }
    }
  }
  if (sky.level != nullptr || local_lights != nullptr || linear_marker != nullptr) {
    displaced_inputs.Replace(context, {sky.map.Get(), sky.level.Get(), cloud_shadow.Get(), local_lights.Get(),
                                       linear_marker.Get(), light_bins.Get(), spot_shadow_records.Get(), spot_shadows.Get()});
  }
  return true;
}

inline void OnLiquidDrawn(reshade::api::command_list* cmd_list) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (displaced_inputs.active) {
    displaced_inputs.Restore(context);
  }
  if (saved_targets.active) {
    const std::array<ID3D11RenderTargetView*, 2> rtvs = {saved_targets.rtvs[0].Get(), saved_targets.rtvs[1].Get()};
    context->OMSetRenderTargets(2u, rtvs.data(), saved_targets.dsv.Get());
    saved_targets = {};
  }
}

}  // namespace mgsv::effects::liquids

#endif  // RENODX_GAMES_MGSV_EFFECTS_LIQUIDS_HPP_
