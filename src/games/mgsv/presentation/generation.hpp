/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_GENERATION_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_GENERATION_HPP_

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

#include "../rendering/camera_state.hpp"

// What the frame generators (fsr.hpp, dlss.hpp, and xess.hpp) share: the
// settings they read, the note for the menu when no frames are generated, and
// the rule for when a generator's history starts again.
namespace mgsv::presentation {

enum class Provider : uint32_t {
  OFF = 0u,
  AMD_FSR = 1u,
  NVIDIA_DLSS = 2u,
  INTEL_XESS = 3u,
};

inline Provider NormalizeProvider(float value) {
  switch (static_cast<uint32_t>(value)) {
    case static_cast<uint32_t>(Provider::AMD_FSR):     return Provider::AMD_FSR;
    case static_cast<uint32_t>(Provider::NVIDIA_DLSS): return Provider::NVIDIA_DLSS;
    case static_cast<uint32_t>(Provider::INTEL_XESS):  return Provider::INTEL_XESS;
    default:                                            return Provider::OFF;
  }
}

// FrameGenerationMode as it was at startup. Set once, before the game creates
// its swap chain: the game keeps the swap chain it was given, and that swap
// chain keeps its generator.
inline std::atomic<Provider> startup_provider = Provider::OFF;

// Whether the settings ask for generated frames now, read at each Present.
inline std::atomic<bool> generate = false;

// Why no frames are generated although the setting asks for them, for the
// settings menu; nullptr while generation can run.
inline std::atomic<const char*> unavailable_reason = nullptr;
inline constexpr const char* NOT_STARTED = "Frame generation could not start. Check ReShade.log for the reason.";
inline constexpr const char* STOPPED = "Frame generation stopped after an error. Check ReShade.log for the reason, then restart the game.";

// Whether the last Present showed generated frames, and how many total frames
// were presented per game frame (1 while off, 2+ while frame generation runs),
// for the motion blur.
inline std::atomic<bool> showing = false;
inline std::atomic<uint32_t> presented_frames = 1u;

// A scene's camera in world space, and whether the generator's history
// continues into the scene.
struct Step {
  rendering::camera_state::Pose pose;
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
  // The last scene given to the generator and when; none since the generator
  // was created while `prepared` is false.
  uint64_t scene_frame = 0u;
  std::chrono::steady_clock::time_point scene_time;
  bool prepared = false;

  // Once for each present that shows a scene, after counting it in `frame`.
  Step Advance(const rendering::camera_state::CameraFrame& camera) {
    Step step = {.pose = rendering::camera_state::GetPose(camera)};
    const auto now = std::chrono::steady_clock::now();
    if (!prepared) {
      step.restart = "the generator is new.";
    } else if (scene_frame + 1u != frame) {
      step.restart = "no frame was generated from the one before.";
    } else if (!camera.camera_reprojection_valid) {
      // The motion vectors do not lead back to the scene of the frame before,
      // or the camera cut (reconstruction/dispatch.hpp).
      step.restart = "the scene does not continue the one before.";
    } else {
      step.frame_ms = std::clamp(std::chrono::duration<float, std::milli>(now - scene_time).count(), 1.f, 1000.f);
    }
    prepared = true;
    scene_frame = frame;
    scene_time = now;
    return step;
  }
};

}  // namespace mgsv::presentation

#endif  // RENODX_GAMES_MGSV_PRESENTATION_GENERATION_HPP_
