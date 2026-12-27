/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_SCENE_RECORDS_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_SCENE_RECORDS_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <utility>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../engine/render_targets.hpp"
#include "../engine/views.hpp"
#include "../rendering/camera_state.hpp"
#include "../rendering/inputs.hpp"
#include "../rendering/producer_records.hpp"
#include "../rendering/submission.hpp"
#include "logging.hpp"
#include "state.hpp"

// Records the depth, motion and jitter each scene was drawn with for the
// lighting history (rendering/producer_records.hpp). They are known here
// because reconstruction decides whether a scene has jitter.
namespace mgsv::reconstruction::scene_records {

// Called at the light draws. Pairs the depth the draw reads (t2) with this
// scene's camera sample; the draw's b2 range qualifies it as the game's
// 480-byte scene layout.
inline void CaptureScene(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr || !rendering::producer_records::enabled.load(std::memory_order_acquire)) return;
  const auto selected = rendering::inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11Buffer> original;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  rendering::producer_records::Scene scene;
  if (state::IsEnabled()) {
    const auto camera = rendering::camera_state::GetForCapture();
    scene.current_jitter_uv = {camera.jitter_uv_x, camera.jitter_uv_y};
    scene.camera_publication = camera.publication_sequence;
    scene.camera_generation = camera.reset_generation;
    scene.camera_sample = camera.sample_index;
    scene.jitter_valid = camera.valid && camera.camera_matrix_valid;
  } else {
    scene.jitter_valid = true;
  }
  UINT first_constant = 0u;
  UINT constant_count = 0u;
  context->PSGetShaderResources(2u, 1u, &depth);
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->PSGetConstantBuffers1(2u, 1u, &original, &first_constant, &constant_count);
  } else {
    context->PSGetConstantBuffers(2u, 1u, &original);
  }
  if (original != nullptr && depth != nullptr) {
    D3D11_BUFFER_DESC description = {};
    original->GetDesc(&description);
    if (context1 == nullptr) constant_count = description.ByteWidth / 16u;
    if (constant_count >= 30u && (static_cast<uint64_t>(first_constant) * 16u) + 480u <= description.ByteWidth) {
      depth->GetResource(&scene.depth);
    }
  }
  rendering::producer_records::Record(cmd_list, {
                                                    .device = selected.device,
                                                    .generation = selected.generation,
                                                    .scene = std::move(scene),
                                                });
}

// Called by engine::motion_vectors on the thread building a view, after the
// engine has recorded the view's camera-velocity pass and before it ends that
// pass, so the pass's target and inputs are still bound. Records the motion
// and camera; reconstruction takes its own inputs where post-processing starts.
inline void OnCameraVelocityRecorded() {
  if (!rendering::producer_records::enabled.load(std::memory_order_acquire)) return;
  try {
    const auto context = engine::views::Unwrap(engine::views::GetRecording().d3d_context);
    // The engine records the pass on a deferred context.
    if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_DEFERRED) return;
    auto* cmd_list = rendering::submission::FindRecordingList(context.Get());
    if (cmd_list == nullptr) return;
    const rendering::submission::ExecutionGuard execution_guard;
    const auto images = engine::render_targets::ReadFrameImages();
    auto motion = rendering::inputs::CaptureMotion(cmd_list, images[static_cast<size_t>(engine::render_targets::FrameTarget::VELOCITY)].texture.Get());
    // The lighting history tracks this capture through its own submissions.
    // Without reconstruction the scene has no jitter, so no camera is attached
    // and the jitter counts as known. With it, a failed capture carries no
    // camera and no valid jitter.
    const bool reconstructing = state::IsEnabled();
    rendering::producer_records::Producer producer = {
        .device = cmd_list->get_device(),
        .generation = motion.generation,
        .motion = std::move(motion),
        .velocity_projection_jitter_scale = (reconstructing ? 1.f : 0.f),
        .jitter_valid = !reconstructing,
        .kind = rendering::producer_records::ProducerKind::MOTION,
    };
    if (reconstructing && producer.motion.velocity != nullptr) {
      const auto camera = rendering::camera_state::GetForCapture();
      producer.motion_jitter_uv = {camera.jitter_uv_x, camera.jitter_uv_y};
      producer.camera_publication = camera.publication_sequence;
      producer.camera_generation = camera.reset_generation;
      producer.camera_sample = camera.sample_index;
      producer.jitter_valid = camera.valid && camera.camera_matrix_valid;
    }
    rendering::producer_records::Record(cmd_list, std::move(producer));
  } catch (const std::exception& error) {
    // The engine continues its pass; the lighting history gets no motion for this view.
    static std::atomic_flag reported;
    if (!reported.test_and_set(std::memory_order_relaxed)) {
      logging::Warn("recording the camera-velocity pass failed: ", error.what());
    }
  }
}

}  // namespace mgsv::reconstruction::scene_records

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_SCENE_RECORDS_HPP_
