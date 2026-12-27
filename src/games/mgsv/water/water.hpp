// SPDX-License-Identifier: MIT
#ifndef MGSV_WATER_WATER_HPP_
#define MGSV_WATER_WATER_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../../utils/settings.hpp"
#include "../atmosphere/clouds/runtime.hpp"
#include "../engine/render_targets.hpp"
#include "../engine/river_scroll.hpp"
#include "../engine/sky_state.hpp"
#include "../engine/views.hpp"
#include "../lighting/shadows/terrain_shadows.hpp"
#include "../reconstruction/state.hpp"
#include "../rendering/d3d11_state.hpp"
#include "../rendering/live_shaders.hpp"
#include "../shared.h"
#include "../sky/runtime.hpp"
#include "surface_record.hpp"

// The game draws rivers, ponds, puddles and a helicopter's downwash on water
// with one shader family (water/river.hlsli). The ports match the game's
// shaders and replace them in the presented main view only. The Fourier ocean's
// ports (water/ocean.hlsli) replace the game's in every view.
namespace mgsv::water {

struct RiverShader {
  const char* name;
  // The port's hash, then its twin's.
  std::array<uint32_t, 2> hashes;
  std::span<const uint8_t> code;
  // On Enhanced, traces mirror rays and writes the surface record (river.hlsli).
  bool traces = false;
};

// The variants that read normal maps with x in alpha and y in green; the six
// that read plain normal maps never draw on PC.
inline constexpr auto RIVER_SHADERS = std::to_array<RiverShader>({
    {.name = "Prim_TppRiverModelShHnmRpl", .hashes = {0x66C42673u, 0xA9707908u}, .code = __0x66C42673, .traces = true},
    {.name = "Prim_TppPrimRiverModelShHnm", .hashes = {0xB2A25A29u, 0x58320B3Du}, .code = __0xB2A25A29, .traces = true},
    {.name = "Prim_TppPrimRiverTlHnmRpl", .hashes = {0x923A5659u, 0x29608C84u}, .code = __0x923A5659, .traces = true},
    {.name = "Prim_TppPrimRiverTlHnm", .hashes = {0x8BE28A89u, 0xE5F7F3CEu}, .code = __0x8BE28A89, .traces = true},
    {.name = "Prim_TppPrimRiverOlHnm", .hashes = {0x4B890532u, 0x4EB7421Fu}, .code = __0x4B890532},
    {.name = "Prim_TppPrimRiverDownwHnm", .hashes = {0x8BA31473u, 0x3172782Du}, .code = __0x8BA31473},
});

inline bool UsesRiverPort(reshade::api::command_list* /*cmd_list*/) {
  return engine::views::IsPresentedMainView(engine::views::GetScope().owner);
}

// CUSTOM_MGSV_ENHANCED_WATER on the host, set at each Present.
inline std::atomic<bool> enhanced = false;

// The river draws' pixel shader input slots for the game's normal map, cube,
// scene copy and scene depth.
inline constexpr UINT NORMAL_MAP_SLOT = 1u;
inline constexpr UINT CUBE_SLOT = 2u;
inline constexpr UINT SCENE_COPY_SLOT = 3u;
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
// The sea's inputs in slots that only the rivers use otherwise.
inline constexpr AddedInput SEA_COVER_LIGHT = CUBE_SKY;
inline constexpr AddedInput SEA_SHADOW = TERRAIN_SHADOW_NEAR;
inline constexpr AddedInput SEA_COVER = PANORAMA;
// The surface record's place among a river draw's outputs: after the two the
// river shaders write (the draws bind one render target or two), as a pixel
// shader's unordered-access views come after its render targets.
inline constexpr UINT SURFACE_RECORD_SLOT = 2u;
// Levels above the scene depth; a cell of the last is 128 pixels wide.
inline constexpr UINT DEPTH_PYRAMID_LEVELS = 7u;
// Texels along a side of a cube's sky (river_cube_sky.cs_5_0.hlsl); its seven
// levels end at one texel (CUBE_SKY_LAST_LEVEL in river.hlsli).
inline constexpr UINT CUBE_SKY_TEXELS = 64u;
// Texels along a side of the panorama (panorama.hlsli): about 290 per radian.
inline constexpr UINT PANORAMA_TEXELS = 1024u;
// Texels along a side of the panorama's cover (panorama_cover.cs_5_0.hlsl), a
// quarter of the panorama's over PANORAMA_COVER_SPAN (panorama.hlsli), so that
// its texels are the sky environment map's size.
inline constexpr UINT PANORAMA_COVER_TEXELS = 384u;
// Texels along a side of the structures' shadow on the sea
// (panorama_shadow.cs_5_0.hlsl): SEA_SHADOW_TEXELS in panorama.hlsli.
inline constexpr UINT SEA_SHADOW_TEXELS = 1024u;
// Where the game's fog draw binds the rain cover map, and its material, whose
// fifth constant is the map's place (atmosphere/rain_cover.hlsli).
inline constexpr UINT FOG_RAIN_COVER_SLOT = 0u;
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 1> FOG_MATERIAL_RANGE = {{{.slot = 4u, .bytes = 80u}}};
inline constexpr UINT FOG_RAIN_COVER_PLACE = 64u;
// The water draws' pixel shader constant buffers that the panorama's update
// reads too (water_constants.hlsli): b0 to b5.
inline constexpr UINT PANORAMA_CONSTANT_BUFFERS = 6u;
// What a compute pass makes once from a texture of the river materials. It is
// kept with the texture as private data, so it lives as long.
enum TextureMap : uint8_t {
  // Where a cube shows sky (river_cube_sky.cs_5_0.hlsl).
  CUBE_SKY_MAP,
  // What a normal map's levels lose (river_ripple_loss.cs_5_0.hlsl).
  RIPPLE_LOSS_MAP,
  TEXTURE_MAPS,
};
inline constexpr std::array<GUID, TEXTURE_MAPS> TEXTURE_MAP_GUIDS = {
    GUID{.Data1 = 0x7c2e9b14, .Data2 = 0x5a3d, .Data3 = 0x4e61, .Data4 = {0x8f, 0x07, 0xb2, 0x4c, 0x91, 0xd6, 0x3a, 0x58}},
    GUID{.Data1 = 0x2f61d0a8, .Data2 = 0x93c7, .Data3 = 0x4b1f, .Data4 = {0xa5, 0x3e, 0x6d, 0x08, 0xf4, 0x7b, 0x21, 0xc9}},
};

using AddedInputs = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ADDED_INPUTS>;
using DepthPyramidInputs = std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, DEPTH_PYRAMID_LEVELS>;
using DepthPyramidOutputs = std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, DEPTH_PYRAMID_LEVELS>;

// An image of the panorama: what is kept, which its update, its cover and the
// rivers read, and the update's output, copied over it in the same list. A list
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
  // The panorama's cover and its light, which the sea reads, with their blurred
  // levels.
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> cover_inputs;
  std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, 2> cover_outputs;
  rendering::live_shaders::ComputeShader cover_shader;
  bool cover_failed = false;
  // The structures' shadow on the sea, made from the panorama with the cover.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sea_shadow_input;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> sea_shadow_output;
  rendering::live_shaders::ComputeShader sea_shadow_shader;
};
inline State state;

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
  // The ocean draws' added inputs, and the view builds they and the panorama's
  // cover among them were found for.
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
// its cover and the surface record until recorded again.
inline void Destroy() {
  {
    const std::unique_lock lock(surface_record::state.mutex);
    surface_record::state.input.Reset();
    surface_record::state.output.Reset();
    surface_record::state.width = 0u;
    surface_record::state.height = 0u;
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
  state.cover_inputs = {};
  state.cover_outputs = {};
  state.cover_shader = {};
  state.cover_failed = false;
  state.sea_shadow_input.Reset();
  state.sea_shadow_output.Reset();
  state.sea_shadow_shader = {};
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

// Water on Enhanced needs the RenoDX tone mapper (CUSTOM_MGSV_ENHANCED_WATER):
// under the Vanilla tone mapper the scene copy holds the game's tone curve.
inline void AppendSettings(renodx::utils::settings::Settings* registry, ShaderInjectData* shader_injection) {
  if (std::ranges::any_of(*registry, [](const auto* setting) { return setting->key == "WaterMode"; })) return;
  const auto is_enabled = [shader_injection] { return shader_injection->tone_map_type != 0.f; };
  registry->insert(
      std::ranges::find_if(*registry, [](const auto* setting) { return setting->section == "Options"; }),
      {
          new renodx::utils::settings::Setting{
              .value_type = renodx::utils::settings::SettingValueType::TEXT,
              .label = "Water needs the RenoDX tone mapper. Set Tone Mapper to RenoDX to use these settings.",
              .section = "Water",
              .tint = 0xFF0000,
              .is_visible = [shader_injection] { return shader_injection->tone_map_type == 0.f; },
          },
          new renodx::utils::settings::Setting{
              .key = "WaterMode",
              .binding = &shader_injection->water_mode,
              .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
              .default_value = 1.f,
              .label = "Water",
              .section = "Water",
              .tooltip = "Enhanced makes rivers, ponds and puddles look like water. Shallow water shows its bed, darker and bent by the surface, and deep water hides it. Water reflects what is on screen, the banks, trees, people and sky, more at a low angle and less when looking down into it; with Sky on Enhanced, it reflects the actual sky beyond the screen too. It also keeps what the screen has shown around you, so reflections carry on behind your character and past the screen's edge where you have looked before. Sunlight on water follows the clouds, the weather and the shadows around it, far away too with Shadows on Enhanced, and in sunlit shallow water the ripples cast moving bright patches on the bed. Rain leaves rings on the water. Fog over water is as smooth as over land. With Sky on Enhanced, the sea takes its color from the sun, the moon and the sky, mirrors the sky and, softly, the platforms, and glitters in sunlight and moonlight.",
              .labels = {"Vanilla", "Enhanced"},
              .is_enabled = is_enabled,
          },
          new renodx::utils::settings::Setting{
              .key = "WaterCaustics",
              .binding = &shader_injection->water_caustics,
              .default_value = 100.f,
              .label = "Caustics",
              .section = "Water (Advanced)",
              .tooltip = "How strongly ripples focus sunlight into moving bright patches on the bed of shallow water. 0% turns them off.",
              .max = 100.f,
              .format = "%.0f%%",
              .is_enabled = is_enabled,
              .parse = [](float value) { return value * 0.01f; },
              .is_visible = [shader_injection] { return shader_injection->water_mode >= 0.5f; },
          },
          new renodx::utils::settings::Setting{
              .key = "WaterDebugView",
              .binding = &shader_injection->water_debug_view,
              .value_type = renodx::utils::settings::SettingValueType::INTEGER,
              .default_value = 0.f,
              .label = "Water Debug View",
              .section = "Water (Advanced)",
              .tooltip = "Reflections shows what rivers, ponds and puddles reflect: the scene where a ray met it, tinted yellow where the screen no longer shows it and what it showed earlier is used, green where a ray ran behind something and what shows beside it stands in, red where a ray ended behind something and the sky or the game's reflection stands in, blue where a ray missed and the sky stands in, and dark blue where the game's reflection stands in. Panorama shows only what the screen showed earlier, for every ray: red where nothing is known, blue for the sky. Caustics shows how much the ripples focus the sun's light on the bed, in shade too: mid gray is no change.",
              .labels = {"Off", "Reflections", "Panorama", "Caustics"},
              .is_enabled = is_enabled,
              .is_visible = [shader_injection] { return shader_injection->water_mode >= 0.5f; },
          },
      });
}

// The clouds' shadow and, once filled while the sky draws show the physical
// sky, the sky environment map with its level texels.
inline AddedInputs LightInputs() {
  AddedInputs inputs = {};
  inputs[CLOUD_SHADOW] = atmosphere::clouds::GetShadowMap();
  if (engine::sky_state::physical_sky_drawn.load(std::memory_order_acquire)) {
    const std::unique_lock lock(sky::environment.mutex);
    if (sky::environment.fills != 0u) {
      inputs[SKY_ENVIRONMENT] = sky::environment.input;
      inputs[SKY_LEVEL] = sky::environment.level_input;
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

// Records the panorama's update (panorama.cs_5_0.hlsl) from the scene depth and
// a scene copy, with a water draw's constants. The caller keeps the list's
// compute state. sky_level: the sky's level texels for a draw of the sea,
// nothing for a river's. Returns the panorama, or nothing without one.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> UpdatePanorama(ID3D11DeviceContext* context, ID3D11ShaderResourceView* scene_depth, ID3D11ShaderResourceView* scene_copy, ID3D11ShaderResourceView* sky_level) {
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  PanoramaImage panorama;
  PanoramaImage panorama_center;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> panorama_shader;
  {
    const std::unique_lock lock(state.mutex);
    // Setting Water to Vanilla since the draw's check has released the state.
    if (!enhanced.load(std::memory_order_acquire)) return nullptr;
    if (state.panorama.input == nullptr && !state.panorama_failed) {
      // Zeros: nothing seen yet, and no position.
      const std::vector<uint8_t> zeros(static_cast<size_t>(PANORAMA_TEXELS) * PANORAMA_TEXELS * 16u);
      const D3D11_SUBRESOURCE_DATA nothing_seen = {.pSysMem = zeros.data(), .SysMemPitch = PANORAMA_TEXELS * 16u};
      for (auto* image : {&state.panorama, &state.panorama_center}) {
        const UINT texels = image == &state.panorama ? PANORAMA_TEXELS : 1u;
        // Full floats: half floats hold neither a position in the game's
        // world nor a far distance finely enough to follow a slow camera.
        const D3D11_TEXTURE2D_DESC description = {
            .Width = texels,
            .Height = texels,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        };
        state.panorama_failed = state.panorama_failed
                                || FAILED(device->CreateTexture2D(&description, &nothing_seen, &image->kept))
                                || FAILED(device->CreateShaderResourceView(image->kept.Get(), nullptr, &image->input))
                                || FAILED(device->CreateTexture2D(&description, &nothing_seen, &image->updated))
                                || FAILED(device->CreateUnorderedAccessView(image->updated.Get(), nullptr, &image->output));
      }
      if (state.panorama_failed) {
        state.panorama = {};
        state.panorama_center = {};
        reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the panorama; rivers reflect only what is on screen, and the sea also reflects sky that something hides.");
      }
    }
    rendering::live_shaders::Update(device.Get(), "panorama", __panorama, &state.panorama_shader);
    if (state.panorama.input != nullptr) {
      panorama = state.panorama;
      panorama_center = state.panorama_center;
      panorama_shader = state.panorama_shader.shader;
    }
  }
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
  if (panorama_shader != nullptr && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
    const std::array<ID3D11UnorderedAccessView*, 2> outputs = {panorama.output.Get(), panorama_center.output.Get()};
    // The draw's constants, each from where its bound range starts.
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
    // The engine draws its object motion image while temporal reconstruction is on (engine/motion_vectors.hpp).
    const auto object_motion = reconstruction::state::IsEnabled()
                                   ? engine::render_targets::ReadFrameImages()[static_cast<size_t>(engine::render_targets::FrameTarget::OBJECT_VELOCITY)].shader_view
                                   : Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>();
    const std::array<ID3D11ShaderResourceView*, 6> sources = {scene_copy, scene_depth, panorama.input.Get(), panorama_center.input.Get(), object_motion.Get(), sky_level};
    context->CSSetShader(panorama_shader.Get(), nullptr, 0u);
    context->CSSetShaderResources(0u, static_cast<UINT>(sources.size()), sources.data());
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
    context->Dispatch(PANORAMA_TEXELS / 8u, PANORAMA_TEXELS / 8u, 1u);
    context->CopyResource(panorama.kept.Get(), panorama.updated.Get());
    context->CopyResource(panorama_center.kept.Get(), panorama_center.updated.Get());
    return panorama.input;
  }
  return nullptr;
}

// On Enhanced the ocean ports read the added inputs in every view, so each
// draw binds them: none outside the presented main view, which keeps the
// game's sea there (ocean.hlsli), and in it the light's and the panorama's
// cover, which a list's first ocean draws for a view build find for the
// hundreds that follow. reads_scene_depth: whether the draw's shader does; the
// far sea's does not.
inline bool OnOceanDraw(reshade::api::command_list* cmd_list, bool reads_scene_depth) {
  if (!enhanced.load(std::memory_order_acquire)) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  auto* list_state = cmd_list->get_private_data<ListState>();
  const auto owner = engine::views::GetScope().owner;
  if (list_state == nullptr || !engine::views::IsPresentedMainView(owner)) {
    BindAddedInputs(context, {});
    return true;
  }
  if (list_state->ocean_scene != owner.scene) {
    list_state->ocean_scene = owner.scene;
    list_state->ocean_inputs = LightInputs();
  }
  // The sea reads the cover only where it reflects the sky environment map.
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
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> cover_inputs;
    std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, 2> cover_outputs;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cover_shader;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sea_shadow_input;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> sea_shadow_output;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> sea_shadow_shader;
    if (panorama != nullptr) {
      const std::unique_lock lock(state.mutex);
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      // Setting Water to Vanilla since the check above has released the state.
      const bool keeps_state = enhanced.load(std::memory_order_acquire);
      if (keeps_state && state.cover_inputs.front() == nullptr && !state.cover_failed) {
        for (size_t index = 0u; index < state.cover_inputs.size(); ++index) {
          const D3D11_TEXTURE2D_DESC description = {
              .Width = PANORAMA_COVER_TEXELS,
              .Height = PANORAMA_COVER_TEXELS,
              .MipLevels = 0u,
              .ArraySize = 1u,
              .Format = index == 0u ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT,
              .SampleDesc = {.Count = 1u},
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET,
              .MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS,
          };
          Microsoft::WRL::ComPtr<ID3D11Texture2D> cover;
          state.cover_failed = state.cover_failed
                               || FAILED(device->CreateTexture2D(&description, nullptr, &cover))
                               || FAILED(device->CreateShaderResourceView(cover.Get(), nullptr, &state.cover_inputs[index]))
                               || FAILED(device->CreateUnorderedAccessView(cover.Get(), nullptr, &state.cover_outputs[index]));
        }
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
        state.cover_failed = state.cover_failed
                             || FAILED(device->CreateTexture2D(&sea_shadow_description, nullptr, &sea_shadow))
                             || FAILED(device->CreateShaderResourceView(sea_shadow.Get(), &sea_shadow_input_description, &state.sea_shadow_input))
                             || FAILED(device->CreateUnorderedAccessView(sea_shadow.Get(), &sea_shadow_output_description, &state.sea_shadow_output));
        if (state.cover_failed) {
          state.cover_inputs = {};
          state.cover_outputs = {};
          state.sea_shadow_input.Reset();
          state.sea_shadow_output.Reset();
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the panorama's cover; the sea reflects the sky and the sun where something stands in front of them.");
        }
      }
      if (keeps_state) {
        rendering::live_shaders::Update(device.Get(), "panorama_cover", __panorama_cover, &state.cover_shader);
        rendering::live_shaders::Update(device.Get(), "panorama_shadow", __panorama_shadow, &state.sea_shadow_shader);
      }
      cover_inputs = state.cover_inputs;
      cover_outputs = state.cover_outputs;
      cover_shader = state.cover_shader.shader;
      sea_shadow_input = state.sea_shadow_input;
      sea_shadow_output = state.sea_shadow_output;
      sea_shadow_shader = state.sea_shadow_shader.shader;
    }
    if (cover_inputs.front() != nullptr && cover_shader != nullptr) {
      const std::array<ID3D11UnorderedAccessView*, 2> outputs = {cover_outputs[0].Get(), cover_outputs[1].Get()};
      context->CSSetShader(cover_shader.Get(), nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      context->CSSetShaderResources(0u, 1u, panorama.GetAddressOf());
      context->Dispatch(PANORAMA_COVER_TEXELS / 8u, PANORAMA_COVER_TEXELS / 8u, 1u);
      const std::array<ID3D11UnorderedAccessView*, 2> no_outputs = {};
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(no_outputs.size()), no_outputs.data(), nullptr);
      context->GenerateMips(cover_inputs[0].Get());
      context->GenerateMips(cover_inputs[1].Get());
      list_state->ocean_inputs[SEA_COVER] = std::move(cover_inputs[0]);
      list_state->ocean_inputs[SEA_COVER_LIGHT] = std::move(cover_inputs[1]);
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

// Keeps the rain cover map and its place from the presented main view's fog
// draw. The game draws the map while it rains, from the camera of each frame,
// and the fog early in the frame, before any water.
inline void OnFogDraw(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rain_cover;
  context->PSGetShaderResources(FOG_RAIN_COVER_SLOT, 1u, &rain_cover);
  const std::unique_lock lock(state.mutex);
  // Setting Water to Vanilla since the check above has released the state.
  if (!enhanced.load(std::memory_order_acquire) || rain_cover == nullptr) return;
  if (!rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, FOG_MATERIAL_RANGE, state.rain_cover_material)) return;
  state.rain_cover_input = std::move(rain_cover);
}

// Logs each hash's first draw: most variants have not been seen drawing, and
// which hash of a pair the game runs is not known in advance. On Enhanced in
// the presented main view, binds the inputs the mod adds; what a list's first
// tracing draw makes for the others is in ListState.
inline void OnRiverDraw(reshade::api::command_list* cmd_list, size_t shader, size_t hash_index) {
  static std::array<std::array<std::atomic_flag, 2>, RIVER_SHADERS.size()> drawn = {};
  if (!drawn[shader][hash_index].test_and_set(std::memory_order_relaxed)) {
    reshade::log::message(reshade::log::level::info, std::format("MgsvWater: {} (0x{:08X}) drew for the first time.", RIVER_SHADERS[shader].name, RIVER_SHADERS[shader].hashes[hash_index]).c_str());
  }
  if (!enhanced.load(std::memory_order_acquire) || !UsesRiverPort(cmd_list)) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const bool traces = RIVER_SHADERS[shader].traces;
  AddedInputs inputs = LightInputs();
  if (shadows::terrain::enabled.load(std::memory_order_acquire)) {
    const std::shared_lock lock(shadows::terrain::state.mutex);
    inputs[TERRAIN_SHADOW_NEAR] = shadows::terrain::state.level_inputs[1];
    inputs[TERRAIN_SHADOW_FAR] = shadows::terrain::state.level_inputs[0];
    inputs[TERRAIN_SHADOW_RECORD] = shadows::terrain::state.record_input;
  }
  {
    const std::shared_lock lock(state.mutex);
    inputs[RAIN_COVER] = state.rain_cover_input;
  }
  for (size_t map = 0u; map < TEXTURE_MAPS && traces; ++map) {
    // A cube's sky goes with the sky environment map.
    if (map == CUBE_SKY_MAP && inputs[SKY_ENVIRONMENT] == nullptr) continue;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source;
    context->PSGetShaderResources(map == CUBE_SKY_MAP ? CUBE_SLOT : NORMAL_MAP_SLOT, 1u, &source);
    if (source == nullptr) continue;
    Microsoft::WRL::ComPtr<ID3D11Resource> texture;
    source->GetResource(&texture);
    Microsoft::WRL::ComPtr<IUnknown> made;
    UINT bytes = sizeof(IUnknown*);
    if (SUCCEEDED(texture->GetPrivateData(TEXTURE_MAP_GUIDS[map], &bytes, made.ReleaseAndGetAddressOf()))) {
      made.As(&inputs[map == CUBE_SKY_MAP ? CUBE_SKY : RIPPLE_LOSS]);
    } else {
      const std::unique_lock lock(state.mutex);
      auto& unmapped = state.unmapped[map];
      // Setting Water to Vanilla since the check above has released the state.
      if (enhanced.load(std::memory_order_acquire) && !state.maps_failed[map] && std::ranges::find(unmapped, source) == unmapped.end()) {
        unmapped.push_back(source);
      }
    }
  }
  BindAddedInputs(context, inputs);

  if (!traces) return;
  auto* list_state = cmd_list->get_private_data<ListState>();
  if (list_state == nullptr) return;
  const uint64_t scene = engine::views::GetScope().owner.scene;
  const bool first_draw = list_state->scene != scene;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_copy;
  D3D11_TEXTURE2D_DESC depth_description = {};
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  if (first_draw) {
    context->PSGetShaderResources(SCENE_DEPTH_SLOT, 1u, &scene_depth);
    if (scene_depth == nullptr) return;
    context->PSGetShaderResources(SCENE_COPY_SLOT, 1u, &scene_copy);
    list_state->scene = scene;
    list_state->pyramid_input.Reset();
    list_state->panorama_input.Reset();
    list_state->record_output.Reset();
    list_state->river_frame_input.Reset();
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    scene_depth->GetResource(&depth_resource);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    if (FAILED(depth_resource.As(&depth_texture))) return;
    depth_texture->GetDesc(&depth_description);
    context->GetDevice(&device);
  }
  if (first_draw && reconstruction::state::IsEnabled()) {
    bool record_created = false;
    {
      const std::unique_lock lock(surface_record::state.mutex);
      // Setting Water to Vanilla since the check above has released the record.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (surface_record::state.width != depth_description.Width || surface_record::state.height != depth_description.Height) {
        surface_record::state.width = depth_description.Width;
        surface_record::state.height = depth_description.Height;
        surface_record::state.input.Reset();
        surface_record::state.output.Reset();
        const D3D11_TEXTURE2D_DESC record_description = {
            .Width = depth_description.Width,
            .Height = depth_description.Height,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D11Texture2D> record;
        record_created = SUCCEEDED(device->CreateTexture2D(&record_description, nullptr, &record))
                         && SUCCEEDED(device->CreateShaderResourceView(record.Get(), nullptr, &surface_record::state.input))
                         && SUCCEEDED(device->CreateUnorderedAccessView(record.Get(), nullptr, &surface_record::state.output));
        if (!record_created) {
          surface_record::state.input.Reset();
          surface_record::state.output.Reset();
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the surface record; flowing water keeps motion vectors that say it is still.");
        }
      }
      list_state->record_output = surface_record::state.output;
    }
    // A new texture's contents are undefined, and Present clears only from the
    // next frame on.
    if (record_created) {
      const std::array<float, 4> no_water = {};
      context->ClearUnorderedAccessViewFloat(list_state->record_output.Get(), no_water.data());
    }
  }
  if (first_draw) {
    Microsoft::WRL::ComPtr<ID3D11Buffer> river_frame;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> river_frame_input;
    Microsoft::WRL::ComPtr<ID3D11Buffer> rain_cover_material;
    {
      const std::unique_lock lock(state.mutex);
      // Setting Water to Vanilla since the check above has released the state.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (state.river_frame == nullptr && !state.river_frame_failed) {
        const D3D11_BUFFER_DESC frame_description = {.ByteWidth = sizeof(RiverFrame), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        D3D11_SHADER_RESOURCE_VIEW_DESC frame_view = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
        frame_view.Buffer.NumElements = sizeof(RiverFrame) / (4u * sizeof(float));
        if (FAILED(device->CreateBuffer(&frame_description, nullptr, &state.river_frame))
            || FAILED(device->CreateShaderResourceView(state.river_frame.Get(), &frame_view, &state.river_frame_input))) {
          state.river_frame.Reset();
          state.river_frame_input.Reset();
          state.river_frame_failed = true;
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the river frame; flowing water keeps motion vectors that say it is still, and rain leaves no rings.");
        }
      }
      river_frame = state.river_frame;
      river_frame_input = state.river_frame_input;
      rain_cover_material = state.rain_cover_material[0];
    }
    // The draws' offsets are this frame's, which the engine has updated by now.
    if (river_frame != nullptr) {
      RiverFrame uploaded;
      {
        const auto& history = engine::river_scroll::history;
        const std::shared_lock lock(engine::river_scroll::history.mutex);
        // Without the cover, rain would fall under roofs.
        uploaded.rain_strength = rain_cover_material != nullptr ? history.rain_strength : 0.f;
        uploaded.seconds = history.seconds;
        if (list_state->record_output != nullptr) {
          uploaded.step_count = static_cast<float>(std::min<uint64_t>(history.updates, uploaded.steps.size()));
        }
        for (size_t index = 0u; index < uploaded.steps.size(); ++index) {
          uploaded.steps[index] = history.steps[(history.next + uploaded.steps.size() - 1u - index) % uploaded.steps.size()];
        }
      }
      context->UpdateSubresource(river_frame.Get(), 0u, nullptr, &uploaded, 0u, 0u);
      if (rain_cover_material != nullptr) {
        const D3D11_BOX place = {.left = FOG_RAIN_COVER_PLACE, .top = 0u, .front = 0u, .right = FOG_RAIN_COVER_PLACE + sizeof(RiverFrame::rain_cover_place), .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(river_frame.Get(), 0u, offsetof(RiverFrame, rain_cover_place), 0u, 0u, rain_cover_material.Get(), 0u, &place);
      }
      list_state->river_frame_input = std::move(river_frame_input);
    }
  }
  if (list_state->record_output != nullptr) {
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
    context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), nullptr);
    const bool slot_free = std::ranges::all_of(targets.begin() + SURFACE_RECORD_SLOT, targets.end(), [](const auto* target) { return target == nullptr; });
    for (auto* target : targets) {
      if (target != nullptr) {
        target->Release();
      }
    }
    if (slot_free) {
      context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, SURFACE_RECORD_SLOT, 1u, list_state->record_output.GetAddressOf(), nullptr);
      record_bound = true;
    }
  }
  if (first_draw) {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pyramid_input;
    DepthPyramidInputs level_inputs;
    DepthPyramidOutputs level_outputs;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> pyramid_shader;
    {
      const std::unique_lock lock(state.mutex);
      // Setting Water to Vanilla since the check above has released the state.
      if (!enhanced.load(std::memory_order_acquire)) return;
      if (state.depth_width != depth_description.Width || state.depth_height != depth_description.Height) {
        // Kept on failure too, so the next attempt waits for another size.
        state.depth_width = depth_description.Width;
        state.depth_height = depth_description.Height;
        state.pyramid_input.Reset();
        state.level_inputs = {};
        state.level_outputs = {};
        const D3D11_TEXTURE2D_DESC pyramid_description = {
            .Width = std::max(depth_description.Width >> 1u, 1u),
            .Height = std::max(depth_description.Height >> 1u, 1u),
            .MipLevels = std::clamp(static_cast<UINT>(std::bit_width(std::max(depth_description.Width >> 1u, depth_description.Height >> 1u))), 1u, DEPTH_PYRAMID_LEVELS),
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R32G32_FLOAT,
            .SampleDesc = {.Count = 1u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        };
        Microsoft::WRL::ComPtr<ID3D11Texture2D> pyramid;
        bool failed = FAILED(device->CreateTexture2D(&pyramid_description, nullptr, &pyramid))
                      || FAILED(device->CreateShaderResourceView(pyramid.Get(), nullptr, &state.pyramid_input));
        for (UINT level = 0u; level < pyramid_description.MipLevels && !failed; ++level) {
          const D3D11_SHADER_RESOURCE_VIEW_DESC level_input = {.Format = pyramid_description.Format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = level, .MipLevels = 1u}};
          const D3D11_UNORDERED_ACCESS_VIEW_DESC level_output = {.Format = pyramid_description.Format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D, .Texture2D = {.MipSlice = level}};
          failed = FAILED(device->CreateShaderResourceView(pyramid.Get(), &level_input, &state.level_inputs[level]))
                   || FAILED(device->CreateUnorderedAccessView(pyramid.Get(), &level_output, &state.level_outputs[level]));
        }
        if (failed) {
          state.pyramid_input.Reset();
          state.level_inputs = {};
          state.level_outputs = {};
          reshade::log::message(reshade::log::level::error, "MgsvWater: could not create the depth pyramid; water traces from pixel to pixel.");
        }
      }
      rendering::live_shaders::Update(device.Get(), "river_depth_mips", __river_depth_mips, &state.pyramid_shader);
      pyramid_input = state.pyramid_input;
      level_inputs = state.level_inputs;
      level_outputs = state.level_outputs;
      pyramid_shader = state.pyramid_shader.shader;
    }
    const auto compute_state = rendering::d3d11_compute_state::Capture(cmd_list);
    if (pyramid_input != nullptr && pyramid_shader != nullptr) {
      ID3D11UnorderedAccessView* const no_output = nullptr;
      context->CSSetShader(pyramid_shader.Get(), nullptr, 0u);
      for (UINT level = 0u; level < level_outputs.size() && level_outputs[level] != nullptr; ++level) {
        // The first level reads the scene depth, the others the level below.
        const std::array<ID3D11ShaderResourceView*, 2> level_sources = {(level == 0u ? scene_depth.Get() : nullptr), (level == 0u ? nullptr : level_inputs[level - 1u].Get())};
        context->CSSetShaderResources(0u, static_cast<UINT>(level_sources.size()), level_sources.data());
        context->CSSetUnorderedAccessViews(0u, 1u, level_outputs[level].GetAddressOf(), nullptr);
        const UINT width = std::max(depth_description.Width >> (level + 1u), 1u);
        const UINT height = std::max(depth_description.Height >> (level + 1u), 1u);
        context->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
      }
      list_state->pyramid_input = std::move(pyramid_input);
    }
    if (scene_copy != nullptr) {
      list_state->panorama_input = UpdatePanorama(context, scene_depth.Get(), scene_copy.Get(), nullptr);
    }
    rendering::d3d11_compute_state::Restore(cmd_list, compute_state);
  }
  context->PSSetShaderResources(ADDED_INPUT_SLOT + DEPTH_PYRAMID, 1u, list_state->pyramid_input.GetAddressOf());
  context->PSSetShaderResources(ADDED_INPUT_SLOT + PANORAMA, 1u, list_state->panorama_input.GetAddressOf());
  context->PSSetShaderResources(ADDED_INPUT_SLOT + RIVER_FRAME, 1u, list_state->river_frame_input.GetAddressOf());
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

// Makes the maps of the textures the river draws found without one, once per
// texture, in the immediate context at Present: a list the game executes again
// would make them again.
inline void MakeTextureMaps(reshade::api::command_list* cmd_list) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  const std::unique_lock lock(state.mutex);
  if (std::ranges::all_of(state.unmapped, [](const auto& sources) { return sources.empty(); })) return;
  if (state.point_clamp == nullptr) {
    const D3D11_SAMPLER_DESC sampler = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    state.maps_failed[CUBE_SKY_MAP] = FAILED(device->CreateSamplerState(&sampler, &state.point_clamp));
  }
  rendering::live_shaders::Update(device.Get(), "river_cube_sky", __river_cube_sky, &state.map_shaders[CUBE_SKY_MAP]);
  rendering::live_shaders::Update(device.Get(), "river_ripple_loss", __river_ripple_loss, &state.map_shaders[RIPPLE_LOSS_MAP]);
  const auto saved = rendering::d3d11_compute_state::Capture(cmd_list);
  context->CSSetSamplers(0u, 1u, state.point_clamp.GetAddressOf());
  for (size_t map = 0u; map < TEXTURE_MAPS; ++map) {
    const auto sources = std::exchange(state.unmapped[map], {});
    state.maps_failed[map] = state.maps_failed[map] || state.map_shaders[map].shader == nullptr;
    context->CSSetShader(state.map_shaders[map].shader.Get(), nullptr, 0u);
    for (const auto& source : sources) {
      if (state.maps_failed[map]) break;
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      source->GetResource(&resource);
      // A draw recorded before the texture's map was made asked for it again.
      UINT bytes = 0u;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      if (SUCCEEDED(resource->GetPrivateData(TEXTURE_MAP_GUIDS[map], &bytes, nullptr)) && bytes != 0u) continue;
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
      if (map == CUBE_SKY_MAP) {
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
      state.maps_failed[map] = FAILED(device->CreateTexture2D(&description, nullptr, &made))
                               || FAILED(device->CreateShaderResourceView(made.Get(), nullptr, &input))
                               || FAILED(device->CreateUnorderedAccessView(made.Get(), nullptr, &output));
      if (state.maps_failed[map]) break;
      context->CSSetShaderResources(0u, 1u, source.GetAddressOf());
      context->CSSetUnorderedAccessViews(0u, 1u, output.GetAddressOf(), nullptr);
      context->Dispatch(groups[0], groups[1], groups[2]);
      ID3D11UnorderedAccessView* const no_output = nullptr;
      context->CSSetUnorderedAccessViews(0u, 1u, &no_output, nullptr);
      if (map == CUBE_SKY_MAP) {
        context->GenerateMips(input.Get());
      }
      resource->SetPrivateDataInterface(TEXTURE_MAP_GUIDS[map], input.Get());
    }
    if (state.maps_failed[map] && !sources.empty()) {
      reshade::log::message(reshade::log::level::error, map == CUBE_SKY_MAP
                                                            ? "MgsvWater: could not mark where a river's cube shows sky; rivers keep the game's cube where rays miss."
                                                            : "MgsvWater: could not measure a river's normal map; far ripples do not blur its reflections.");
    }
  }
  rendering::d3d11_compute_state::Restore(cmd_list, saved);
}

}  // namespace mgsv::water

#endif  // MGSV_WATER_WATER_HPP_
