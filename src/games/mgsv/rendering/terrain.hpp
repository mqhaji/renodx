// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_TERRAIN_HPP_
#define RENODX_GAMES_MGSV_RENDERING_TERRAIN_HPP_

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include <include/reshade.hpp>

#include "../engine/views.hpp"
#include "d3d11_state.hpp"

// The map's terrain as the engine draws it, kept for the passes that read its
// heights (terrain.hlsli): the fog's terrain shadow and the terrain's sun
// shadow. Every terrain draw binds the same tile map (VS t0) and height atlas
// (VS t1), with map-wide values in its material and object constants, so one
// draw a few times a second keeps them current.
//
// A main view build that draws terrain is recorded as one, and its first
// terrain draw writes the build's mark into a small buffer in that draw's
// list. Both stay true for every replay of the build's lists, and a map
// without terrain writes no mark, so a pass recorded later in the same build
// can tell on the GPU whether the kept terrain is the build's.
namespace mgsv::rendering::terrain {

// Present stores here whether a pass reads the terrain: Fog or Shadows is
// Enhanced.
inline std::atomic<bool> wanted = false;

// The vertex-stage constants kept from a terrain draw: the material's first
// vector (the map's tiles and a page's share of the height atlas) and the
// object (the map's place and size in the world).
inline constexpr std::array<d3d11_constants::ConstantRange, 2> DRAW_RANGES = {{{.slot = 4u, .bytes = 16u}, {.slot = 5u, .bytes = 208u}}};
// Terrain draws refresh the kept textures and constants this often.
inline constexpr auto CAPTURE_INTERVAL = std::chrono::milliseconds(250);

struct State {
  std::shared_mutex mutex;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, DRAW_RANGES.size()> constants;
  // The tile map (each tile's page in the height atlas and its level) and the
  // height atlas. They stay until another map's terrain replaces them.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tiles;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> atlas;
  engine::views::RecordedScenes scenes;
  // The mark of the latest main view build that drew terrain: the low 32 bits
  // of its scene number, as Buffer<uint>.
  Microsoft::WRL::ComPtr<ID3D11Buffer> mark;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mark_input;
};
inline State state;

// When a terrain draw last tried to refresh the kept inputs, as a steady clock
// count, and the main view build a terrain draw was last recorded for. Every
// terrain draw reads them, so they stay outside the lock.
inline std::atomic<std::chrono::steady_clock::rep> capture_tried = 0;
inline std::atomic<uint64_t> latest_scene = 0u;

// What a pass binds: the kept constants and textures, the mark, and whether
// the given main view build drew terrain.
struct Inputs {
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, DRAW_RANGES.size()> constants;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tiles;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> atlas;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mark;
  bool drawn = false;
};

inline Inputs Read(uint64_t scene) {
  const std::shared_lock lock(state.mutex);
  return {
      .constants = state.constants,
      .tiles = state.tiles,
      .atlas = state.atlas,
      .mark = state.mark_input,
      .drawn = state.scenes.Has(scene) && state.tiles != nullptr,
  };
}

// Draw callback of the terrain depth and shadow shaders, in any view.
inline bool OnTerrainDraw(reshade::api::command_list* cmd_list) {
  if (!wanted.load(std::memory_order_acquire)) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (const auto owner = engine::views::GetScope().owner; engine::views::IsPresentedMainView(owner) && latest_scene.exchange(owner.scene, std::memory_order_relaxed) != owner.scene) {
    const std::unique_lock lock(state.mutex);
    if (!wanted.load(std::memory_order_acquire)) return true;
    state.scenes.Add(owner.scene);
    if (state.mark == nullptr) {
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_BUFFER_DESC mark = {.ByteWidth = 16u, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
      const std::array<uint32_t, 4> zeros = {};
      const D3D11_SUBRESOURCE_DATA initial = {.pSysMem = zeros.data()};
      D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
      view.Buffer.NumElements = 1u;
      if (FAILED(device->CreateBuffer(&mark, &initial, &state.mark))
          || FAILED(device->CreateShaderResourceView(state.mark.Get(), &view, state.mark_input.ReleaseAndGetAddressOf()))) {
        state.mark.Reset();
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvTerrain: could not create the terrain mark; terrain sun shadows stay off.");
        }
      }
    }
    if (state.mark != nullptr) {
      const std::array<uint32_t, 4> mark = {static_cast<uint32_t>(owner.scene)};
      context->UpdateSubresource(state.mark.Get(), 0u, nullptr, mark.data(), 0u, 0u);
    }
  }
  const auto now = std::chrono::steady_clock::now();
  auto tried = capture_tried.load(std::memory_order_relaxed);
  if (now.time_since_epoch().count() - tried < std::chrono::steady_clock::duration(CAPTURE_INTERVAL).count()
      || !capture_tried.compare_exchange_strong(tried, now.time_since_epoch().count(), std::memory_order_relaxed)) {
    return true;
  }
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tiles;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> atlas;
  context->VSGetShaderResources(0u, 1u, &tiles);
  context->VSGetShaderResources(1u, 1u, &atlas);
  const std::unique_lock lock(state.mutex);
  if (!wanted.load(std::memory_order_acquire) || tiles == nullptr || atlas == nullptr || !d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::VSGetConstantBuffers1, DRAW_RANGES, state.constants)) return true;
  state.tiles = std::move(tiles);
  state.atlas = std::move(atlas);
  return true;
}

inline void Destroy() {
  const std::unique_lock lock(state.mutex);
  state.constants = {};
  state.tiles.Reset();
  state.atlas.Reset();
  state.scenes = {};
  state.mark.Reset();
  state.mark_input.Reset();
  capture_tried.store(0, std::memory_order_relaxed);
  latest_scene.store(0u, std::memory_order_relaxed);
}

}  // namespace mgsv::rendering::terrain

#endif  // RENODX_GAMES_MGSV_RENDERING_TERRAIN_HPP_
