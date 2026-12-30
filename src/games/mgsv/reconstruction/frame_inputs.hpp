#pragma once

/* The engine images, camera and output target that one scene's reconstruction
 * reads, after input_capture.hpp has checked them. */

#include <array>
#include <cstdint>
#include <memory>

#include <include/reshade.hpp>

#include "../rendering/camera_state.hpp"
#include "../rendering/shared_texture.hpp"

namespace mgsv::reconstruction {

// Scene color formats the D3D12 transport can read and write without changing
// their encoding or precision. Both the scene image and the output must pass.
inline bool IsReconstructionColorTexture(const reshade::api::resource_desc& description) {
  return description.type == reshade::api::resource_type::texture_2d
         && description.texture.depth_or_layers == 1u
         && description.texture.levels == 1u
         && description.texture.samples == 1u
         && (description.texture.format == reshade::api::format::r16g16b16a16_float
             || description.texture.format == reshade::api::format::r32g32b32a32_float);
}

// Layout matches prepare_constants.hlsli.
struct alignas(16) PrepareConstants {
  std::array<float, 2> current_jitter_uv = {};
  float camera_reprojection_valid = 0.f;
  float analytical_taa = 0.f;
  std::array<uint32_t, 2> render_size = {};
  std::array<float, 2> reciprocal_render_size = {};
  std::array<float, 16> current_to_previous_clip = {};
  float post_scene_exposure_scale = 1.f;
  float surface_flow_valid = 0.f;
  std::array<float, 2> padding = {};
};

static_assert(sizeof(PrepareConstants) == 112u, "Reconstruction input constants must occupy seven 16-byte registers");

struct ColorTarget {
  reshade::api::resource resource = {0};
  uint32_t width = 0u;
  uint32_t height = 0u;
  reshade::api::format format = reshade::api::format::unknown;
  reshade::api::resource_usage usage = reshade::api::resource_usage::shader_resource;
  // Set when the target is a shared texture; holds its cached D3D12 import.
  std::shared_ptr<rendering::SharedTexture> shared_texture;
  // Shared output-size geometry depth written by Block 2's temporal_depth pass.
  reshade::api::resource aligned_depth = {0};
  std::shared_ptr<rendering::SharedTexture> aligned_depth_shared;
};

struct ValidatedFrameInputs {
  reshade::api::command_list* cmd_list = nullptr;
  reshade::api::device* device = nullptr;

  reshade::api::resource_view color_srv = {0};
  reshade::api::resource color_resource = {0};
  reshade::api::resource_desc color_description;
  reshade::api::format color_format = reshade::api::format::unknown;

  reshade::api::resource_view velocity_srv = {0};
  reshade::api::resource velocity_resource = {0};

  reshade::api::resource_view depth_srv = {0};
  reshade::api::resource depth_resource = {0};
  reshade::api::format depth_format = reshade::api::format::unknown;

  reshade::api::resource_view object_velocity_srv = {0};

  rendering::camera_state::CameraFrame camera = {};
  uint64_t frame_token = 0u;
  uint32_t sample_index = 0u;
  uint32_t render_width = 0u;
  uint32_t render_height = 0u;
  ColorTarget output = {};

  // Analytical TAA always needs equal sizes. FSR and DLSS write a separate,
  // larger output while upscaling.
  [[nodiscard]] bool HasNativeOutputSize() const {
    return render_width != 0u && render_height != 0u
           && render_width == output.width && render_height == output.height;
  }
};

}  // namespace mgsv::reconstruction
