// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_FOG_STATE_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_FOG_STATE_HPP_

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include <d3d11.h>
#include <wrl/client.h>

#include "../../engine/views.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/live_shaders.hpp"

// What the Enhanced fog's parts share: the settings Present last read, the
// inputs kept from the game's draws and the passes' images. volume.hpp fills the
// volume from them, spot_shadows.hpp copies the spot lights' shadow maps into
// them and particles.hpp gives the lit particles the fog's sun visibility.
namespace mgsv::atmosphere::fog {

// Present stores here whether Fog is Enhanced, so every pass recorded for
// one frame reads the same answer without taking the settings lock.
inline std::atomic<bool> volumetric = false;

// The settings under Atmosphere (Advanced), as Present last read them. The
// local lights' strength is zero while Shadows is Vanilla, which gathers none.
struct Controls {
  float shadow_strength = 1.f;
  bool terrain_shadows = true;
  uint32_t debug_view = 0u;
  float local_lights = 1.f;
  // The share of the fog lost per unit of height.
  float height_falloff = 0.f;
  float mist_strength = 1.f;
  float unevenness = 1.f;
  bool near_field = true;
};

// The pixel-stage constants kept from two draws, by register. The fog draw:
// system, scene, fog material, object (eye position and sun direction). The
// shadowed sun or moon draw: scene (cascade matrices), light (where its
// shadows end), object (cloud shadow).
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 4> FOG_DRAW_RANGES = {{
    {.slot = 0u, .bytes = 64u},
    {.slot = 2u, .bytes = 480u},
    {.slot = 4u, .bytes = 128u},
    {.slot = 5u, .bytes = 208u},
}};
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 3> SUN_DRAW_RANGES = {{{.slot = 2u, .bytes = 480u}, {.slot = 3u, .bytes = 176u}, {.slot = 5u, .bytes = 208u}}};
// The terrain images' side in texels. The game's maps hold 4096 heights a
// side at full detail and 256 at the coarsest level, which covers the map.
inline constexpr UINT TERRAIN_TEXELS = 256u;

// The local lights' bins, as in fog_lights.hlsli: a bin's side in cells, its
// depth in slices, and the lights it keeps.
inline constexpr UINT BIN_CELLS = 8u;
inline constexpr UINT BIN_SLICES = 4u;
inline constexpr UINT BIN_LIGHTS = 12u;

// The passes' constants (FogPass in fog_medium.hlsli). Must stay byte-identical
// to FogPass in fog_medium.hlsli and sky_environment.cs_5_0.hlsl.
struct PassConstants {
  uint32_t frame = 0u;
  uint32_t flags = 0u;
  float shadow_strength = 1.f;
  uint32_t debug_view = 0u;
  float local_lights = 1.f;
  uint32_t cells_x = 0u;
  uint32_t cells_y = 0u;
  float height_falloff = 0.f;
  float time = 0.f;
  float unevenness = 1.f;
  float fog_exposure = 0.f;
  float post_exposure_scale = 1.f;
  float mist_strength = 1.f;
  float cloudiness = 0.f;
  float beam_share = 1.f;
  uint32_t location = 0u;
  std::array<float, 4> toward_sun = {0.f, 1.f, 0.f, 0.f};
};
inline constexpr uint32_t FLAG_SHADOW_MAPS = 1u;
inline constexpr uint32_t FLAG_CLOUD_SHADOW = 2u;
inline constexpr uint32_t FLAG_HISTORY = 4u;
inline constexpr uint32_t FLAG_WORLD_SHADOW_MASK = 8u;
inline constexpr uint32_t FLAG_TERRAIN = 16u;
inline constexpr uint32_t FLAG_LOCAL_LIGHTS = 32u;
inline constexpr uint32_t FLAG_TERRAIN_MAP = 64u;
inline constexpr uint32_t FLAG_LOCAL_HISTORY = 128u;
inline constexpr uint32_t FLAG_PHYSICAL_MEDIUM = 256u;
inline constexpr uint32_t FLAG_SKY_LEVEL = 512u;
inline constexpr uint32_t FLAG_SKY_OPENNESS = 1024u;
inline constexpr uint32_t FLAG_INDOOR_EXPOSURE_FALLBACK = 2048u;
// The spot shadow maps kept for the fog, as in fog_lights.hlsli: their count,
// the atlas's tiles a side, a tile's side in texels, and a tile's record (the
// light's position and its four shadow projection vectors).
inline constexpr UINT SPOT_SHADOWS = 16u;
inline constexpr UINT SPOT_SHADOW_TILES = 4u;
inline constexpr UINT SPOT_SHADOW_TEXELS = 512u;
inline constexpr UINT SPOT_SHADOW_RECORD_BYTES = 80u;
// The noise that makes thick fog and mist uneven: its side in texels.
inline constexpr UINT NOISE_TEXELS = 128u;
// Haze thins to 1/e over about this many units of height (the lower
// atmosphere's dust and moisture do over 1 to 2 km). Fog Height Falloff at
// 100% uses it.
inline constexpr float HAZE_SCALE_HEIGHT = 1200.f;

struct State {
  std::shared_mutex mutex;
  Controls controls;
  // Copies of the draws' constants, made in each draw's command list, so they
  // hold the latest executed draw's values when a later list reads them.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, FOG_DRAW_RANGES.size()> fog_constants;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SUN_DRAW_RANGES.size()> sun_constants;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> engine_volume;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rain_cover;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadow_map;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cloud_shadow;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> world_shadow_mask;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sky_openness;
  uint64_t sky_openness_generation = 0u;
  uint64_t sky_openness_scene = 0u;
  uint64_t sky_openness_cut_generation = 0u;
  uint32_t sky_openness_fog_frame = 0u;
  uint32_t sky_openness_width = 0u;
  uint32_t sky_openness_height = 0u;
  uint64_t previous_scene_id = 0u;
  engine::views::RecordedScenes fog_scenes;
  engine::views::RecordedScenes shadow_scenes;

  // The passes' resources, used on the immediate context. The volume is
  // computed here and copied into the engine's, which cannot be written from a
  // compute shader. The estimate is one frame's visibility, with each cell's
  // optical thickness beside it. The two visibility images alternate as its
  // blend over time and that blend's history.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> volume;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> volume_output;
  rendering::d3d11_resources::Image estimate;
  std::array<rendering::d3d11_resources::Image, 2> visibility;
  // A copy of the latest visibility image under one view, for draws recorded
  // before the passes run: the lit particle ports read it (fog_particle.hlsli).
  Microsoft::WRL::ComPtr<ID3D11Texture2D> particle_visibility;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> particle_visibility_input;
  // Whether the passes have written the copy since it was created.
  bool particle_visibility_filled = false;
  // The map's heights, used by fog_visibility for horizon sky visibility.
  rendering::d3d11_resources::Image terrain_heights;
  // The local lights each block of cells keeps: a row per bin.
  rendering::d3d11_resources::Image light_bins;
  // One frame's estimate of the local lights' light in each cell, and the two
  // images that alternate as its blend over time and that blend's history.
  rendering::d3d11_resources::Image local_estimate;
  std::array<rendering::d3d11_resources::Image, 2> local_light;
  // The shadowed spot lights' shadow maps, copied at each light's draw into
  // a tile of an atlas, with a record per tile; the tile's index for the copy
  // pass; and the view build the tiles were last handed out for.
  rendering::d3d11_resources::Image spot_shadows;
  Microsoft::WRL::ComPtr<ID3D11Buffer> spot_shadow_records;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> spot_shadow_records_input;
  // Copy of this frame's spot-shadow records kept for forward rain draws,
  // since spot_shadow_records is cleared right after the fog passes run.
  Microsoft::WRL::ComPtr<ID3D11Buffer> particle_spot_shadow_records;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> particle_spot_shadow_records_input;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SPOT_SHADOWS> spot_shadow_tiles;
  uint64_t spot_shadow_scene = 0u;
  UINT spot_shadow_count = 0u;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> noise;
  Microsoft::WRL::ComPtr<ID3D11Buffer> previous_scene;
  Microsoft::WRL::ComPtr<ID3D11Buffer> pass_constants;
  rendering::live_shaders::ComputeShader visibility_shader;
  rendering::live_shaders::ComputeShader volume_shader;
  rendering::live_shaders::ComputeShader terrain_heights_shader;
  rendering::live_shaders::ComputeShader light_bins_shader;
  rendering::live_shaders::ComputeShader local_lights_shader;
  rendering::live_shaders::ComputeShader spot_shadow_shader;
  rendering::live_shaders::ComputeShader noise_init_shader;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> less_linear_clamp;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_wrap;
  uint32_t frame = 0u;
  uint64_t history_cut_generation = 0u;
  double last_clock_seconds = -1.0;
  double accumulated_fog_time = 0.0;
  bool history = false;
  // Whether the last frame's passes blended the local lights.
  bool local_history = false;
};
inline State state;

inline void ClearSkyOpenness(ID3D11ShaderResourceView* match = nullptr) {
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> retired;
  {
    const std::unique_lock lock(state.mutex);
    if (match == nullptr || state.sky_openness.Get() == match) {
      retired = std::move(state.sky_openness);
      state.sky_openness_generation = 0u;
      state.sky_openness_scene = 0u;
      state.sky_openness_cut_generation = 0u;
      state.sky_openness_fog_frame = 0u;
      state.sky_openness_width = 0u;
      state.sky_openness_height = 0u;
    }
  }
}

}  // namespace mgsv::atmosphere::fog

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_FOG_STATE_HPP_
