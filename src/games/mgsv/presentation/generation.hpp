/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_GENERATION_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_GENERATION_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "../reconstruction/camera_state.hpp"

// What the two frame generators (fsr.hpp and dlss.hpp) share: the settings they
// read, the note for the menu when no frames are generated, and the rule for
// when a generator's history starts again.
namespace mgsv::presentation {

// FrameGenerationMode as it was at startup: 0 for none, 1 for AMD FSR, 2 for
// NVIDIA DLSS. Set once, before the game creates its swap chain: the game keeps
// the swap chain it was given, and that swap chain keeps its generator.
inline std::atomic<uint32_t> startup_mode = 0u;

// Whether the settings ask for generated frames now, read at each Present.
inline std::atomic<bool> generate = false;

// Why no frames are generated although the setting asks for them, for the
// settings menu; nullptr while generation can run.
inline std::atomic<const char*> unavailable_reason = nullptr;
inline constexpr const char* NOT_STARTED = "Frame generation could not start. Check ReShade.log for the reason.";
inline constexpr const char* STOPPED = "Frame generation stopped after an error. Check ReShade.log for the reason, then restart the game.";

// A scene's camera in world space, and whether the generator's history
// continues into the scene.
struct Step {
  std::array<float, 3> right = {};
  std::array<float, 3> up = {};
  std::array<float, 3> forward = {};
  std::array<float, 3> position = {};
  // Since the scene before, when this scene follows it.
  float frame_ms = 1000.f / 60.f;
  // Why the history starts again at this scene; nullptr when it continues.
  const char* restart = nullptr;
};

// What a generator keeps between presents to tell whether a scene continues
// the one before.
struct History {
  // Counts the game's presents.
  uint64_t frame = 0u;
  // The last scene given to the generator, when, and where its camera was;
  // none since the generator was created while `prepared` is false.
  uint64_t scene_frame = 0u;
  std::chrono::steady_clock::time_point scene_time;
  std::array<float, 3> scene_forward = {};
  std::array<float, 3> scene_position = {};
  bool prepared = false;

  // Once for each present that shows a scene, after counting it in `frame`.
  Step Advance(const reconstruction::camera_state::CameraFrame& camera, float vertical_fov) {
    // camera.view is the engine's world-to-view matrix, column-major. The
    // rows of its rotation are the camera's axes in world space, and the
    // projection's signs say which way each axis points on screen (MGSV
    // mirrors X in its projection).
    const auto& view = camera.view;
    const auto axis = [&view](uint32_t row, float direction) {
      const float sign = (direction < 0.f ? -1.f : 1.f);
      return std::array<float, 3>{sign * view[row], sign * view[4u + row], sign * view[8u + row]};
    };
    Step step = {
        .right = axis(0u, camera.projection[0]),
        .up = axis(1u, camera.projection[5]),
        .forward = axis(2u, camera.projection[11]),
    };
    float turn = 0.f;
    float moved = 0.f;
    for (uint32_t component = 0u; component < 3u; ++component) {
      // Minus the rotation's transpose times the translation.
      step.position[component] = -((view[component * 4u] * view[12]) + (view[(component * 4u) + 1u] * view[13]) + (view[(component * 4u) + 2u] * view[14]));
      turn += step.forward[component] * scene_forward[component];
      moved += (step.position[component] - scene_position[component]) * (step.position[component] - scene_position[component]);
    }
    const auto now = std::chrono::steady_clock::now();
    if (!prepared) {
      step.restart = "the generator is new.";
    } else if (scene_frame + 1u != frame) {
      step.restart = "no frame was generated from the one before.";
    } else if (!camera.camera_reprojection_valid) {
      // The motion vectors do not lead back to the scene of the frame before.
      step.restart = "the scene does not continue the one before.";
    } else {
      step.frame_ms = std::clamp(std::chrono::duration<float, std::milli>(now - scene_time).count(), 1.f, 1000.f);
      // A cut: the frame before did not show the middle of this one, or the
      // camera moved 5 m, farther than play moves it in one frame. Then the
      // two frames must not be blended.
      if (turn < std::cos(0.5f * vertical_fov) || moved > 25.f) {
        step.restart = "the camera cut.";
      }
    }
    prepared = true;
    scene_frame = frame;
    scene_time = now;
    scene_forward = step.forward;
    scene_position = step.position;
    return step;
  }
};

}  // namespace mgsv::presentation

#endif  // RENODX_GAMES_MGSV_PRESENTATION_GENERATION_HPP_
