// Local probe access to the addon's settings and its D3D12 stage timing.
#ifndef MGSV_PROBE_LIGHTING_CONTROLS_HPP_
#define MGSV_PROBE_LIGHTING_CONTROLS_HPP_

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>

#include <nlohmann/json.hpp>

#include "../mgsv/rendering/probe_api.hpp"

namespace mgsv_probe::lighting_controls {
namespace api = mgsv::rendering::probe;
using Json = nlohmann::json;

// Recorded with every capture, so a result can never be read under the wrong
// assumption about which features were on.
inline constexpr std::array SETTING_KEYS = {
    "DirectLightingShadowsMode",
    "IndirectLightingMode",
    "IndirectLightingDiffuseResolution",
    "IndirectLightingDiffuseSearchDirections",
    "IndirectLightingDiffuseSamplesPerSide",
    "DirectLightingShadowSoftness",
    "DirectLightingContactShadowLength",
    "DirectLightingContactShadowSpotlightLimit",
    "FxTemporalReconstructionMode",
    "FxUpscalingQuality",
    "FxDlssModel",
    "AtmosphereFogMode",
    "AtmosphereFogShadowStrength",
    "AtmosphereFogHeightFalloff",
    "AtmosphereFogUnevenness",
    "AtmosphereFogLocalLights",
    "AtmosphereFogTerrainShadows",
};

// {"available": false} when the installed addon predates this interface.
inline Json Settings() {
  Json result = {{"available", false}};
  auto* provider = api::shared.data;
  if (provider == nullptr) return result;
  const std::shared_lock lock(provider->mutex);
  if (provider->get_setting == nullptr) return result;
  result["available"] = true;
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
  if (!provider->set_setting(key.c_str(), value)) return "Unknown, non-numeric, unavailable, or not a lighting or reconstruction setting: " + key;
  return {};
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

}  // namespace mgsv_probe::lighting_controls

#endif  // MGSV_PROBE_LIGHTING_CONTROLS_HPP_
