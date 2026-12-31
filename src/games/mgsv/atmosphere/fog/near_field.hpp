// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_FOG_NEAR_FIELD_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_FOG_NEAR_FIELD_HPP_

#include <d3d11_1.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../rendering/d3d12_bridge.hpp"
#include "../../rendering/d3d12_compute.hpp"
#include "../../rendering/live_shaders.hpp"

// Half-resolution near-field volumetric raymarch (D3D11) paired with Block 1's
// D3D12 SM 6.8 spatio-temporal + bilateral filter (fog_near_temporal.cs_6_8).
// Shares only compact half-res RGBA16F + RGBA32F targets with D3D12 so the 8192^2
// cascade shadow map stays strictly on D3D11 with zero extra API round trips.
namespace mgsv::atmosphere::fog::near_field {

namespace bridge_api = rendering::d3d12_bridge;
namespace compute = rendering::d3d12_compute;

struct alignas(16) TemporalConstants {
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t history_valid = 0u;
  float exposure_ratio = 1.f;
};

struct CompositeViews {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resolved;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
};

struct SharedTarget {
  compute::SharedInput shared;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
};

struct State {
  std::shared_mutex mutex;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint64_t raw_scene = 0u;
  uint64_t resolved_scene = 0u;
  bool raw_ready = false;
  bool resolved_ready = false;
  bool history_valid = false;
  uint32_t history_slot = 0u;
  float last_exposure = 0.f;
  uint64_t last_cut_generation = 0u;
  // D3D11 march shader.
  rendering::live_shaders::ComputeShader march_shader;
  // Shared half-res buffers (zero-copy between D3D11 and D3D12).
  SharedTarget raw_inscatter;
  SharedTarget raw_depth;
  SharedTarget resolved;
  // D3D12 private temporal filter state.
  compute::Pipeline temporal_pipeline;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> history;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> prev_depth;
  // Pending submission metadata captured during Prepare.
  bool prepared = false;
  uint32_t pending_next_slot = 0u;
  uint64_t pending_scene = 0u;
  float pending_exposure = 0.f;
  TemporalConstants pending_constants = {};
};
inline State state;

inline std::atomic<bool> enabled = false;

namespace internal {

inline void ClearPublishedLocked() {
  state.resolved_ready = false;
  state.resolved_scene = 0u;
  state.history_valid = false;
}

}  // namespace internal

inline void Destroy() {
  bool needs_drain = false;
  {
    const std::shared_lock lock(state.mutex);
    needs_drain = state.temporal_pipeline.state != nullptr
                  || state.raw_inscatter.shared.texture != nullptr
                  || state.history[0] != nullptr;
  }
  if (needs_drain) {
    rendering::d3d12_bridge::Drain();
  }
  const std::unique_lock lock(state.mutex);
  state.width = 0u;
  state.height = 0u;
  state.raw_scene = 0u;
  state.raw_ready = false;
  internal::ClearPublishedLocked();
  state.history_slot = 0u;
  state.last_exposure = 0.f;
  state.last_cut_generation = 0u;
  state.march_shader = {};
  state.raw_inscatter = {};
  state.raw_depth = {};
  state.resolved = {};
  state.temporal_pipeline = {};
  state.history = {};
  state.prev_depth = {};
  state.prepared = false;
  state.pending_scene = 0u;
  state.pending_exposure = 0.f;
}

inline CompositeViews GetCompositeViews() {
  if (!enabled.load(std::memory_order_acquire)) return {};
  const std::shared_lock lock(state.mutex);
  if (!state.resolved_ready) return {};
  return {.resolved = state.resolved.srv, .depth = state.raw_depth.srv};
}

// Ensures half-res shared targets exist on D3D11/D3D12 and runs the D3D11
// near-field raymarch. Returns true when raw_inscatter/raw_depth were updated.
inline bool RunMarchD3D11(
    ID3D11Device* device11,
    ID3D11DeviceContext* context11,
    bridge_api::Bridge* bridge,
    uint64_t scene,
    uint32_t render_width,
    uint32_t render_height,
    const std::array<ID3D11ShaderResourceView*, 19>& inputs,
    uint64_t cut_generation) {
  if (!enabled.load(std::memory_order_acquire) || bridge == nullptr || render_width == 0u || render_height == 0u) {
    const std::unique_lock lock(state.mutex);
    state.raw_ready = false;
    internal::ClearPublishedLocked();
    return false;
  }
  const uint32_t half_w = (render_width + 1u) / 2u;
  const uint32_t half_h = (render_height + 1u) / 2u;
  std::unique_lock lock(state.mutex);
  if (!enabled.load(std::memory_order_acquire)) {
    state.raw_ready = false;
    internal::ClearPublishedLocked();
    return false;
  }
  rendering::live_shaders::Update(device11, "fog_near_march", __fog_near_march, &state.march_shader);
  if (state.march_shader.shader == nullptr) {
    state.raw_ready = false;
    internal::ClearPublishedLocked();
    return false;
  }

  if (state.width != half_w || state.height != half_h || state.raw_inscatter.shared.texture == nullptr) {
    if (state.raw_inscatter.shared.texture != nullptr || state.history[0] != nullptr) {
      lock.unlock();
      const bool drained = bridge->Drain();
      lock.lock();
      if (!drained || !enabled.load(std::memory_order_acquire)) {
        state.raw_ready = false;
        internal::ClearPublishedLocked();
        return false;
      }
    }
    state.raw_inscatter = {};
    state.raw_depth = {};
    state.resolved = {};
    state.history = {};
    state.prev_depth = {};
    internal::ClearPublishedLocked();
    state.raw_ready = false;
    try {
      const auto make_target = [&](DXGI_FORMAT format, SharedTarget* out) {
        out->shared = compute::CreateSharedInput(bridge, half_w, half_h, format);
        bridge_api::Check(bridge->device11->CreateShaderResourceView(out->shared.texture.Get(), nullptr, &out->srv), "Create near-field fog SRV");
      };
      make_target(DXGI_FORMAT_R16G16B16A16_FLOAT, &state.raw_inscatter);
      make_target(DXGI_FORMAT_R32G32B32A32_FLOAT, &state.raw_depth);
      make_target(DXGI_FORMAT_R16G16B16A16_FLOAT, &state.resolved);
      state.width = half_w;
      state.height = half_h;
      static std::atomic_flag ready_reported = {};
      if (!ready_reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::info,
                              ("MgsvFog: near-field shared targets ready (" + std::to_string(half_w) + "x" + std::to_string(half_h) + ")").c_str());
      }
    } catch (const std::exception& error) {
      state.width = 0u;
      state.height = 0u;
      state.raw_inscatter = {};
      state.raw_depth = {};
      state.resolved = {};
      state.raw_ready = false;
      internal::ClearPublishedLocked();
      static std::atomic_flag reported = {};
      if (!reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::warning,
                              (std::string("MgsvFog: near-field shared target creation failed; falling back to froxels: ") + error.what()).c_str());
      }
      return false;
    }
  }
  if (state.last_cut_generation != cut_generation) {
    state.history_valid = false;
    state.last_cut_generation = cut_generation;
  }
  const std::array<ID3D11UnorderedAccessView*, 2> outputs = {state.raw_inscatter.shared.uav.Get(), state.raw_depth.shared.uav.Get()};
  const std::array<ID3D11UnorderedAccessView*, 2> no_outputs = {};
  context11->CSSetShader(state.march_shader.shader.Get(), nullptr, 0u);
  context11->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  context11->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
  context11->Dispatch((half_w + 7u) / 8u, (half_h + 7u) / 8u, 1u);
  context11->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
  state.raw_scene = scene;
  state.raw_ready = true;
  return true;
}

// Prepares Block 1's D3D12 temporal/bilateral filter for this scene.
inline bool Prepare(bridge_api::Bridge* bridge, uint64_t scene, bool consecutive, float exposure) {
  const std::unique_lock lock(state.mutex);
  state.prepared = false;
  if (!enabled.load(std::memory_order_acquire) || bridge == nullptr
      || !state.raw_ready || state.raw_scene != scene || state.width == 0u || state.height == 0u) {
    internal::ClearPublishedLocked();
    return false;
  }
  if (state.temporal_pipeline.state == nullptr) {
    try {
      state.temporal_pipeline.Create(bridge->device12.Get(), __fog_near_temporal, 5u, 3u, 2u);
    } catch (const std::exception& error) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set(std::memory_order_relaxed)) {
        reshade::log::message(reshade::log::level::warning,
                              (std::string("MgsvFog: near-field D3D12 temporal pipeline creation failed; falling back to froxels: ") + error.what()).c_str());
      }
      internal::ClearPublishedLocked();
      return false;
    }
  }
  if (state.history[0] == nullptr) {
    try {
      for (size_t i = 0u; i < 2u; ++i) {
        state.history[i] = compute::CreateTexture(bridge->device12.Get(), state.width, state.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
        state.prev_depth[i] = compute::CreateTexture(bridge->device12.Get(), state.width, state.height, DXGI_FORMAT_R16G16_FLOAT);
      }
    } catch (...) {
      state.history = {};
      state.prev_depth = {};
      internal::ClearPublishedLocked();
      return false;
    }
  }
  state.pending_next_slot = state.history_slot ^ 1u;
  state.pending_scene = scene;
  state.pending_exposure = exposure;
  const float ratio = ((state.last_exposure > 1.0e-20f && exposure > 1.0e-20f) ? (exposure / state.last_exposure) : 1.f);
  state.pending_constants = {
      .width = state.width,
      .height = state.height,
      .history_valid = ((consecutive && state.history_valid) ? 1u : 0u),
      .exposure_ratio = ratio,
  };
  state.raw_ready = false;
  state.prepared = true;
  return true;
}

// Records fog_near_temporal.cs_6_8 into Block 1's existing D3D12 command list.
inline void Record(
    bridge_api::Bridge* bridge,
    const bridge_api::Dispatch& dispatch,
    compute::Frame* arena,
    D3D12_GPU_VIRTUAL_ADDRESS reprojection_cbv,
    const compute::ImageView& motion_view) {
  const std::unique_lock lock(state.mutex);
  if (!state.prepared) return;
  const uint32_t prev_slot = state.history_slot;
  const uint32_t next_slot = state.pending_next_slot;
  const std::array<D3D12_GPU_VIRTUAL_ADDRESS, 2> buffers = {
      reprojection_cbv,
      arena->Upload(&state.pending_constants, sizeof(state.pending_constants)),
  };
  const std::array<compute::ImageView, 5> inputs = {{
      {.resource = state.raw_inscatter.shared.image.resource.Get()},
      {.resource = state.raw_depth.shared.image.resource.Get()},
      {.resource = state.history[prev_slot].Get()},
      {.resource = state.prev_depth[prev_slot].Get()},
      motion_view,
  }};
  const std::array<compute::ImageView, 3> outputs = {{
      {.resource = state.history[next_slot].Get()},
      {.resource = state.prev_depth[next_slot].Get()},
      {.resource = state.resolved.shared.image.resource.Get()},
  }};
  compute::DispatchPass(bridge->device12.Get(), dispatch.commands, arena, state.temporal_pipeline, buffers, inputs, outputs, state.width, state.height);
  dispatch.Mark("near-field fog temporal");
}

inline void Finish(bool submitted) {
  const std::unique_lock lock(state.mutex);
  if (!state.prepared) return;
  state.prepared = false;
  if (submitted) {
    state.history_slot = state.pending_next_slot;
    state.history_valid = true;
    state.resolved_ready = true;
    state.resolved_scene = state.pending_scene;
    state.last_exposure = state.pending_exposure;
  } else {
    internal::ClearPublishedLocked();
  }
}

}  // namespace mgsv::atmosphere::fog::near_field

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_FOG_NEAR_FIELD_HPP_
