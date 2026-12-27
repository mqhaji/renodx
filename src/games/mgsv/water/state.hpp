// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_WATER_STATE_HPP_
#define RENODX_GAMES_MGSV_WATER_STATE_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../atmosphere/clouds/runtime.hpp"
#include "../atmosphere/sky/environment.hpp"
#include "../engine/sky_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../rendering/surface_record.hpp"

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
// What a compute pass makes once from a texture of the river materials. It is
// kept with the texture as private data, so it lives as long.
enum TextureMap : uint8_t {
  // Where a cube shows sky (river_cube_sky.cs_5_0.hlsl).
  CUBE_SKY_MAP,
  // What a normal map's levels lose (river_ripple_loss.cs_5_0.hlsl).
  RIPPLE_LOSS_MAP,
  TEXTURE_MAPS,
};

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
  // The textures the river draws found without their map, for the next Present.
  std::array<std::vector<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>>, TEXTURE_MAPS> unmapped;
  std::array<rendering::live_shaders::ComputeShader, TEXTURE_MAPS> map_shaders;
  std::array<bool, TEXTURE_MAPS> maps_failed = {};
  Microsoft::WRL::ComPtr<ID3D11SamplerState> point_clamp;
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
  // The ocean draws' added inputs, and the view builds they and the structures'
  // shadow among them were found for.
  uint64_t ocean_scene = 0u;
  uint64_t ocean_panorama_scene = 0u;
  AddedInputs ocean_inputs;
};

// The views the water draw in progress on this thread had from
// ADDED_INPUT_SLOT on.
inline thread_local std::optional<AddedInputs> displaced_inputs;
// Whether that draw bound the surface record.
inline thread_local bool record_bound = false;

// Recorded lists and each context's ListState hold the pyramid, the panorama,
// the sea's shadow and the surface record until recorded again.
inline void Destroy() {
  {
    const std::unique_lock lock(rendering::surface_record::state.mutex);
    rendering::surface_record::state.input.Reset();
    rendering::surface_record::state.output.Reset();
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
  state.unmapped = {};
  state.map_shaders = {};
  state.maps_failed = {};
  state.point_clamp.Reset();
  state.river_frame.Reset();
  state.river_frame_input.Reset();
  state.river_frame_failed = false;
  state.rain_cover_input.Reset();
  state.rain_cover_material = {};
  state.panorama = {};
  state.panorama_center = {};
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
  if (engine::sky_state::physical_sky_drawn.load(std::memory_order_acquire)) {
    const std::unique_lock lock(atmosphere::sky::environment.mutex);
    if (atmosphere::sky::environment.fills != 0u) {
      inputs[SKY_ENVIRONMENT] = atmosphere::sky::environment.input;
      inputs[SKY_LEVEL] = atmosphere::sky::environment.level_input;
    }
  }
  return inputs;
}

// Binds a water draw's added inputs and keeps the views they displace for
// OnWaterDrawn.
inline void BindAddedInputs(ID3D11DeviceContext* context, const AddedInputs& inputs) {
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> previous = {};
  context->PSGetShaderResources(ADDED_INPUT_SLOT, ADDED_INPUTS, previous.data());
  auto& saved = displaced_inputs.emplace();
  for (size_t index = 0u; index < previous.size(); ++index) {
    saved[index].Attach(previous[index]);
  }
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> bound = {};
  std::ranges::transform(inputs, bound.begin(), [](const auto& view) { return view.Get(); });
  context->PSSetShaderResources(ADDED_INPUT_SLOT, ADDED_INPUTS, bound.data());
}

inline void OnWaterDrawn(reshade::api::command_list* cmd_list) {
  if (!displaced_inputs.has_value()) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11ShaderResourceView*, ADDED_INPUTS> previous = {};
  std::ranges::transform(*displaced_inputs, previous.begin(), [](const auto& view) { return view.Get(); });
  context->PSSetShaderResources(ADDED_INPUT_SLOT, ADDED_INPUTS, previous.data());
  displaced_inputs.reset();
  if (record_bound) {
    ID3D11UnorderedAccessView* const no_output = nullptr;
    context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, &no_output, nullptr);
    record_bound = false;
  }
}

}  // namespace mgsv::water

#endif  // RENODX_GAMES_MGSV_WATER_STATE_HPP_
