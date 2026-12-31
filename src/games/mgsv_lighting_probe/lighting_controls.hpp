// Local probe access to the addon's settings and its D3D12 stage timing.
#ifndef MGSV_PROBE_LIGHTING_CONTROLS_HPP_
#define MGSV_PROBE_LIGHTING_CONTROLS_HPP_

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../mgsv/rendering/probe_api.hpp"

namespace mgsv_probe::lighting_controls {
namespace api = mgsv::rendering::probe;
using Json = nlohmann::json;

// Fallback key list for addons predating list_settings.
inline constexpr std::array SETTING_KEYS = {
    "DirectLightingShadowsMode",
    "IndirectLightingMode",
    "IndirectLightingDiffuseResolution",
    "IndirectLightingDiffuseSearchDirections",
    "IndirectLightingDiffuseSamplesPerSide",
    "DirectLightingShadowSoftness",
    "DirectLightingContactShadowLength",
    "DirectLightingContactShadowSpotlightLimit",
    "AntiAliasingMode",
    "FxTemporalReconstructionMode",
    "FxUpscalingQuality",
    "FxDlssModel",
    "FxDitherStrength",
    "FrameGenerationMode",
    "LowLatencyMode",
    "WaterMode",
    "AtmosphereMode",
    "AtmosphereFogShadowStrength",
    "AtmosphereFogHeightFalloff",
    "AtmosphereFogMistStrength",
    "AtmosphereFogUnevenness",
    "AtmosphereFogLocalLights",
    "AtmosphereFogTerrainShadows",
    "AtmosphereFogNearField",
    "AtmosphereDebugView",
};

inline void RequestDredOnAttach() {
  auto* provider = api::shared.data;
  if (provider == nullptr) return;
  provider->dred_requested.store(true, std::memory_order_release);
}

// {"available": false} when the installed addon predates this interface.
inline Json Settings() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  const std::shared_lock lock(provider->mutex);
  if (provider->get_setting == nullptr) return result;
  result["available"] = true;
  if (provider->list_settings != nullptr) {
    const size_t count = provider->list_settings(nullptr, 0u);
    std::vector<api::SettingEntry> entries(count);
    const size_t copied = provider->list_settings(entries.data(), entries.size());
    for (size_t index = 0u; index < copied && index < entries.size(); ++index) {
      result[entries[index].key.data()] = entries[index].value;
    }
    return result;
  }
  for (const char* key : SETTING_KEYS) {
    float value = 0.f;
    if (provider->get_setting(key, &value)) {
      result[key] = value;
    }
  }
  return result;
}

// Returns an empty string on success, otherwise why the setting was refused.
inline std::string Set(const std::string& key, float value) {
  auto* provider = api::shared.data;
  if (provider == nullptr) return "The installed addon has no probe settings interface";
  const std::shared_lock lock(provider->mutex);
  if (provider->set_setting == nullptr) return "The installed addon has no probe settings interface";
  if (!provider->set_setting(key.c_str(), value)) return "Unknown, non-numeric, or unavailable setting: " + key;
  return {};
}

inline Json SetBatch(const Json& pairs) {
  Json results = Json::object();
  for (const auto& [key, value] : pairs.items()) {
    if (!value.is_number()) {
      results[key] = "Non-numeric value";
      continue;
    }
    const auto error = Set(key, value.get<float>());
    results[key] = (error.empty() ? Json("ok") : Json(error));
  }
  return results;
}

inline Json EngineState() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  api::EngineState state;
  {
    const std::shared_lock lock(provider->mutex);
    if (provider->read_engine_state == nullptr) return result;
    provider->read_engine_state(&state);
  }
  result["available"] = true;
  result["sky"] = {
      {"toward_sun", state.toward_sun},
      {"sun_lux", state.sun_lux},
      {"moon_lux", state.moon_lux},
      {"cloudiness", state.cloudiness},
      {"sky_color_sun_scale", state.sky_color_sun_scale},
      {"directional_light_color", state.directional_light_color},
      {"beam_share", state.beam_share},
      {"withheld_light_scale", state.withheld_light_scale},
      {"location", state.location},
      {"camera_height", state.camera_height},
      {"updates", state.sky_updates},
      {"fog_exposure", state.fog_exposure},
      {"physical_sky_drawn", state.physical_sky_drawn},
      {"ambient_follows_sky", state.ambient_follows_sky},
      {"forward_beam_share", state.forward_beam_share},
  };
  result["frame"] = {{"submitted", state.submitted_frame}};
  result["post_filter"] = {
      {"starts", state.post_filter_starts},
      {"cuts", state.post_filter_cuts},
      {"lists_open_at_start", state.post_filter_lists_open_at_start},
      {"unused_starts", state.post_filter_unused_starts},
      {"repeated_starts", state.post_filter_repeated_starts},
  };
  result["camera"] = {
      {"valid", state.camera_valid},
      {"matrix_valid", state.camera_matrix_valid},
      {"reprojection_valid", state.camera_reprojection_valid},
      {"scene", state.camera_scene},
      {"owner_generation", state.camera_owner_generation},
      {"reservation", state.camera_reservation},
      {"publication_sequence", state.camera_publication_sequence},
      {"reset_generation", state.camera_reset_generation},
      {"sample_index", state.camera_sample_index},
      {"size", {state.camera_width, state.camera_height_px}},
      {"jitter_uv", state.jitter_uv},
      {"device_to_view_depth", state.device_to_view_depth},
      {"pose_position", state.pose_position},
      {"pose_forward", state.pose_forward},
      {"pose_up", state.pose_up},
      {"pose_right", state.pose_right},
  };
  result["presentation"] = {
      {"scene", state.presentation_scene},
      {"generation", state.presentation_generation},
      {"render_size", state.presentation_render_size},
      {"rectangle", state.presentation_rectangle},
      {"main_view", state.presentation_main_view},
  };
  result["frame_state"] = {
      {"valid", state.frame_state_valid},
      {"camera_cut", state.frame_camera_cut},
      {"loading", state.frame_loading},
      {"title_screen", state.frame_title_screen},
      {"demo_camera", state.frame_demo_camera},
      {"faded_out", state.frame_faded_out},
      {"fade_state", state.frame_fade_state},
      {"pause_mask", state.frame_pause_mask},
      {"mission", state.frame_mission},
      {"active_camera", state.frame_active_camera},
      {"cut_generation", state.frame_cut_generation},
  };
  result["render_targets"] = {
      {"shareable_targets_created", state.shareable_targets_created},
      {"fog_volume_cells", state.fog_volume_cells},
  };
  result["exposure"] = {
      {"active", state.post_scene_exposure_active},
      {"true_exposure", state.true_exposure},
      {"scene_scale", state.scene_scale},
  };
  result["dlssg"] = {
      {"started", state.dlssg_started},
      {"on", state.dlssg_on},
      {"mode", state.dlssg_mode},
      {"status", state.dlssg_status},
      {"frames_requested", state.dlssg_frames_requested},
      {"frames_presented", state.dlssg_frames_presented},
      {"frames_max", state.dlssg_frames_max},
      {"dynamic_supported", state.dlssg_dynamic_supported},
      {"vsync_supported", state.dlssg_vsync_supported},
      {"min_size", state.dlssg_min_size},
  };
  result["reflex"] = {
      {"backend", state.reflex_backend},
      {"mode", state.reflex_mode},
      {"low_latency_available", state.reflex_low_latency_available},
      {"on_since", state.reflex_on_since},
      {"pcl_pings_received", state.pcl_pings_received},
      {"pcl_pings_marked", state.pcl_pings_marked},
      {"pacing_gpu_frame_us", state.pacing_gpu_frame_us},
      {"pacing_to_present_us", state.pacing_to_present_us},
  };
  result["reconstruction"] = {
      {"mode", state.recon_mode},
      {"dlss_model", state.dlss_model},
      {"dlss_history_initialized", state.dlss_history_initialized},
      {"dlss_resets", state.dlss_resets},
      {"invalidations", state.recon_invalidations},
      {"last_reset_reason", state.recon_last_reset_reason.data()},
      {"last_cut_reason", state.frame_last_cut_reason.data()},
      {"last_exposure_active", state.dlss_last_exposure_active},
      {"last_exposure_scale", state.dlss_last_exposure_scale},
  };
  return result;
}

inline Json Dred() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  const auto report = std::make_unique<mgsv::rendering::d3d12_dred::Report>();
  {
    const std::shared_lock lock(provider->mutex);
    if (provider->read_dred == nullptr) return result;
    provider->read_dred(report.get());
  }
  result["available"] = true;
  result["enabled"] = report->enabled;
  result["removed"] = report->removed;
  result["d3d11_reason"] = report->d3d11_reason;
  result["d3d12_reason"] = report->d3d12_reason;
  result["summary"] = report->summary.data();
  return result;
}

inline std::string RequestD3D12Capture(const std::string& filter, const std::string& directory) {
  auto* provider = api::shared.data;
  if (provider == nullptr) return "The installed addon has no D3D12 capture interface";
  const std::shared_lock lock(provider->mutex);
  if (provider->request_d3d12_capture == nullptr) return "The installed addon has no D3D12 capture interface";
  provider->request_d3d12_capture(filter.c_str(), directory.c_str());
  return {};
}

inline Json D3D12CaptureStatus() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  mgsv::rendering::d3d12_capture::Status status;
  {
    const std::shared_lock lock(provider->mutex);
    if (provider->read_d3d12_capture == nullptr) return result;
    provider->read_d3d12_capture(&status);
  }
  result["available"] = true;
  result["active"] = status.active;
  result["captured"] = status.captured;
  result["pending_readbacks"] = status.pending_readbacks;
  result["directory"] = status.directory.data();
  result["error"] = status.error.data();
  return result;
}

inline std::string RequestTiming(uint32_t submissions) {
  auto* provider = api::shared.data;
  if (provider == nullptr) return "The installed addon has no D3D12 timing interface";
  const std::shared_lock lock(provider->mutex);
  if (provider->request_d3d12_timing == nullptr) return "The installed addon has no D3D12 timing interface";
  provider->request_d3d12_timing(submissions);
  return {};
}

inline Json Timing() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  // The report is a few kilobytes of plain data; keep it off the stack.
  const auto report = std::make_unique<mgsv::rendering::d3d12_timing::Report>();
  {
    const std::shared_lock lock(provider->mutex);
    if (provider->read_d3d12_timing == nullptr) return result;
    provider->read_d3d12_timing(report.get());
  }
  result["available"] = true;
  constexpr std::array STREAM_NAMES = {"reconstruction", "diffuse"};
  const auto describe = [](const mgsv::rendering::d3d12_timing::Span& span, uint32_t submissions) {
    return Json{{"name", span.name.data()}, {"mean_ms", submissions == 0u ? 0. : span.sum_ms / submissions}, {"min_ms", span.min_ms}, {"max_ms", span.max_ms}};
  };
  for (size_t stream = 0u; stream < report->streams.size(); ++stream) {
    const auto& source = report->streams[stream];
    Json spans = Json::array();
    for (uint32_t span = 0u; span < source.span_count; ++span) {
      spans.push_back(describe(source.spans[span], source.submissions));
    }
    // CPU time of the submitting thread; the last part is the whole submission.
    Json cpu_parts = Json::array();
    for (uint32_t part = 0u; part < source.cpu_part_count; ++part) {
      cpu_parts.push_back(describe(source.cpu_parts[part], source.cpu_submissions));
    }
    result[STREAM_NAMES[stream]] = {{"submissions", source.submissions}, {"remaining", report->remaining[stream]}, {"total", describe(source.total, source.submissions)}, {"spans", std::move(spans)}, {"cpu_submissions", source.cpu_submissions}, {"cpu_parts", std::move(cpu_parts)}};
  }
  return result;
}

inline std::string RequestCpuTiming(uint32_t frames) {
  auto* provider = api::shared.data;
  if (provider == nullptr) return "The installed addon has no CPU timing interface";
  const std::shared_lock lock(provider->mutex);
  if (provider->request_cpu_timing == nullptr) return "The installed addon has no CPU timing interface";
  provider->request_cpu_timing(frames);
  return {};
}

inline Json CpuTiming() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  const auto report = std::make_unique<mgsv::rendering::cpu_timing::Report>();
  {
    const std::shared_lock lock(provider->mutex);
    if (provider->read_cpu_timing == nullptr) return result;
    provider->read_cpu_timing(report.get());
  }
  result["available"] = true;
  result["frames"] = report->frames;
  result["remaining"] = report->remaining;
  result["redundant_state_captures"] = report->redundant_state_captures;
  Json buckets = Json::array();
  for (const auto& bucket : report->buckets) {
    buckets.push_back({
        {"name", bucket.name.data()},
        {"calls", bucket.calls},
        {"contended_calls", bucket.contended_calls},
        {"sum_us", bucket.sum_us},
        {"mean_us", bucket.calls == 0u ? 0.0 : bucket.sum_us / static_cast<double>(bucket.calls)},
        {"min_us", bucket.min_us},
        {"max_us", bucket.max_us},
    });
  }
  result["buckets"] = std::move(buckets);
  return result;
}

}  // namespace mgsv_probe::lighting_controls

#endif  // MGSV_PROBE_LIGHTING_CONTROLS_HPP_
