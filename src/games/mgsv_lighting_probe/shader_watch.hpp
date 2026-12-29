// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_SHADER_WATCH_HPP_
#define MGSV_LIGHTING_PROBE_SHADER_WATCH_HPP_

#include <d3d11.h>
#include <processthreadsapi.h>
#include <sysinfoapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "stability.hpp"

// Lightweight pixel-shader draw counter. Counts draws, frames seen, and first
// bound render-target/viewport metadata per shader hash with zero pixel copies.
namespace mgsv_probe::shader_watch {

using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;

inline constexpr uint32_t MAX_FRAMES = 600u;

struct Entry {
  uint32_t hash = 0u;
  uint32_t raw_crc = 0u;
  uint64_t draws = 0u;
  uint64_t immediate_draws = 0u;
  uint64_t deferred_draws = 0u;
  uint32_t frames_seen = 0u;
  uint32_t last_frame = UINT32_MAX;
  uint32_t output_mask = 0u;
  uint32_t rt0_width = 0u;
  uint32_t rt0_height = 0u;
  uint32_t rt0_format = 0u;
  float vp_width = 0.f;
  float vp_height = 0.f;
  bool mod_replaced = false;
  std::string reference_name;
  std::vector<std::string> aliases;
};

struct State {
  std::shared_mutex mutex;
  std::vector<uint32_t> filter_hashes;
  std::unordered_map<uint32_t, Entry> entries;
  std::filesystem::path directory;
  uint32_t target_frames = 0u;
  uint32_t frames_done = 0u;
  std::string status = "Idle";
  std::string path;
  Json summary = Json::array();
};
static State state;
static std::atomic<bool> active = false;

inline void Request(uint32_t frames, const std::vector<uint32_t>& filter_hashes, const std::filesystem::path& directory) {
  if (frames == 0u || frames > MAX_FRAMES) {
    throw std::runtime_error("ShaderHit supports 1 to 600 frames");
  }
  const std::unique_lock lock(state.mutex);
  if (active.load(std::memory_order_relaxed)) {
    throw std::runtime_error("A ShaderHit watch is already active");
  }
  state.filter_hashes = filter_hashes;
  state.entries.clear();
  state.directory = directory;
  state.target_frames = frames;
  state.frames_done = 0u;
  state.path.clear();
  state.summary = Json::array();
  state.status = "Recording";
  active.store(true, std::memory_order_release);
}

inline void RecordDraw(ID3D11DeviceContext* context, const GUID& pixel_tag_guid) {
  if (!active.load(std::memory_order_acquire) || context == nullptr) return;
  ComPtr<ID3D11PixelShader> shader;
  context->PSGetShader(&shader, nullptr, nullptr);
  if (shader == nullptr) return;

  uint32_t pixel_tag = 0u;
  UINT tag_bytes = sizeof(pixel_tag);
  if (FAILED(shader->GetPrivateData(pixel_tag_guid, &tag_bytes, &pixel_tag)) || tag_bytes != sizeof(pixel_tag)) {
    pixel_tag = 0u;
  }

  stability::Identity identity;
  UINT id_bytes = sizeof(identity);
  const bool has_identity = SUCCEEDED(shader->GetPrivateData(stability::IDENTITY, &id_bytes, &identity))
                            && id_bytes == sizeof(identity);
  const uint32_t raw_crc = (has_identity ? identity.crc : 0u);
  const uint32_t effective_hash = (pixel_tag != 0u ? pixel_tag : raw_crc);
  if (effective_hash == 0u) return;

  const bool is_deferred = (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED);
  const std::unique_lock lock(state.mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  if (!state.filter_hashes.empty()) {
    const bool match_tag = (pixel_tag != 0u && std::ranges::find(state.filter_hashes, pixel_tag) != state.filter_hashes.end());
    const bool match_crc = (raw_crc != 0u && std::ranges::find(state.filter_hashes, raw_crc) != state.filter_hashes.end());
    if (!match_tag && !match_crc) return;
  }

  auto& entry = state.entries[effective_hash];
  const bool first_hit = (entry.draws == 0u);
  ++entry.draws;
  if (is_deferred) {
    ++entry.deferred_draws;
  } else {
    ++entry.immediate_draws;
  }
  if (entry.last_frame != state.frames_done) {
    entry.last_frame = state.frames_done;
    ++entry.frames_seen;
  }
  if (!first_hit) return;

  entry.hash = effective_hash;
  entry.raw_crc = raw_crc;
  entry.output_mask = (has_identity ? identity.color_target_mask : 0u);
  entry.mod_replaced = (pixel_tag != 0u && raw_crc != 0u && pixel_tag != raw_crc);

  if (has_identity && identity.reference != 0u) {
    const std::shared_lock ref_lock(stability::state.mutex);
    if (identity.reference <= stability::state.references.size()) {
      const auto& ref = stability::state.references[identity.reference - 1u];
      entry.reference_name = ref.name;
      entry.aliases = ref.aliases;
    }
  }

  ComPtr<ID3D11RenderTargetView> rt0;
  context->OMGetRenderTargets(1u, &rt0, nullptr);
  if (rt0 != nullptr) {
    D3D11_RENDER_TARGET_VIEW_DESC view_desc = {};
    rt0->GetDesc(&view_desc);
    entry.rt0_format = static_cast<uint32_t>(view_desc.Format);
    ComPtr<ID3D11Resource> resource;
    rt0->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (resource != nullptr && SUCCEEDED(resource.As(&texture))) {
      D3D11_TEXTURE2D_DESC desc = {};
      texture->GetDesc(&desc);
      entry.rt0_width = desc.Width;
      entry.rt0_height = desc.Height;
    }
  }

  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  context->RSGetViewports(&viewport_count, &viewport);
  if (viewport_count > 0u) {
    entry.vp_width = viewport.Width;
    entry.vp_height = viewport.Height;
  }
}

inline void OnPresent() {
  if (!active.load(std::memory_order_acquire)) return;
  const std::unique_lock lock(state.mutex);
  if (!active.load(std::memory_order_relaxed)) return;
  if (++state.frames_done < state.target_frames) return;

  std::vector<Entry> sorted;
  sorted.reserve(state.entries.size());
  for (const auto& [hash, entry] : state.entries) {
    sorted.push_back(entry);
  }
  std::ranges::sort(sorted, [](const Entry& left, const Entry& right) {
    return left.draws > right.draws;
  });

  Json hits = Json::array();
  for (const auto& entry : sorted) {
    char hash_text[16] = {};
    char crc_text[16] = {};
    std::snprintf(hash_text, sizeof(hash_text), "0x%08X", entry.hash);
    std::snprintf(crc_text, sizeof(crc_text), "0x%08X", entry.raw_crc);
    hits.push_back({
        {"hash", hash_text},
        {"raw_crc", crc_text},
        {"draws", entry.draws},
        {"immediate_draws", entry.immediate_draws},
        {"deferred_draws", entry.deferred_draws},
        {"frames_seen", entry.frames_seen},
        {"mod_replaced", entry.mod_replaced},
        {"reference", entry.reference_name},
        {"aliases", entry.aliases},
        {"output_mask", entry.output_mask},
        {"rt0_width", entry.rt0_width},
        {"rt0_height", entry.rt0_height},
        {"rt0_format", entry.rt0_format},
        {"vp_width", entry.vp_width},
        {"vp_height", entry.vp_height},
    });
  }

  Json report = {
      {"process", GetCurrentProcessId()},
      {"frames", state.target_frames},
      {"unique_shaders", hits.size()},
      {"hits", hits},
  };
  std::error_code ec;
  std::filesystem::create_directories(state.directory, ec);
  const auto path = state.directory / ("shader_hit_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()) + ".json");
  std::ofstream file(path);
  file << report.dump(2);
  state.path = path.string();
  state.summary = std::move(hits);
  state.status = (file.good() ? "Complete" : "Cannot write shader hit report");
  active.store(false, std::memory_order_release);
}

inline Json Status() {
  const std::shared_lock lock(state.mutex);
  return {
      {"active", active.load(std::memory_order_relaxed)},
      {"frames_done", state.frames_done},
      {"target_frames", state.target_frames},
      {"status", state.status},
      {"path", state.path},
      {"unique_shaders", state.summary.size()},
      {"hits", state.summary},
  };
}

inline void Cancel() {
  const std::unique_lock lock(state.mutex);
  active.store(false, std::memory_order_release);
  state.status = "Canceled";
}

}  // namespace mgsv_probe::shader_watch

#endif  // MGSV_LIGHTING_PROBE_SHADER_WATCH_HPP_
