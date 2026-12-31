// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_PROBE_API_HPP_
#define RENODX_GAMES_MGSV_RENDERING_PROBE_API_HPP_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>

#include "../../../utils/cross_addon.hpp"
#include "cpu_timing.hpp"
#include "d3d12_capture.hpp"
#include "d3d12_dred.hpp"
#include "d3d12_timing.hpp"

// What the local development probe add-on may ask of the mod beyond each
// feature's interface: its settings, timing of its D3D12 work, and shaders
// to try in the running game.
namespace mgsv::rendering::probe {

struct SettingEntry {
  std::array<char, 64> key = {};
  float value = 0.f;
  float min = 0.f;
  float max = 0.f;
  bool is_boolean = false;
};

struct EngineState {
  // Sky & weather state.
  std::array<float, 3> toward_sun = {0.f, 1.f, 0.f};
  float sun_lux = 0.f;
  float moon_lux = 0.f;
  float cloudiness = 0.f;
  float sky_color_sun_scale = 1.f;
  std::array<float, 3> directional_light_color = {};
  float beam_share = 1.f;
  float withheld_light_scale = 0.f;
  uint16_t location = 0u;
  float camera_height = 0.f;
  uint64_t sky_updates = 0u;
  float fog_exposure = 0.f;
  bool physical_sky_drawn = false;
  bool ambient_follows_sky = false;
  float forward_beam_share = 1.f;

  // Frame stage & post-filter counts.
  uint32_t submitted_frame = 0u;
  uint64_t post_filter_starts = 0u;
  uint64_t post_filter_cuts = 0u;
  uint64_t post_filter_lists_open_at_start = 0u;
  uint64_t post_filter_unused_starts = 0u;
  uint64_t post_filter_repeated_starts = 0u;

  // Active camera state.
  bool camera_valid = false;
  bool camera_matrix_valid = false;
  bool camera_reprojection_valid = false;
  uint64_t camera_scene = 0u;
  uint64_t camera_owner_generation = 0u;
  uint64_t camera_reservation = 0u;
  uint64_t camera_publication_sequence = 0u;
  uint64_t camera_reset_generation = 0u;
  uint32_t camera_sample_index = 0u;
  uint32_t camera_width = 0u;
  uint32_t camera_height_px = 0u;
  std::array<float, 2> jitter_uv = {};
  std::array<float, 4> device_to_view_depth = {};
  std::array<float, 3> pose_position = {};
  std::array<float, 3> pose_forward = {};
  std::array<float, 3> pose_up = {};
  std::array<float, 3> pose_right = {};

  // Presentation owner.
  uint64_t presentation_scene = 0u;
  uint64_t presentation_generation = 0u;
  std::array<uint32_t, 2> presentation_render_size = {};
  std::array<int32_t, 4> presentation_rectangle = {};
  bool presentation_main_view = false;

  // Appended unified cut/frame state and render target counters.
  bool frame_state_valid = false;
  bool frame_camera_cut = false;
  bool frame_loading = false;
  bool frame_title_screen = false;
  bool frame_demo_camera = false;
  bool frame_faded_out = false;
  uint8_t frame_fade_state = 0u;
  uint32_t frame_pause_mask = 0u;
  uint16_t frame_mission = 0u;
  uint64_t frame_active_camera = 0u;
  uint64_t frame_cut_generation = 0u;
  uint32_t shareable_targets_created = 0u;
  uint32_t fog_volume_cells = 0u;

  // Appended post-scene exposure state.
  bool post_scene_exposure_active = false;
  float true_exposure = 0.f;
  float scene_scale = 1.f;

  // Appended DLSS-G, Reflex/PCL, pacing, and reconstruction reset telemetry.
  bool dlssg_started = false;
  bool dlssg_on = false;
  uint32_t dlssg_mode = 0u;
  uint32_t dlssg_status = 0u;
  uint32_t dlssg_frames_requested = 0u;
  uint32_t dlssg_frames_presented = 0u;
  uint32_t dlssg_frames_max = 0u;
  bool dlssg_dynamic_supported = false;
  bool dlssg_vsync_supported = false;
  uint32_t dlssg_min_size = 0u;
  uint32_t reflex_backend = 0u;
  uint32_t reflex_mode = 0u;
  bool reflex_low_latency_available = false;
  uint32_t reflex_on_since = 0u;
  uint64_t pcl_pings_received = 0u;
  uint64_t pcl_pings_marked = 0u;
  double pacing_gpu_frame_us = 0.0;
  double pacing_to_present_us = 0.0;
  uint32_t recon_mode = 0u;
  uint32_t dlss_model = 0u;
  bool dlss_history_initialized = false;
  uint64_t dlss_resets = 0u;
  uint64_t recon_invalidations = 0u;
  std::array<char, 64> recon_last_reset_reason = {};
  std::array<char, 64> frame_last_cut_reason = {};
  bool dlss_last_exposure_active = false;
  float dlss_last_exposure_scale = 1.f;
};

enum class HandoffStage : uint8_t {
  BEFORE_SIGNAL11,
  AFTER_WAIT11,
  AFTER_COMPLETE,
};
using HandoffCallback = void (*)(const char* stream, HandoffStage stage, void* d3d11_context);

// Live-editable optical parameters for the FFT convolution bloom and HDR
// ghosts, owned by the local probe add-on without touching saved presets.
struct BloomTuning {
  float scatter_weight = 0.10f;        // Blend fraction at Bloom=100 (0.00..0.30)
  int32_t iris_blades = 0;             // 0 = circular, 5..10 polygonal cinema blades
  float iris_radius = 175.f;           // Aperture circumradius in pupil px (24..220)
  float iris_rotation_deg = 12.f;      // Iris blade rotation in degrees (0..60)
  float diffraction_mix = 0.10f;       // Fraunhofer diffraction share vs steep halo (0..1)
  float halo_inner_radius = 1.0f;      // Steep halo inner scale px (0.8..10.0)
  float halo_outer_radius = 3.2f;      // Steep halo outer scale px (2.0..24.0)
  float halo_power = 3.80f;            // Radial falloff exponent (2.0..4.5)
  float halo_outer_share = 0.45f;      // Share of outer halo lobe vs inner lobe (0..1)
  float taper_start = 20.0f;           // Squared-smoothstep taper start px (12..56)
  float ghost_strength = 1.0f;         // Multiplier on HDR AR-coated ghosts (0..3)
  float ghost_chroma = 1.0f;           // Multiplier on glass chromatic dispersion (0..2.5)
  float ghost_bokeh_radius = 1.0f;     // Scale multiplier on defocused bokeh radii (0.25..2.0)
  uint32_t revision = 0u;              // Incremented whenever any value changes
  float iris_apodization = 0.65f;      // Radial Gaussian pupil apodization (0..2)
  bool suppress_native_flares = true;  // Suppress Draw2D_TppLensFlare* while FFT bloom is active
};

// Callbacks only copy values. Hold this lock while calling them so unloading
// the provider cannot leave a caller executing code from its DLL.
// Append-only ABI: add new members at the end without reordering existing ones.
struct __declspec(uuid("5E2B9C41-7A3D-4F86-B10E-93C4D8A26F57")) Interface {
  std::shared_mutex mutex;
  // Reads any numeric setting by its saved key.
  bool (*get_setting)(const char* key, float* value) = nullptr;
  // Changes any numeric setting, or a transition-owned setting, the way the
  // menu does. The preset is not saved, so a restart restores it.
  bool (*set_setting)(const char* key, float value) = nullptr;
  // Times the next submissions of each D3D12 stream; see d3d12_timing.hpp.
  void (*request_d3d12_timing)(uint32_t submissions) = nullptr;
  void (*read_d3d12_timing)(d3d12_timing::Report* report) = nullptr;
  // Replaces a shader by the name it is embedded under; see live_shaders.hpp.
  void (*replace_shader)(const char* name, const uint8_t* data, size_t size) = nullptr;
  // Appended capabilities.
  size_t (*list_settings)(SettingEntry* out, size_t capacity) = nullptr;
  void (*read_engine_state)(EngineState* out) = nullptr;
  std::atomic<bool> dred_requested = false;
  void (*read_dred)(d3d12_dred::Report* out) = nullptr;
  void (*request_d3d12_capture)(const char* filter, const char* directory) = nullptr;
  void (*read_d3d12_capture)(d3d12_capture::Status* out) = nullptr;
  void (*set_handoff_callback)(HandoffCallback callback) = nullptr;
  BloomTuning bloom_tuning;
  // Appended CPU contention/state/hook timing; see cpu_timing.hpp.
  void (*request_cpu_timing)(uint32_t frames) = nullptr;
  void (*read_cpu_timing)(cpu_timing::Report* out) = nullptr;
};
static renodx::utils::cross_addon::Shared<Interface> shared;

}  // namespace mgsv::rendering::probe

#endif  // RENODX_GAMES_MGSV_RENDERING_PROBE_API_HPP_
