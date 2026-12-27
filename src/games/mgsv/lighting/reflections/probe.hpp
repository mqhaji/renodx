// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_PROBE_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_PROBE_HPP_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "probe_api.hpp"

// The development probe's requests to the reflections and the status they
// report back. The callbacks only queue a request; Prepare (runtime.hpp) applies
// it for the next reflection submission.
namespace mgsv::lighting::reflections {

struct ReloadState {
  std::shared_mutex mutex;
  std::array<std::vector<uint8_t>, probe::PASS_COUNT> shaders;
  probe::Status status;
};
static ReloadState reload;
static std::atomic_bool reload_pending = false;
static std::atomic_bool denoiser_settings_pending = false;
static std::atomic_bool camera_capture_pending = false;
static std::atomic<uint64_t> nrd_submissions = 0u;
static std::atomic<uint64_t> nrd_restarts = 0u;

inline void ReadProbeStatus(probe::Status* status) {
  const std::shared_lock lock(reload.mutex);
  *status = reload.status;
  status->nrd_submissions = nrd_submissions.load(std::memory_order_relaxed);
  status->nrd_restarts = nrd_restarts.load(std::memory_order_relaxed);
}

inline bool QueueProbeReload(const probe::Request* request, probe::Status* status) {
  const std::unique_lock lock(reload.mutex);
  *status = reload.status;
  if (request->expected_revision != reload.status.revision || reload.status.pending) return false;
  try {
    std::array<std::vector<uint8_t>, probe::PASS_COUNT> shaders;
    if (!request->restore) {
      for (size_t index = 0u; index < shaders.size(); ++index) {
        const auto& code = request->shaders[index];
        if (code.data == nullptr || code.size < 32u || code.size > 16u * 1024u * 1024u) return false;
        shaders[index].assign(code.data, code.data + code.size);
      }
    }
    reload.shaders = std::move(shaders);
    ++reload.status.revision;
    reload.status.pending = true;
    reload.status.error = {};
    *status = reload.status;
    reload_pending.store(true, std::memory_order_release);
    return true;
  } catch (...) {
    // Allocation failure must not unwind through another addon's C++ runtime.
    return false;
  }
}

inline bool QueueDenoiserSettings(probe::DenoiserMode mode, probe::Status* status) {
  if (mode >= probe::DenoiserMode::COUNT) return false;
  const std::unique_lock lock(reload.mutex);
  reload.status.denoiser_mode = mode;
  ++reload.status.denoiser_revision;
  *status = reload.status;
  denoiser_settings_pending.store(true, std::memory_order_release);
  return true;
}

inline bool QueueCameraCapture(uint32_t frames, probe::Status* status) {
  if (frames == 0u || frames > probe::MAX_CAMERA_SNAPSHOTS) return false;
  const std::unique_lock lock(reload.mutex);
  if (camera_capture_pending.load(std::memory_order_relaxed)) return false;
  ++reload.status.camera_revision;
  reload.status.camera_requested = frames;
  reload.status.camera_count = 0u;
  *status = reload.status;
  camera_capture_pending.store(true, std::memory_order_release);
  return true;
}

inline void UseProbe(bool attach) {
  if (attach) {
    probe::shared.RegisterModule();
    if (probe::shared.data == nullptr) return;
    const std::unique_lock lock(probe::shared.data->mutex);
    probe::shared.data->request = QueueProbeReload;
    probe::shared.data->read = ReadProbeStatus;
    probe::shared.data->configure_denoiser = QueueDenoiserSettings;
    probe::shared.data->capture_camera = QueueCameraCapture;
  } else if (probe::shared.data != nullptr) {
    {
      const std::unique_lock lock(probe::shared.data->mutex);
      probe::shared.data->request = nullptr;
      probe::shared.data->read = nullptr;
      probe::shared.data->configure_denoiser = nullptr;
      probe::shared.data->capture_camera = nullptr;
    }
    probe::shared.UnregisterModule();
  }
}

}  // namespace mgsv::lighting::reflections

#endif  // RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_PROBE_HPP_
