// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_TONEMAP_LUT_HPP_
#define RENODX_GAMES_MGSV_TONEMAP_LUT_HPP_

#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>

#include <d3d11.h>
#include <wrl/client.h>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../rendering/d3d11_resources.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../shared.h"

// Lazily bakes the final tonemapper into a shared 64x64x64 display-encoded
// R16G16B16A16_UNORM 3D LUT (HDR: BT.2020 PQ at Game Brightness; SDR: BT.709
// gamma 2.2) on D3D11 using the shared ShaderInjectData cbuffer (b13), and
// binds it at pixel shader slot t4 for GammaControl.
namespace mgsv::tonemap::lut {

inline constexpr UINT LUT_SIZE = TONEMAP_LUT_SIZE;
inline constexpr UINT LUT_SLOT = 4u;
inline constexpr UINT SETTINGS_BUFFER_SLOT = 13u;
inline constexpr UINT SETTINGS_BUFFER_BYTES = (sizeof(ShaderInjectData) + 15u) & ~15u;

struct Key {
  float peak_white_nits = 0.f;
  float diffuse_white_nits = 0.f;
  float gamma_correction = 0.f;
  float swap_chain_output_preset = 0.f;
  float contrast = 0.f;
  float highlights = 0.f;
  float shadows = 0.f;
  float flare = 0.f;
  float saturation = 0.f;
  float blowout = 0.f;
  uint32_t shader_revision = 0u;

  bool operator==(const Key&) const = default;
};

struct State {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  Microsoft::WRL::ComPtr<ID3D11Buffer> settings_buffer;
  rendering::live_shaders::ComputeShader shader;
  Key built_key = {};
  bool built = false;
};

static State state;

struct __declspec(uuid("5C8E4B73-9F21-4D6A-A138-2B74E0C9F154")) DrawState {
  rendering::d3d11_resources::DisplacedInputs<LUT_SLOT, 1u> displaced_lut;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list != nullptr && cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->create_private_data<DrawState>();
  }
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  if (auto* draw_state = cmd_list->get_private_data<DrawState>()) {
    *draw_state = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list != nullptr && cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->destroy_private_data<DrawState>();
  }
}

inline void Destroy() {
  const std::unique_lock lock(state.mutex);
  state.device.Reset();
  state.uav.Reset();
  state.srv.Reset();
  state.settings_buffer.Reset();
  state.shader = {};
  state.built_key = {};
  state.built = false;
}

// Rebuilds the 3D LUT only when a LUT-affecting parameter or shader revision
// changes. Called from OnPresent (immediate context, outside render passes) and
// as a Frame-1 / mid-frame fallback from OnGammaControlDraw.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> EnsureUpdated(
    reshade::api::command_list* cmd_list, const ShaderInjectData& settings) {
  if (cmd_list == nullptr || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11
      || settings.tone_map_type == 0.f) {
    return nullptr;
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return nullptr;
  Microsoft::WRL::ComPtr<ID3D11Device> native_device;
  context->GetDevice(&native_device);
  if (native_device == nullptr) return nullptr;

  const Key key = {
      .peak_white_nits = settings.peak_white_nits,
      .diffuse_white_nits = settings.diffuse_white_nits,
      .gamma_correction = settings.gamma_correction,
      .swap_chain_output_preset = settings.swap_chain_output_preset,
      .contrast = settings.tone_map_contrast,
      .highlights = settings.tone_map_highlights,
      .shadows = settings.tone_map_shadows,
      .flare = settings.tone_map_flare,
      .saturation = settings.tone_map_saturation,
      .blowout = settings.tone_map_blowout,
      .shader_revision = rendering::live_shaders::Revision(),
  };

  {
    const std::shared_lock lock(state.mutex);
    if (state.built && state.srv != nullptr && state.built_key == key && state.device.Get() == native_device.Get()) {
      return state.srv;
    }
  }

  const std::unique_lock lock(state.mutex);
  if (state.device.Get() != native_device.Get()) {
    state.uav.Reset();
    state.srv.Reset();
    state.settings_buffer.Reset();
    state.shader = {};
    state.device = native_device;
    state.built_key = {};
    state.built = false;
  }
  if (!state.built || state.srv == nullptr || state.built_key != key) {
    if (state.uav == nullptr || state.srv == nullptr) {
      const D3D11_TEXTURE3D_DESC texture_desc = {
          .Width = LUT_SIZE,
          .Height = LUT_SIZE,
          .Depth = LUT_SIZE,
          .MipLevels = 1u,
          .Format = DXGI_FORMAT_R16G16B16A16_UNORM,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
      };
      Microsoft::WRL::ComPtr<ID3D11Texture3D> texture;
      if (FAILED(native_device->CreateTexture3D(&texture_desc, nullptr, &texture))
          || FAILED(native_device->CreateUnorderedAccessView(texture.Get(), nullptr, &state.uav))
          || FAILED(native_device->CreateShaderResourceView(texture.Get(), nullptr, &state.srv))) {
        state.uav.Reset();
        state.srv.Reset();
        reshade::log::message(reshade::log::level::error, "MgsvTonemap: could not create the 64x64x64 tonemap LUT.");
      }
    }
    if (state.settings_buffer == nullptr) {
      const D3D11_BUFFER_DESC buffer_desc = {
          .ByteWidth = SETTINGS_BUFFER_BYTES,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
      };
      if (FAILED(native_device->CreateBuffer(&buffer_desc, nullptr, &state.settings_buffer))) {
        state.settings_buffer.Reset();
        reshade::log::message(reshade::log::level::error, "MgsvTonemap: could not create tonemap LUT settings buffer.");
      }
    }
    rendering::live_shaders::Update(native_device.Get(), "tonemap_lut", __tonemap_lut, &state.shader);

    if (state.shader.shader != nullptr && state.uav != nullptr && state.srv != nullptr && state.settings_buffer != nullptr) {
      std::array<uint8_t, SETTINGS_BUFFER_BYTES> padded_settings = {};
      std::memcpy(padded_settings.data(), &settings, sizeof(ShaderInjectData));
      const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
      context->UpdateSubresource(state.settings_buffer.Get(), 0u, nullptr, padded_settings.data(), 0u, 0u);
      context->CSSetShader(state.shader.shader.Get(), nullptr, 0u);
      context->CSSetConstantBuffers(SETTINGS_BUFFER_SLOT, 1u, state.settings_buffer.GetAddressOf());
      context->CSSetUnorderedAccessViews(0u, 1u, state.uav.GetAddressOf(), nullptr);
      context->Dispatch(LUT_SIZE / 8u, LUT_SIZE / 8u, LUT_SIZE / 4u);
      // Unbinds CS UAVs before restoring PS SRVs to avoid D3D11 silently nulling t4.
      rendering::d3d11_compute_state::Restore(cmd_list, saved);
      state.built_key = key;
      state.built = true;
    }
  }
  return state.srv;
}

inline bool OnGammaControlDraw(reshade::api::command_list* cmd_list, const ShaderInjectData& settings) {
  const auto srv = EnsureUpdated(cmd_list, settings);
  if (auto* draw_state = cmd_list != nullptr ? cmd_list->get_private_data<DrawState>() : nullptr;
      srv != nullptr && draw_state != nullptr) {
    draw_state->displaced_lut.Replace(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), {srv.Get()});  // NOLINT(performance-no-int-to-ptr)
  }
  return true;
}

inline void OnGammaControlDrawn(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  if (auto* draw_state = cmd_list->get_private_data<DrawState>()) {
    draw_state->displaced_lut.Restore(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  }
}

}  // namespace mgsv::tonemap::lut

#endif  // RENODX_GAMES_MGSV_TONEMAP_LUT_HPP_
