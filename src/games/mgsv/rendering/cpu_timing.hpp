// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_CPU_TIMING_HPP_
#define RENODX_GAMES_MGSV_RENDERING_CPU_TIMING_HPP_

// Opt-in CPU timing for lock contention, D3D11 state save/restore, and
// high-frequency draw hooks. Ordinary rendering pays a single relaxed atomic
// load with no clock reads, locks, or allocations.

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace mgsv::rendering::cpu_timing {

enum class Bucket : uint8_t {
  EXECUTION_LOCK_SCHEDULE_WAIT,
  EXECUTION_LOCK_SCHEDULE_HOLD,
  EXECUTION_LOCK_EXECUTE_WAIT,
  EXECUTION_LOCK_EXECUTE_HOLD,
  EXECUTION_LOCK_OTHER_WAIT,
  EXECUTION_LOCK_OTHER_HOLD,
  IMMEDIATE_STATE_GUARD,
  COMPUTE_STATE_CAPTURE,
  COMPUTE_STATE_RESTORE,
  OUTPUT_SIZE_DRAW,
  COUNT,
};
inline constexpr size_t BUCKET_COUNT = static_cast<size_t>(Bucket::COUNT);

enum class LockSite : uint8_t {
  SCHEDULE,
  EXECUTE,
  OTHER,
};

inline constexpr std::array<const char*, BUCKET_COUNT> BUCKET_NAMES = {
    "execution_lock.schedule.wait",
    "execution_lock.schedule.hold",
    "execution_lock.execute.wait",
    "execution_lock.execute.hold",
    "execution_lock.other.wait",
    "execution_lock.other.hold",
    "immediate_state_guard",
    "compute_state.capture",
    "compute_state.restore",
    "output_size.draw",
};

// Plain ABI-safe data copied across the addon boundary to the probe.
struct BucketReport {
  std::array<char, 40> name = {};
  uint64_t calls = 0u;
  uint64_t contended_calls = 0u;
  double sum_us = 0.0;
  double min_us = 0.0;
  double max_us = 0.0;
};

struct Report {
  uint32_t frames = 0u;
  uint32_t remaining = 0u;
  uint64_t redundant_state_captures = 0u;
  std::array<BucketReport, BUCKET_COUNT> buckets = {};
};

namespace internal {

struct State {
  std::shared_mutex mutex;
  Report report = {};
  double ticks_to_us = 0.0;
  uint64_t generation = 0u;
};
static State state;
// 0 means inactive; non-zero identifies the active capture generation.
static std::atomic<uint64_t> active_generation = 0u;
inline thread_local bool immediate_state_saved = false;

inline double TicksToUs() {
  double cached = state.ticks_to_us;
  if (cached > 0.0) return cached;
  LARGE_INTEGER frequency = {};
  QueryPerformanceFrequency(&frequency);
  cached = (frequency.QuadPart > 0 ? 1e6 / static_cast<double>(frequency.QuadPart) : 0.0);
  state.ticks_to_us = cached;
  return cached;
}

}  // namespace internal

[[nodiscard]] inline uint64_t ActiveGeneration() {
  return internal::active_generation.load(std::memory_order_acquire);
}

[[nodiscard]] inline bool IsActive() {
  return ActiveGeneration() != 0u;
}

[[nodiscard]] inline int64_t NowTicks() {
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  return now.QuadPart;
}

inline void SetImmediateStateSaved(bool saved) {
  internal::immediate_state_saved = saved;
}

[[nodiscard]] inline bool IsImmediateStateSaved() {
  return internal::immediate_state_saved;
}

inline void Request(uint32_t frames) {
  const std::unique_lock lock(internal::state.mutex);
  internal::state.report = {};
  for (size_t index = 0u; index < BUCKET_COUNT; ++index) {
    const char* label = BUCKET_NAMES[index];
    size_t len = 0u;
    while (label[len] != '\0' && len + 1u < internal::state.report.buckets[index].name.size()) {
      internal::state.report.buckets[index].name[len] = label[len];
      ++len;
    }
    internal::state.report.buckets[index].name[len] = '\0';
    internal::state.report.buckets[index].min_us = DBL_MAX;
  }
  internal::state.report.remaining = frames;
  (void)internal::TicksToUs();
  const uint64_t next_generation = (internal::state.generation + 1u == 0u ? 1u : internal::state.generation + 1u);
  internal::state.generation = next_generation;
  internal::active_generation.store((frames != 0u ? next_generation : 0u), std::memory_order_release);
}

inline void OnPresent() {
  const uint64_t generation = ActiveGeneration();
  if (generation == 0u) return;
  const std::unique_lock lock(internal::state.mutex);
  if (internal::state.report.remaining == 0u || internal::state.generation != generation) return;
  ++internal::state.report.frames;
  --internal::state.report.remaining;
  if (internal::state.report.remaining == 0u) {
    internal::active_generation.store(0u, std::memory_order_release);
  }
}

inline void Record(Bucket bucket, int64_t start_ticks, int64_t end_ticks, bool contended = false, bool redundant_capture = false, uint64_t generation = 0u) {
  const uint64_t active = ActiveGeneration();
  if (active == 0u || end_ticks < start_ticks || (generation != 0u && generation != active)) return;
  const std::unique_lock lock(internal::state.mutex);
  if (internal::state.report.remaining == 0u || (generation != 0u && internal::state.generation != generation)) return;
  const double us = static_cast<double>(end_ticks - start_ticks) * internal::TicksToUs();
  auto& entry = internal::state.report.buckets[static_cast<size_t>(bucket)];
  ++entry.calls;
  if (contended) {
    ++entry.contended_calls;
  }
  entry.sum_us += us;
  entry.min_us = (entry.calls == 1u ? us : std::min(entry.min_us, us));
  entry.max_us = std::max(entry.max_us, us);
  if (redundant_capture) {
    ++internal::state.report.redundant_state_captures;
  }
}

inline void Read(Report* out) {
  if (out == nullptr) return;
  const std::shared_lock lock(internal::state.mutex);
  *out = internal::state.report;
  for (auto& entry : out->buckets) {
    if (entry.calls == 0u) {
      entry.min_us = 0.0;
    }
  }
}

class Scope {
 public:
  explicit Scope(Bucket bucket) : bucket(bucket), generation(ActiveGeneration()) {
    if (generation != 0u) {
      start_ticks = NowTicks();
    }
  }

  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

  ~Scope() {
    if (generation != 0u) {
      Record(bucket, start_ticks, NowTicks(), false, redundant_capture, generation);
    }
  }

  void MarkRedundantCapture() { redundant_capture = true; }

 private:
  Bucket bucket;
  uint64_t generation = 0u;
  bool redundant_capture = false;
  int64_t start_ticks = 0;
};

[[nodiscard]] inline Bucket WaitBucket(LockSite site) {
  switch (site) {
    case LockSite::SCHEDULE: return Bucket::EXECUTION_LOCK_SCHEDULE_WAIT;
    case LockSite::EXECUTE:  return Bucket::EXECUTION_LOCK_EXECUTE_WAIT;
    default:                 return Bucket::EXECUTION_LOCK_OTHER_WAIT;
  }
}

[[nodiscard]] inline Bucket HoldBucket(LockSite site) {
  switch (site) {
    case LockSite::SCHEDULE: return Bucket::EXECUTION_LOCK_SCHEDULE_HOLD;
    case LockSite::EXECUTE:  return Bucket::EXECUTION_LOCK_EXECUTE_HOLD;
    default:                 return Bucket::EXECUTION_LOCK_OTHER_HOLD;
  }
}

}  // namespace mgsv::rendering::cpu_timing

#endif  // RENODX_GAMES_MGSV_RENDERING_CPU_TIMING_HPP_
