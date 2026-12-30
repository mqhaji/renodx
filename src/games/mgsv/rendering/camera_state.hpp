#pragma once

/* The camera each scene was set up with, and the previous camera that every
 * reconstruction method reprojects against. The projection hook in
 * reconstruction/projection_jitter.hpp writes the camera when a scene's
 * projection is set; input capture, the native draw hooks and the scene's
 * dispatch read it later. */

#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "../engine/views.hpp"

namespace mgsv::rendering::camera_state {

struct Matrix4d {
  std::array<std::array<double, 4>, 4> m = {};
};

struct CameraFrame {
  bool valid = false;
  bool camera_matrix_valid = false;
  bool camera_reprojection_valid = false;
  uint64_t frame_token = 0u;
  uint32_t sample_index = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  float jitter_uv_x = 0.f;
  float jitter_uv_y = 0.f;
  float previous_jitter_uv_x = 0.f;
  float previous_jitter_uv_y = 0.f;
  std::array<float, 4> device_to_view_depth = {};
  std::array<float, 16> current_to_previous_clip = {};
  Matrix4d current_view_projection = {};
  uint64_t publication_sequence = 0u;
  uint64_t reset_generation = 0u;
  uint64_t cut_generation = 0u;
  uintptr_t viewport_identity = 0u;
  uintptr_t camera_identity = 0u;
  // The engine view build (engine::views::Owner) this camera belongs to:
  // its scene ID and its presentation generation.
  uint64_t scene = 0u;
  uint64_t owner_generation = 0u;
  // Numbers scenes in the order their projection was first set up. It is
  // assigned once, so Present and submission cannot change the sample the
  // scene's draws already used. Consecutive numbers let history continue.
  uint64_t reservation = 0u;
  Matrix4d inverse_view_projection = {};
  std::array<float, 16> projection = {};
  std::array<float, 16> view = {};
  // The engine's previous projection and view, which its motion vectors
  // are drawn against. They can differ from the last camera this mod
  // reconstructed with. Only the reflections probe capture reads them.
  std::array<float, 16> native_previous_projection = {};
  std::array<float, 16> native_previous_view = {};
  bool native_history_available = false;
};

// The camera of each recent scene, found by scene ID and generation. Worker
// threads record a scene after its projection was set up, sometimes while a
// newer scene is already being set up, so they look up their own scene here.
// Scheduled reconstruction jobs keep their own copies.
inline constexpr size_t MAX_SCENE_PUBLICATIONS = 64u;
inline std::array<CameraFrame, MAX_SCENE_PUBLICATIONS> scene_publications;
inline size_t next_scene_publication = 0u;
inline uint64_t next_reservation = 0u;
inline CameraFrame committed_camera;

// Advances on every history reset. A camera saved with an older value is stale.
inline std::atomic<uint64_t> reset_generation = 0u;

// The latest publication, readable without a lock. Writers hold
// publication_write_lock and make published_sequence odd while they store the
// fields. Get retries until it sees the same even value before and after.
inline std::atomic<uint64_t> published_sequence = 0u;
inline std::atomic<bool> published_valid = false;
inline std::atomic<uint64_t> published_reset_generation = 0u;
inline std::atomic<uint64_t> published_cut_generation = 0u;
inline std::atomic<uintptr_t> published_viewport_identity = 0u;
inline std::atomic<uintptr_t> published_camera_identity = 0u;
inline std::atomic<uint64_t> published_frame_token = 0u;
inline std::atomic<uint32_t> published_sample_index = 0u;
inline std::atomic<uint32_t> published_width = 0u;
inline std::atomic<uint32_t> published_height = 0u;
inline std::atomic<float> published_jitter_uv_x = 0.f;
inline std::atomic<float> published_jitter_uv_y = 0.f;
inline std::atomic<float> published_previous_jitter_uv_x = 0.f;
inline std::atomic<float> published_previous_jitter_uv_y = 0.f;
inline std::atomic<bool> published_camera_matrix_valid = false;
inline std::atomic<bool> published_camera_reprojection_valid = false;
inline std::array<std::atomic<float>, 4> published_device_to_view_depth = {};
inline std::array<std::atomic<float>, 16> published_current_to_previous_clip = {};
inline std::atomic_flag publication_write_lock = ATOMIC_FLAG_INIT;

// Protected by publication_write_lock. The projection hook stages the current
// unjittered view-projection matrix; only a successful reconstruction (Commit)
// makes it the previous matrix.
inline Matrix4d staged_current_view_projection = {};
inline Matrix4d committed_previous_view_projection = {};
inline std::array<float, 2> committed_previous_jitter_uv = {0.f, 0.f};
inline bool staged_current_view_projection_valid = false;
inline bool committed_previous_view_projection_valid = false;
// The engine viewport and camera the staged matrices came from, read only
// under publication_write_lock. The addresses identify objects; code reads
// through one only after matching it against a live viewport.
inline const void* staged_viewport = nullptr;
inline const void* staged_camera = nullptr;
inline std::array<float, 16> staged_projection = {};
inline std::array<float, 16> staged_view = {};

inline Matrix4d LoadColumnMajorMatrix(const float* values) {
  Matrix4d result = {};
  if (values == nullptr) return result;
  for (uint32_t column = 0u; column < 4u; ++column) {
    for (uint32_t row = 0u; row < 4u; ++row) {
      result.m[row][column] = static_cast<double>(values[(column * 4u) + row]);
    }
  }
  return result;
}

inline Matrix4d Multiply(const Matrix4d& left, const Matrix4d& right) {
  Matrix4d result = {};
  for (uint32_t row = 0u; row < 4u; ++row) {
    for (uint32_t column = 0u; column < 4u; ++column) {
      for (uint32_t index = 0u; index < 4u; ++index) {
        result.m[row][column] += left.m[row][index] * right.m[index][column];
      }
    }
  }
  return result;
}

inline bool Invert(const Matrix4d& input, Matrix4d& output) {
  std::array<std::array<double, 8>, 4> augmented = {};
  for (uint32_t row = 0u; row < 4u; ++row) {
    for (uint32_t column = 0u; column < 4u; ++column) {
      augmented[row][column] = input.m[row][column];
    }
    augmented[row][4u + row] = 1.0;
  }

  for (uint32_t column = 0u; column < 4u; ++column) {
    uint32_t pivot = column;
    double best = std::abs(augmented[column][column]);
    for (uint32_t row = column + 1u; row < 4u; ++row) {
      const double candidate = std::abs(augmented[row][column]);
      if (candidate > best) {
        best = candidate;
        pivot = row;
      }
    }
    if (best <= 1e-12) return false;
    if (pivot != column) {
      for (uint32_t index = 0u; index < 8u; ++index) {
        const double value = augmented[pivot][index];
        augmented[pivot][index] = augmented[column][index];
        augmented[column][index] = value;
      }
    }

    const double pivot_value = augmented[column][column];
    for (double& value : augmented[column]) {
      value /= pivot_value;
    }

    for (uint32_t row = 0u; row < 4u; ++row) {
      if (row == column) continue;
      const double scale = augmented[row][column];
      for (uint32_t index = 0u; index < 8u; ++index) {
        augmented[row][index] -= scale * augmented[column][index];
      }
    }
  }

  for (uint32_t row = 0u; row < 4u; ++row) {
    for (uint32_t column = 0u; column < 4u; ++column) {
      output.m[row][column] = augmented[row][4u + column];
    }
  }
  return true;
}

// The camera's axes and place in world space.
struct Pose {
  std::array<float, 3> right = {};
  std::array<float, 3> up = {};
  std::array<float, 3> forward = {};
  std::array<float, 3> position = {};
};

inline Pose GetPose(const CameraFrame& camera) {
  // camera.view is the engine's world-to-view matrix, column-major. The rows
  // of its rotation are the camera's axes in world space, and the
  // projection's signs say which way each axis points on screen (MGSV mirrors
  // X in its projection).
  const auto& view = camera.view;
  const auto axis = [&view](uint32_t row, float direction) {
    const float sign = (direction < 0.f ? -1.f : 1.f);
    return std::array<float, 3>{sign * view[row], sign * view[4u + row], sign * view[8u + row]};
  };
  Pose pose = {
      .right = axis(0u, camera.projection[0]),
      .up = axis(1u, camera.projection[5]),
      .forward = axis(2u, camera.projection[11]),
  };
  for (uint32_t component = 0u; component < 3u; ++component) {
    // Minus the rotation's transpose times the translation.
    pose.position[component] = -((view[component * 4u] * view[12]) + (view[(component * 4u) + 1u] * view[13]) + (view[(component * 4u) + 2u] * view[14]));
  }
  return pose;
}

// Camera clip distances and vertical field of view recovered from MGSV's
// reverse-Z projection for reconstruction and frame generation SDKs.
struct Lens {
  float near_distance = 0.1f;
  float far_distance = 4000.f;
  float vertical_fov = 0.f;
};

inline Lens GetLens(const CameraFrame& camera) {
  Lens lens = {.vertical_fov = 2.f * std::atan(std::abs(camera.device_to_view_depth[3]))};
  const float depth_x = camera.device_to_view_depth[0];
  const float depth_y = camera.device_to_view_depth[1];
  const float near_distance = depth_y / (1.f - depth_x);
  const float far_distance = -depth_y / depth_x;
  if (std::isfinite(near_distance) && std::isfinite(far_distance) && near_distance > 0.f && far_distance > near_distance) {
    lens.near_distance = near_distance;
    lens.far_distance = far_distance;
  }
  return lens;
}

inline std::array<float, 16> ToRowMajorFloatArray(const Matrix4d& matrix) {
  std::array<float, 16> result = {};
  for (uint32_t row = 0u; row < 4u; ++row) {
    for (uint32_t column = 0u; column < 4u; ++column) {
      result[(row * 4u) + column] = static_cast<float>(matrix.m[row][column]);
    }
  }
  return result;
}

inline void ResetMatrixHistoryLocked() {
  reset_generation.fetch_add(1u, std::memory_order_relaxed);
  committed_camera = {};
  next_reservation = 0u;
  committed_previous_view_projection = {};
  committed_previous_jitter_uv = {0.f, 0.f};
  committed_previous_view_projection_valid = false;
}

struct PublicationWriterGuard {
  PublicationWriterGuard() {
    while (publication_write_lock.test_and_set(std::memory_order_acquire)) {
      _mm_pause();
    }
  }
  PublicationWriterGuard(const PublicationWriterGuard&) = delete;
  PublicationWriterGuard& operator=(const PublicationWriterGuard&) = delete;
  PublicationWriterGuard(PublicationWriterGuard&&) = delete;
  PublicationWriterGuard& operator=(PublicationWriterGuard&&) = delete;
  ~PublicationWriterGuard() { publication_write_lock.clear(std::memory_order_release); }
};

inline void InvalidateLocked() {
  scene_publications = {};
  published_sequence.fetch_add(1u, std::memory_order_acq_rel);
  published_valid.store(false, std::memory_order_relaxed);
  published_camera_matrix_valid.store(false, std::memory_order_relaxed);
  published_camera_reprojection_valid.store(false, std::memory_order_relaxed);
  published_sequence.fetch_add(1u, std::memory_order_release);
}

inline void Invalidate() {
  const PublicationWriterGuard guard;
  InvalidateLocked();
}

inline void PublishLocked(const CameraFrame& frame) {
  published_sequence.fetch_add(1u, std::memory_order_acq_rel);
  published_reset_generation.store(reset_generation.load(std::memory_order_relaxed), std::memory_order_relaxed);
  published_cut_generation.store(frame.cut_generation, std::memory_order_relaxed);
  published_viewport_identity.store(reinterpret_cast<uintptr_t>(staged_viewport), std::memory_order_relaxed);
  published_camera_identity.store(reinterpret_cast<uintptr_t>(staged_camera), std::memory_order_relaxed);
  published_frame_token.store(frame.frame_token, std::memory_order_relaxed);
  published_sample_index.store(frame.sample_index, std::memory_order_relaxed);
  published_width.store(frame.width, std::memory_order_relaxed);
  published_height.store(frame.height, std::memory_order_relaxed);
  published_jitter_uv_x.store(frame.jitter_uv_x, std::memory_order_relaxed);
  published_jitter_uv_y.store(frame.jitter_uv_y, std::memory_order_relaxed);
  published_previous_jitter_uv_x.store(frame.previous_jitter_uv_x, std::memory_order_relaxed);
  published_previous_jitter_uv_y.store(frame.previous_jitter_uv_y, std::memory_order_relaxed);
  published_camera_matrix_valid.store(frame.camera_matrix_valid, std::memory_order_relaxed);
  published_camera_reprojection_valid.store(frame.camera_reprojection_valid, std::memory_order_relaxed);
  for (uint32_t index = 0u; index < frame.device_to_view_depth.size(); ++index) {
    published_device_to_view_depth[index].store(frame.device_to_view_depth[index], std::memory_order_relaxed);
  }
  for (uint32_t index = 0u; index < frame.current_to_previous_clip.size(); ++index) {
    published_current_to_previous_clip[index].store(frame.current_to_previous_clip[index], std::memory_order_relaxed);
  }
  published_valid.store(frame.valid, std::memory_order_relaxed);
  published_sequence.fetch_add(1u, std::memory_order_release);
  // Also save the camera per scene, but only for the presented main view whose
  // viewport and camera are the ones just staged.
  const auto owner = engine::views::GetScope().owner;
  if (owner.scene != 0u && owner.main_view && owner.presentation_matches
      && owner.viewport == reinterpret_cast<uintptr_t>(staged_viewport)
      && owner.camera == reinterpret_cast<uintptr_t>(staged_camera)) {
    auto entry = std::ranges::find_if(scene_publications, [&](const CameraFrame& candidate) {
      return candidate.scene == owner.scene && candidate.owner_generation == owner.generation;
    });
    if (entry == scene_publications.end()) {
      entry = scene_publications.begin() + next_scene_publication;
      next_scene_publication = (next_scene_publication + 1u) % scene_publications.size();
    }
    *entry = frame;
    entry->current_view_projection = staged_current_view_projection;
    entry->camera_matrix_valid = frame.camera_matrix_valid && staged_current_view_projection_valid;
    entry->publication_sequence = published_sequence.load(std::memory_order_relaxed);
    entry->reset_generation = reset_generation.load(std::memory_order_relaxed);
    entry->viewport_identity = owner.viewport;
    entry->camera_identity = owner.camera;
    entry->scene = owner.scene;
    entry->owner_generation = owner.generation;
  }
}

inline CameraFrame Get() {
  CameraFrame result = {};
  for (;;) {
    const uint64_t before = published_sequence.load(std::memory_order_acquire);
    if ((before & 1u) != 0u) continue;

    result.publication_sequence = before;
    result.reset_generation = published_reset_generation.load(std::memory_order_relaxed);
    result.cut_generation = published_cut_generation.load(std::memory_order_relaxed);
    result.viewport_identity = published_viewport_identity.load(std::memory_order_relaxed);
    result.camera_identity = published_camera_identity.load(std::memory_order_relaxed);
    result.frame_token = published_frame_token.load(std::memory_order_relaxed);
    result.sample_index = published_sample_index.load(std::memory_order_relaxed);
    result.width = published_width.load(std::memory_order_relaxed);
    result.height = published_height.load(std::memory_order_relaxed);
    result.jitter_uv_x = published_jitter_uv_x.load(std::memory_order_relaxed);
    result.jitter_uv_y = published_jitter_uv_y.load(std::memory_order_relaxed);
    result.previous_jitter_uv_x = published_previous_jitter_uv_x.load(std::memory_order_relaxed);
    result.previous_jitter_uv_y = published_previous_jitter_uv_y.load(std::memory_order_relaxed);
    result.camera_matrix_valid = published_camera_matrix_valid.load(std::memory_order_relaxed);
    result.camera_reprojection_valid = published_camera_reprojection_valid.load(std::memory_order_relaxed);
    for (uint32_t index = 0u; index < result.device_to_view_depth.size(); ++index) {
      result.device_to_view_depth[index] = published_device_to_view_depth[index].load(std::memory_order_relaxed);
    }
    for (uint32_t index = 0u; index < result.current_to_previous_clip.size(); ++index) {
      result.current_to_previous_clip[index] = published_current_to_previous_clip[index].load(std::memory_order_relaxed);
    }
    result.valid = published_valid.load(std::memory_order_relaxed);

    const uint64_t after = published_sequence.load(std::memory_order_acquire);
    if (before == after) break;
  }
  return result;
}

// Inside a scene's view build, returns that scene's saved camera, or an
// invalid one. Outside a scene, returns the latest publication. Callers hold
// publication_write_lock and keep it through any projection write based on it.
inline CameraFrame GetForSceneLocked() {
  const auto owner = engine::views::GetScope().owner;
  if (owner.scene != 0u) {
    const auto entry = std::ranges::find_if(scene_publications, [&](const CameraFrame& candidate) {
      return candidate.scene == owner.scene && candidate.owner_generation == owner.generation;
    });
    return (entry != scene_publications.end() ? *entry : CameraFrame{});
  }
  CameraFrame result = Get();
  if (result.valid && result.camera_matrix_valid && staged_current_view_projection_valid) {
    result.current_view_projection = staged_current_view_projection;
  } else {
    result.camera_matrix_valid = false;
  }
  return result;
}

inline CameraFrame GetForCapture() {
  const PublicationWriterGuard guard;
  return GetForSceneLocked();
}

// Makes this frame's camera the one the next frame reprojects against. Called
// only after its reconstructed output was installed.
inline bool Commit(const CameraFrame& frame) {
  const PublicationWriterGuard guard;
  const bool valid = frame.valid && frame.camera_matrix_valid
                     && frame.reset_generation == reset_generation.load(std::memory_order_relaxed)
                     && frame.scene != 0u && frame.reservation != 0u
                     && (!committed_camera.valid || frame.reservation > committed_camera.reservation);
  if (valid) {
    committed_camera = frame;
    committed_previous_view_projection = frame.current_view_projection;
    committed_previous_jitter_uv = {
        frame.jitter_uv_x,
        frame.jitter_uv_y,
    };
    committed_previous_view_projection_valid = true;
  }
  return valid;
}

}  // namespace mgsv::rendering::camera_state
