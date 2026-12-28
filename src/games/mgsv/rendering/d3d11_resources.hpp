/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RENDERING_D3D11_RESOURCES_HPP_
#define RENODX_GAMES_MGSV_RENDERING_D3D11_RESOURCES_HPP_

#include <array>
#include <cstddef>

#include <d3d11.h>
#include <wrl/client.h>

// What the added D3D11 passes and draws set up alike: images, samplers, and
// inputs that stand in for a game draw's.
namespace mgsv::rendering::d3d11_resources {

// An image that compute passes write and later passes or draws read. The
// views keep the texture.
struct Image {
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
};

// Creates a 2D image with one level and returns whether it succeeded; on
// failure the image is empty. Without contents, its texels are undefined.
inline bool CreateImage(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format, Image* image,
                        const D3D11_SUBRESOURCE_DATA* contents = nullptr) {
  *image = {};
  const D3D11_TEXTURE2D_DESC description = {
      .Width = width,
      .Height = height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (SUCCEEDED(device->CreateTexture2D(&description, contents, &texture))
      && SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &image->output))
      && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &image->input))) {
    return true;
  }
  *image = {};
  return false;
}

// Creates a sampler over all levels with one address mode for every axis, and
// returns whether it succeeded.
inline bool CreateSampler(ID3D11Device* device, D3D11_FILTER filter, D3D11_TEXTURE_ADDRESS_MODE address, ID3D11SamplerState** sampler,
                          D3D11_COMPARISON_FUNC comparison = D3D11_COMPARISON_NEVER) {
  const D3D11_SAMPLER_DESC description = {
      .Filter = filter,
      .AddressU = address,
      .AddressV = address,
      .AddressW = address,
      .ComparisonFunc = comparison,
      .MaxLOD = D3D11_FLOAT32_MAX,
  };
  return SUCCEEDED(device->CreateSamplerState(&description, sampler));
}

// Pixel shader inputs that stand in for a game draw's in COUNT slots from
// SLOT, and the game's, which go back after the draw.
template <UINT SLOT, UINT COUNT>
struct DisplacedInputs {
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, COUNT> game_inputs;
  // Between Replace and Restore. The game's inputs can all be null.
  bool active = false;

  void Replace(ID3D11DeviceContext* context, const std::array<ID3D11ShaderResourceView*, COUNT>& inputs) {
    std::array<ID3D11ShaderResourceView*, COUNT> previous = {};
    context->PSGetShaderResources(SLOT, COUNT, previous.data());
    for (size_t index = 0u; index < previous.size(); ++index) {
      game_inputs[index].Attach(previous[index]);
    }
    context->PSSetShaderResources(SLOT, COUNT, inputs.data());
    active = true;
  }

  void Restore(ID3D11DeviceContext* context) {
    if (!active) return;
    std::array<ID3D11ShaderResourceView*, COUNT> previous = {};
    for (size_t index = 0u; index < previous.size(); ++index) {
      previous[index] = game_inputs[index].Get();
    }
    context->PSSetShaderResources(SLOT, COUNT, previous.data());
    *this = {};
  }
};

}  // namespace mgsv::rendering::d3d11_resources

#endif  // RENODX_GAMES_MGSV_RENDERING_D3D11_RESOURCES_HPP_
