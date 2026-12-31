// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_PROBE_CONTROLS_HPP_
#define RENODX_GAMES_MGSV_RENDERING_PROBE_CONTROLS_HPP_

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>

#include "../../../utils/mutex.hpp"
#include "../../../utils/settings.hpp"
#include "../engine/exposure.hpp"
#include "../engine/frame_state.hpp"
#include "../engine/game_frame.hpp"
#include "../engine/post_filter.hpp"
#include "../engine/render_targets.hpp"
#include "../engine/sky_state.hpp"
#include "../engine/views.hpp"
#include "camera_state.hpp"
#include "cpu_timing.hpp"
#include "d3d12_bridge.hpp"
#include "d3d12_capture.hpp"
#include "d3d12_dred.hpp"
#include "d3d12_timing.hpp"
#include "live_shaders.hpp"
#include "probe_api.hpp"

// Provides probe_api.hpp. Nothing here runs unless the probe calls it.
namespace mgsv::rendering::probe {

// Applies a setting whose change is a transition owned by one feature, the way
// that feature's menu does. Returns false for a key it does not own.
using Transition = bool (*)(std::string_view key, float value);
static std::atomic<Transition> transition = nullptr;
static std::atomic<void (*)(EngineState*)> read_extra_state = nullptr;
static std::atomic<HandoffCallback> registered_handoff = nullptr;

// Pair each attach with a detach before the module unloads.
inline void UseProbe(bool attach) {
  if (attach) {
    shared.RegisterModule();
    if (shared.data == nullptr) return;
    d3d12_bridge::dred_query.store(
        +[]() {
          return shared.data != nullptr && shared.data->dred_requested.load(std::memory_order_acquire);
        },
        std::memory_order_release);
    const std::unique_lock lock(shared.data->mutex);
    shared.data->get_setting = +[](const char* key, float* value) {
      if (key == nullptr || value == nullptr || renodx::utils::settings::settings == nullptr) return false;
      const auto* setting = renodx::utils::settings::FindSetting(key);
      if (setting == nullptr || !setting->HasNumericValue()) return false;
      const std::shared_lock settings_lock(renodx::utils::mutex::global_mutex);
      *value = setting->GetValue();
      return true;
    };
    shared.data->set_setting = +[](const char* key, float value) {
      if (key == nullptr || !std::isfinite(value) || renodx::utils::settings::settings == nullptr) return false;
      const std::string_view name = key;
      if (const auto apply = transition.load(std::memory_order_acquire); apply != nullptr && apply(name, value)) {
        return true;
      }
      auto* setting = renodx::utils::settings::FindSetting(key);
      if (setting == nullptr || !setting->HasNumericValue()) return false;
      // A labeled setting is an index into its labels.
      const float maximum = (setting->labels.empty() ? setting->max : static_cast<float>(setting->labels.size() - 1u));
      const float applied = (setting->value_type == renodx::utils::settings::SettingValueType::BOOLEAN
                                 ? std::round(std::clamp(value, 0.f, 1.f))
                                 : std::clamp(value, setting->min, maximum));
      const std::unique_lock settings_lock(renodx::utils::mutex::global_mutex);
      const float previous = setting->GetValue();
      setting->Set(applied)->Write();
      // The menu reports a change the same way, after writing the bound value.
      setting->on_change_value(previous, setting->GetValue());
      return true;
    };
    shared.data->request_d3d12_timing = d3d12_timing::Request;
    shared.data->read_d3d12_timing = d3d12_timing::Read;
    shared.data->replace_shader = live_shaders::Replace;
    shared.data->list_settings = +[](SettingEntry* out, size_t capacity) {
      if (renodx::utils::settings::settings == nullptr) return size_t{0};
      const std::shared_lock settings_lock(renodx::utils::mutex::global_mutex);
      size_t total = 0u;
      for (const auto* setting : *renodx::utils::settings::settings) {
        if (setting == nullptr || !setting->HasNumericValue() || setting->key.empty()) continue;
        if (out != nullptr && total < capacity) {
          SettingEntry entry = {
              .value = setting->GetValue(),
              .min = setting->min,
              .max = (setting->labels.empty() ? setting->max : static_cast<float>(setting->labels.size() - 1u)),
              .is_boolean = (setting->value_type == renodx::utils::settings::SettingValueType::BOOLEAN),
          };
          std::snprintf(entry.key.data(), entry.key.size(), "%s", setting->key.c_str());
          out[total] = entry;
        }
        ++total;
      }
      return total;
    };
    shared.data->read_engine_state = +[](EngineState* out) {
      if (out == nullptr) return;
      const auto sky = engine::sky_state::Get();
      const auto post = engine::post_filter::ReadCounts();
      const auto owner = engine::views::GetPresentationOwner();
      const auto frame_state = engine::frame_state::Get();
      const auto exposure_record = engine::exposure::Latest();
      camera_state::CameraFrame camera = {};
      {
        const camera_state::PublicationWriterGuard guard;
        const camera_state::CameraFrame* best = nullptr;
        for (const auto& candidate : camera_state::scene_publications) {
          if (!candidate.valid) continue;
          if (owner.scene != 0u && candidate.scene == owner.scene && candidate.owner_generation == owner.generation) {
            best = &candidate;
            break;
          }
          if (best == nullptr || candidate.publication_sequence > best->publication_sequence) {
            best = &candidate;
          }
        }
        if (best != nullptr) {
          camera = *best;
        } else if (camera_state::committed_camera.valid) {
          camera = camera_state::committed_camera;
        } else {
          camera = camera_state::Get();
        }
      }
      const auto pose = camera_state::GetPose(camera);
      *out = {
          .toward_sun = sky.toward_sun,
          .sun_lux = sky.sun_lux,
          .moon_lux = sky.moon_lux,
          .cloudiness = sky.cloudiness,
          .sky_color_sun_scale = sky.sky_color_sun_scale,
          .directional_light_color = sky.directional_light_color,
          .beam_share = sky.beam_share,
          .withheld_light_scale = sky.withheld_light_scale,
          .location = sky.location,
          .camera_height = sky.camera_height,
          .sky_updates = sky.updates,
          .fog_exposure = engine::sky_state::FogExposure(),
          .physical_sky_drawn = engine::sky_state::physical_sky_drawn.load(std::memory_order_relaxed),
          .ambient_follows_sky = engine::sky_state::ambient_follows_sky.load(std::memory_order_relaxed),
          .forward_beam_share = engine::sky_state::forward_beam_share.load(std::memory_order_relaxed),
          .submitted_frame = engine::game_frame::Submitted(),
          .post_filter_starts = post.starts,
          .post_filter_cuts = post.cuts,
          .post_filter_lists_open_at_start = post.lists_open_at_start,
          .post_filter_unused_starts = post.unused_starts,
          .post_filter_repeated_starts = post.repeated_starts,
          .camera_valid = camera.valid,
          .camera_matrix_valid = camera.camera_matrix_valid,
          .camera_reprojection_valid = camera.camera_reprojection_valid,
          .camera_scene = camera.scene,
          .camera_owner_generation = camera.owner_generation,
          .camera_reservation = camera.reservation,
          .camera_publication_sequence = camera.publication_sequence,
          .camera_reset_generation = camera.reset_generation,
          .camera_sample_index = camera.sample_index,
          .camera_width = camera.width,
          .camera_height_px = camera.height,
          .jitter_uv = {camera.jitter_uv_x, camera.jitter_uv_y},
          .device_to_view_depth = camera.device_to_view_depth,
          .pose_position = pose.position,
          .pose_forward = pose.forward,
          .pose_up = pose.up,
          .pose_right = pose.right,
          .presentation_scene = owner.scene,
          .presentation_generation = owner.generation,
          .presentation_render_size = owner.render_size,
          .presentation_rectangle = owner.rectangle,
          .presentation_main_view = owner.main_view,
          .frame_state_valid = frame_state.valid,
          .frame_camera_cut = frame_state.camera_cut,
          .frame_loading = frame_state.loading,
          .frame_title_screen = frame_state.title_screen,
          .frame_demo_camera = frame_state.demo_camera,
          .frame_faded_out = frame_state.faded_out,
          .frame_fade_state = frame_state.fade_state,
          .frame_pause_mask = frame_state.pause_mask,
          .frame_mission = frame_state.mission,
          .frame_active_camera = frame_state.active_camera,
          .frame_cut_generation = frame_state.cut_generation,
          .shareable_targets_created = engine::render_targets::shareable_targets_created.load(std::memory_order_acquire),
          .fog_volume_cells = engine::render_targets::fog_volume_cells.load(std::memory_order_acquire),
          .post_scene_exposure_active = exposure_record.active,
          .true_exposure = exposure_record.true_exposure,
          .scene_scale = exposure_record.scene_scale,
      };
      if (const auto extra = read_extra_state.load(std::memory_order_acquire); extra != nullptr) {
        extra(out);
      }
    };
    shared.data->read_dred = d3d12_dred::Read;
    shared.data->request_d3d12_capture = d3d12_capture::Request;
    shared.data->read_d3d12_capture = d3d12_capture::ReadStatus;
    shared.data->request_cpu_timing = cpu_timing::Request;
    shared.data->read_cpu_timing = cpu_timing::Read;
    shared.data->set_handoff_callback = +[](HandoffCallback callback) {
      registered_handoff.store(callback, std::memory_order_release);
      if (callback == nullptr) {
        d3d12_bridge::handoff_callback.store(nullptr, std::memory_order_release);
        return;
      }
      d3d12_bridge::handoff_callback.store(
          +[](const char* stream, uint8_t stage, ID3D11DeviceContext* context) {
            if (const auto cb = registered_handoff.load(std::memory_order_acquire); cb != nullptr) {
              cb(stream, static_cast<HandoffStage>(stage), context);
            }
          },
          std::memory_order_release);
    };
  } else if (shared.data != nullptr) {
    d3d12_bridge::dred_query.store(nullptr, std::memory_order_release);
    d3d12_bridge::handoff_callback.store(nullptr, std::memory_order_release);
    registered_handoff.store(nullptr, std::memory_order_release);
    {
      const std::unique_lock lock(shared.data->mutex);
      shared.data->get_setting = nullptr;
      shared.data->set_setting = nullptr;
      shared.data->request_d3d12_timing = nullptr;
      shared.data->read_d3d12_timing = nullptr;
      shared.data->replace_shader = nullptr;
      shared.data->list_settings = nullptr;
      shared.data->read_engine_state = nullptr;
      shared.data->read_dred = nullptr;
      shared.data->request_d3d12_capture = nullptr;
      shared.data->read_d3d12_capture = nullptr;
      shared.data->request_cpu_timing = nullptr;
      shared.data->read_cpu_timing = nullptr;
      shared.data->set_handoff_callback = nullptr;
    }
    shared.UnregisterModule();
  }
}

}  // namespace mgsv::rendering::probe

#endif  // RENODX_GAMES_MGSV_RENDERING_PROBE_CONTROLS_HPP_
