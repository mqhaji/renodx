// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_STATE_HPP_
#define RENODX_GAMES_MGSV_WATER_STATE_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../atmosphere/clouds/runtime.hpp"
#include "../atmosphere/sky/environment.hpp"
#include "../engine/exposure.hpp"
#include "../engine/frame_state.hpp"
#include "../engine/river_scroll.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/d3d11_resources.hpp"
#include "../rendering/live_shaders.hpp"
#include "../rendering/surface_record.hpp"
#include "../shared.h"

// What the water draws share: the inputs the mod adds to them, the images its
// passes keep between them, and each command list's record. panorama.hpp keeps
// what the screen has shown, ocean.hpp has the sea's draws, river.hpp those of
// rivers, ponds and puddles.
namespace mgsv::water {

// CUSTOM_MGSV_ENHANCED_WATER on the host, set at each Present.
inline std::atomic<bool> enhanced = false;

// The water draws' pixel shader input slot for the game's scene depth.
inline constexpr UINT SCENE_DEPTH_SLOT = 13u;
// The inputs the mod adds to the water draws on Enhanced, from
// ADDED_INPUT_SLOT on (water_common.hlsli, river.hlsli, ocean.hlsli).
inline constexpr UINT ADDED_INPUT_SLOT = 16u;
enum AddedInput : uint8_t {
  DEPTH_PYRAMID,
  SKY_ENVIRONMENT,
  SKY_LEVEL,
  CLOUD_SHADOW,
  CUBE_SKY,
  // lighting/shadows/terrain_shadows.hlsli.
  TERRAIN_SHADOW_NEAR,
  TERRAIN_SHADOW_FAR,
  TERRAIN_SHADOW_RECORD,
  PANORAMA,
  RIVER_FRAME,
  RIPPLE_LOSS,
  RAIN_COVER,
  ADDED_INPUTS,
};
// The sea's input in a slot that only the rivers use otherwise.
inline constexpr AddedInput SEA_SHADOW = TERRAIN_SHADOW_NEAR;
// The surface record's place among a river draw's outputs: after the two the
// river shaders write (the draws bind one render target or two), as a pixel
// shader's unordered-access views come after its render targets.
inline constexpr UINT SURFACE_RECORD_SLOT = 2u;
// Levels above the scene depth; a cell of the last is 128 pixels wide.
inline constexpr UINT DEPTH_PYRAMID_LEVELS = 7u;

using AddedInputs = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ADDED_INPUTS>;
using DepthPyramidInputs = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, DEPTH_PYRAMID_LEVELS>;
using DepthPyramidOutputs = std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, DEPTH_PYRAMID_LEVELS>;

// An image of the panorama: what is kept, which its update, the sea's shadow and
// the rivers read, and the update's output, copied over it in the same list. A list
// the game executes again so carries on from what the last execution kept.
struct PanoramaImage {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> kept;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> updated;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
};

struct State {
  std::shared_mutex mutex;
  // Water's depth pyramid: per cell, the nearest and the farthest raw depth.
  // Its mip 0 is half the scene depth's size. Empty when it could not be
  // created at that size.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
  DepthPyramidInputs level_inputs;
  DepthPyramidOutputs level_outputs;
  UINT depth_width = 0u;
  UINT depth_height = 0u;
  rendering::live_shaders::ComputeShader pyramid_shader;
  Microsoft::WRL::ComPtr<ID3D11Buffer> river_frame;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> river_frame_input;
  bool river_frame_failed = false;
  // The rain cover map, and a copy of the fog material that holds its place.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rain_cover_input;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 1> rain_cover_material;
  // The panorama (panorama.hlsli), and one texel that holds the camera's
  // position at its last update.
  PanoramaImage panorama;
  PanoramaImage panorama_center;
  uint64_t panorama_cut_generation = 0u;
  Microsoft::WRL::ComPtr<ID3D11Buffer> panorama_settings;
  rendering::live_shaders::ComputeShader panorama_shader;
  bool panorama_failed = false;
  // The structures' shadow on the sea, made from the panorama.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sea_shadow_input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> sea_shadow_output;
  rendering::live_shaders::ComputeShader sea_shadow_shader;
  bool sea_shadow_failed = false;
};
inline State state;

// What a command list's first tracing draw made for the others, and for which
// view build: the depth pyramid, the panorama's update, the river frame and,
// while temporal reconstruction runs, the surface record. Each list makes its
// own, so a list the game executes again makes them again, all but the river
// frame from that frame's images.
struct __declspec(uuid("3D6E2A57-9C41-4B8E-A0F2-5B7C1E94D863")) ListState {
  uint64_t scene = 0u;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> panorama_input;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> river_frame_input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> record_output;
  // The ocean draws' added inputs, and the view builds they, the structures'
  // shadow, and the surface record were found for.
  uint64_t ocean_scene = 0u;
  uint64_t ocean_panorama_scene = 0u;
  uint64_t ocean_record_scene = 0u;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> ocean_record_output;
  AddedInputs ocean_inputs;
};

// river_frame in river.hlsli: what a frame brings to the river draws. The rain
// cover's place is copied in on the GPU, from the frame's fog draw. The
// engine's latest scroll steps are counted only while the surface record is
// kept, newest first.
struct RiverFrame {
  float step_count = 0.f;
  float rain_strength = 0.f;
  float seconds = 0.f;
  float padding = 0.f;
  std::array<float, 4> rain_cover_place = {};
  std::array<engine::river_scroll::Step, engine::river_scroll::STEPS> steps = {};
};

inline RiverFrame BuildRiverFrame(bool has_rain_cover, bool has_surface_record) {
  RiverFrame uploaded;
  const auto& history = engine::river_scroll::history;
  const std::shared_lock lock(engine::river_scroll::history.mutex);
  // Without the cover, rain would fall under roofs.
  uploaded.rain_strength = (has_rain_cover ? history.rain_strength : 0.f);
  uploaded.seconds = history.seconds;
  if (has_surface_record) {
    uploaded.step_count = static_cast<float>(std::min<uint64_t>(history.updates, uploaded.steps.size()));
  }
  for (size_t index = 0u; index < uploaded.steps.size(); ++index) {
    uploaded.steps[index] = history.steps[(history.next + uploaded.steps.size() - 1u - index) % uploaded.steps.size()];
  }
  return uploaded;
}

// The inputs that the water draw in progress on this thread displaced.
inline thread_local rendering::d3d11_resources::DisplacedInputs<ADDED_INPUT_SLOT, ADDED_INPUTS> displaced_inputs;
// Whether that draw bound the surface record.
inline thread_local bool record_bound = false;

// Recorded lists and each context's ListState hold the pyramid, the panorama,
// the sea's shadow and the surface record until recorded again.
inline void Destroy() {
  {
    const std::unique_lock lock(rendering::surface_record::state.mutex);
    rendering::surface_record::state.image = {};
    rendering::surface_record::state.width = 0u;
    rendering::surface_record::state.height = 0u;
  }
  const std::unique_lock lock(state.mutex);
  state.pyramid_input.Reset();
  state.level_inputs = {};
  state.level_outputs = {};
  state.depth_width = 0u;
  state.depth_height = 0u;
  state.pyramid_shader = {};
  state.river_frame.Reset();
  state.river_frame_input.Reset();
  state.river_frame_failed = false;
  state.rain_cover_input.Reset();
  state.rain_cover_material = {};
  state.panorama = {};
  state.panorama_center = {};
  state.panorama_cut_generation = 0u;
  state.panorama_settings.Reset();
  state.panorama_shader = {};
  state.panorama_failed = false;
  state.sea_shadow_input.Reset();
  state.sea_shadow_output.Reset();
  state.sea_shadow_shader = {};
  state.sea_shadow_failed = false;
}

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->create_private_data<ListState>();
  }
}

// A deferred context starts its next list.
inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* list_state = cmd_list->get_private_data<ListState>(); list_state != nullptr) {
    *list_state = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    cmd_list->destroy_private_data<ListState>();
  }
}

// The clouds' shadow and, once filled while the sky draws show the physical
// sky, the sky environment map with its level texels.
inline AddedInputs LightInputs() {
  AddedInputs inputs = {};
  inputs[CLOUD_SHADOW] = atmosphere::clouds::GetShadowMap();
  auto sky = atmosphere::sky::GetEnvironmentInputs();
  inputs[SKY_ENVIRONMENT] = std::move(sky.map);
  inputs[SKY_LEVEL] = std::move(sky.level);
  return inputs;
}

// Binds a water draw's added inputs and keeps the views they displace for
// OnWaterDrawn.
inline void BindAddedInputs(ID3D11DeviceContext* context, const AddedInputs& inputs) {
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> bound = {};
  std::ranges::transform(inputs, bound.begin(), [](const auto& view) { return view.Get(); });
  displaced_inputs.Replace(context, bound);
}

// Creates or reuses the shared FP32 water surface record at render size.
inline Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> EnsureSurfaceRecord(
    ID3D11Device* device, ID3D11DeviceContext* context, UINT width, UINT height, bool require_enhanced) {
  if (device == nullptr || context == nullptr || width == 0u || height == 0u) return nullptr;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> record_output;
  bool record_created = false;
  {
    const std::unique_lock lock(rendering::surface_record::state.mutex);
    if (require_enhanced && !enhanced.load(std::memory_order_acquire)) return nullptr;
    if (rendering::surface_record::state.width != width || rendering::surface_record::state.height != height) {
      rendering::surface_record::state.width = width;
      rendering::surface_record::state.height = height;
      // FP32 preserves reverse-Z depth precision for distant ocean surfaces.
      record_created = rendering::d3d11_resources::CreateImage(device, width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, &rendering::surface_record::state.image);
      if (!record_created) {
        reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the surface record; water leaves depth and flow unset for reconstruction.");
      }
    }
    record_output = rendering::surface_record::state.image.output;
  }
  // A new texture's contents are undefined, and Present clears only from the
  // next frame on.
  if (record_created && record_output != nullptr) {
    const std::array<float, 4> no_water = {};
    context->ClearUnorderedAccessViewFloat(record_output.Get(), no_water.data());
  }
  return record_output;
}

inline void BindSurfaceRecord(ID3D11DeviceContext* context, ID3D11UnorderedAccessView* record_output) {
  if (context == nullptr || record_output == nullptr) return;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
  context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), nullptr);
  const bool slot_free = std::ranges::all_of(targets.begin() + SURFACE_RECORD_SLOT, targets.end(), [](const auto* target) { return target == nullptr; });
  for (auto* target : targets) {
    if (target != nullptr) {
      target->Release();
    }
  }
  if (slot_free) {
    context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, &record_output, nullptr);
    record_bound = true;
  }
}

inline void OnWaterDrawn(reshade::api::command_list* cmd_list) {
  if (!displaced_inputs.active && !record_bound) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (displaced_inputs.active) {
    displaced_inputs.Restore(context);
  }
  if (record_bound) {
    ID3D11UnorderedAccessView* const no_output = nullptr;
    context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, &no_output, nullptr);
    record_bound = false;
  }
}

// Performs cut resets and live CPU-to-GPU buffer uploads on the immediate
// context so replayed deferred command lists never bake resets or stale values.
inline void OnPresent(ID3D11DeviceContext* immediate) {
  if (immediate == nullptr || !enhanced.load(std::memory_order_acquire)) return;
  const uint64_t cut_generation = engine::frame_state::Get().cut_generation;
  const auto exposure = engine::exposure::Latest();
  PanoramaImage panorama;
  PanoramaImage panorama_center;
  Microsoft::WRL::ComPtr<ID3D11Buffer> panorama_settings;
  Microsoft::WRL::ComPtr<ID3D11Buffer> river_frame;
  bool has_rain_cover = false;
  bool reset_panorama = false;
  {
    const std::unique_lock lock(state.mutex);
    if (state.panorama.input != nullptr) {
      reset_panorama = (state.panorama_cut_generation != cut_generation);
      state.panorama_cut_generation = cut_generation;
      panorama = state.panorama;
      panorama_center = state.panorama_center;
    }
    panorama_settings = state.panorama_settings;
    river_frame = state.river_frame;
    has_rain_cover = (state.rain_cover_material[0] != nullptr);
  }
  if (reset_panorama && panorama.output != nullptr && panorama_center.output != nullptr) {
    constexpr std::array<float, 4> cleared = {};
    immediate->ClearUnorderedAccessViewFloat(panorama.output.Get(), cleared.data());
    immediate->ClearUnorderedAccessViewFloat(panorama_center.output.Get(), cleared.data());
    immediate->CopyResource(panorama.kept.Get(), panorama.updated.Get());
    immediate->CopyResource(panorama_center.kept.Get(), panorama_center.updated.Get());
  }
  if (panorama_settings != nullptr) {
    ShaderInjectData settings = {};
    settings.post_scene_exposure_scale = ((exposure.active && exposure.post_scale > 0.f) ? exposure.post_scale : 1.f);
    immediate->UpdateSubresource(panorama_settings.Get(), 0u, nullptr, &settings, 0u, 0u);
  }
  if (river_frame != nullptr) {
    bool has_surface_record = false;
    {
      const std::shared_lock lock(rendering::surface_record::state.mutex);
      has_surface_record = reconstruction::state::IsEnabled() && rendering::surface_record::state.image.output != nullptr;
    }
    const RiverFrame uploaded = BuildRiverFrame(has_rain_cover, has_surface_record);
    immediate->UpdateSubresource(river_frame.Get(), 0u, nullptr, &uploaded, 0u, 0u);
  }
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_STATE_HPP_
