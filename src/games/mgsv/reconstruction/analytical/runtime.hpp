#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_ANALYTICAL_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_ANALYTICAL_RUNTIME_HPP_

// Analytical TAA owns only its resolve pipeline and two linear history images.
// Input preparation, shared textures, command storage, and fences are common to
// all reconstruction methods.

#include <array>
#include <cstdint>

#include <d3d12.h>
#include <wrl/client.h>

#include <embed/mgsv_taa.h>

#include "../d3d12.hpp"

namespace mgsv::reconstruction::analytical {

// Matches TaaResolveConstants (b1) in mgsv_taa.cs_6_8.hlsl.
struct alignas(16) ResolveConstants {
  float diagnostic_view = state::DEFAULT_DIAGNOSTIC_VIEW;
  float velocity_visualization_range = state::DEFAULT_VELOCITY_VISUALIZATION_RANGE;
  float camera_reprojection_valid = 0.f;
  float clip_tightness = state::DEFAULT_CLIP_TIGHTNESS;
  std::array<float, 2> current_jitter_uv = {0.f, 0.f};
  float history_clip_strength = state::DEFAULT_HISTORY_CLIP_STRENGTH;
  float current_frame_blend = state::DEFAULT_CURRENT_FRAME_BLEND;
  std::array<float, 16> current_to_previous_clip = {};
};

static_assert(sizeof(ResolveConstants) == 96u, "TAA resolve constants must occupy six 16-byte registers");

struct Resources {
  dx12::compute::Pipeline pipeline;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> history;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t index = 0u;
  bool initialized = false;
};

static Resources resources;

inline void InvalidateHistory(const char* /*reason*/) {
  resources.initialized = false;
}

inline void Destroy(reshade::api::device* /*device*/) {
  if (resources.pipeline.state == nullptr && resources.history[0] == nullptr && resources.history[1] == nullptr) return;
  dx12::Drain();
  resources = {};
}

inline bool Dispatch(const ValidatedFrameInputs& inputs) {
  if (!inputs.HasNativeOutputSize()) return false;
  if (resources.width != inputs.render_width || resources.height != inputs.render_height) {
    resources.initialized = false;
  }
  const bool succeeded = dx12::Execute(inputs, !resources.initialized, [&](const dx12::Evaluation& evaluation) {
    if (resources.pipeline.state == nullptr) {
      resources.pipeline.Create(evaluation.device, __mgsv_taa, 6u, 2u, 2u);
      logging::Info("created D3D12 TAA pipeline");
    }
    if (resources.width != inputs.render_width || resources.height != inputs.render_height) {
      dx12::Drain();
      for (auto& history : resources.history) {
        history = dx12::compute::CreateTexture(evaluation.device, inputs.render_width, inputs.render_height, DXGI_FORMAT_R16G16B16A16_FLOAT);
      }
      resources.width = inputs.render_width;
      resources.height = inputs.render_height;
      resources.index = 0u;
      resources.initialized = false;
    }
    const bool has_history = !evaluation.reset;
    const ResolveConstants constants = {
        .diagnostic_view = state::GetDiagnosticView(),
        .velocity_visualization_range = state::GetVelocityVisualizationRange(),
        .camera_reprojection_valid = (has_history && inputs.camera.camera_reprojection_valid ? 1.f : 0.f),
        .clip_tightness = state::GetClipTightness(),
        .current_jitter_uv = {inputs.camera.jitter_uv_x, inputs.camera.jitter_uv_y},
        .history_clip_strength = state::GetHistoryClipStrength(),
        .current_frame_blend = state::GetCurrentFrameBlend(),
        .current_to_previous_clip = inputs.camera.current_to_previous_clip,
    };
    const UINT first = evaluation.frame->Allocate(8u);
    // Without history, the resolve reads the current linear input as its
    // history, which seeds it without copying an image.
    auto* previous = (has_history ? resources.history[1u - resources.index].Get() : evaluation.color);
    auto* current = resources.history[resources.index].Get();
    const std::array<ID3D12Resource*, 5> srvs = {
        evaluation.color,
        previous,
        evaluation.motion,
        evaluation.depth,
        evaluation.motion_debug,
    };
    for (UINT index = 0u; index < srvs.size(); ++index) {
      evaluation.device->CreateShaderResourceView(srvs[index], nullptr, evaluation.frame->Cpu(first + index));
    }
    const D3D12_SHADER_RESOURCE_VIEW_DESC rain_null_srv = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MipLevels = 1u},
    };
    evaluation.device->CreateShaderResourceView(
        evaluation.rain_layer,
        (evaluation.rain_layer != nullptr ? nullptr : &rain_null_srv),
        evaluation.frame->Cpu(first + 5u));
    evaluation.device->CreateUnorderedAccessView(current, nullptr, nullptr, evaluation.frame->Cpu(first + 6u));
    evaluation.device->CreateUnorderedAccessView(evaluation.output, nullptr, nullptr, evaluation.frame->Cpu(first + 7u));
    dx12::compute::Transition(evaluation.commands, current, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (has_history) {
      dx12::compute::Transition(evaluation.commands, previous, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    resources.pipeline.Bind(evaluation.commands, *evaluation.frame, first);
    evaluation.commands->SetComputeRootConstantBufferView(1u, evaluation.constants);
    evaluation.commands->SetComputeRootConstantBufferView(2u, evaluation.frame->Upload(&constants, sizeof(constants)));
    evaluation.commands->Dispatch((inputs.render_width + 7u) / 8u, (inputs.render_height + 7u) / 8u, 1u);
    if (evaluation.timing != nullptr) {
      evaluation.timing->Mark("resolve and encode");
    }
    dx12::compute::Transition(evaluation.commands, current, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    dx12::RecordPostProcess(evaluation, current, inputs.output.width, inputs.output.height);
    dx12::compute::Transition(evaluation.commands, current, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    if (has_history) {
      dx12::compute::Transition(evaluation.commands, previous, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    }
  });
  if (succeeded) {
    resources.index = 1u - resources.index;
    resources.initialized = true;
  }
  return succeeded;
}

}  // namespace mgsv::reconstruction::analytical

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_ANALYTICAL_RUNTIME_HPP_
