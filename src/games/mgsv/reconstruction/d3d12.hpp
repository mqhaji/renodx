#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_D3D12_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_D3D12_HPP_

// Moves a scene's inputs from D3D11 to D3D12 for every reconstruction method.
// One D3D11 compute dispatch (prepare_reconstruction) decodes the scene color
// and writes color, motion and depth into textures shared with D3D12. The
// method's evaluation, optional working image, bloom, Enhanced DoF, and the
// output encoding then run together on the D3D12 bridge's queue.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <embed/encode_reconstruction.h>
#include <embed/prepare_reconstruction.h>
#include <embed/temporal_depth.h>
#include <embed/working_image.h>

#include "../engine/exposure.hpp"
#include "../engine/frame_state.hpp"
#include "../engine/post_filter.hpp"
#include "../engine/river_scroll.hpp"
#include "../postprocess/bloom/fft.hpp"
#include "../postprocess/depth_of_field/enhanced.hpp"
#include "../postprocess/scene_pyramid.hpp"
#include "../rendering/d3d12_compute.hpp"
#include "../rendering/d3d12_timing.hpp"
#include "../rendering/live_shaders.hpp"
#include "../rendering/rain_layer.hpp"
#include "../rendering/surface_record.hpp"
#include "frame_inputs.hpp"
#include "logging.hpp"
#include "probe_api.hpp"
#include "state.hpp"

namespace mgsv::reconstruction::dx12 {

struct PostProcessError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

namespace compute = rendering::d3d12_compute;
using compute::Check;

struct InputTexture {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
  std::shared_ptr<rendering::SharedTexture> allocation;
  rendering::d3d12_bridge::SharedImage shared;
};

struct alignas(16) TemporalDepthConstants {
  std::array<uint32_t, 2> render_size = {};
  std::array<uint32_t, 2> output_size = {};
  std::array<float, 2> current_jitter_uv = {};
  uint32_t history_valid = 0u;
  uint32_t padding = 0u;
};
static_assert(sizeof(TemporalDepthConstants) == 32u);

struct alignas(16) WorkingImageConstants {
  float exposure_scale = 1.f;
  std::array<float, 2> jitter_uv = {};
  uint32_t has_rain_layer = 0u;
};
static_assert(sizeof(WorkingImageConstants) == 16u);

struct Runtime {
  rendering::d3d12_bridge::Bridge* bridge = nullptr;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> prepare;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
  InputTexture color;
  InputTexture motion;
  InputTexture depth;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> rain_layer_source;
  rendering::d3d12_bridge::SharedImage rain_layer_import;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, rendering::d3d12_bridge::Bridge::MAX_IN_FLIGHT> retained_rain_layer;
  InputTexture motion_debug;
  Microsoft::WRL::ComPtr<ID3D12Resource> exposure;
  compute::Pipeline encode;
  compute::Pipeline working_image;
  compute::Pipeline temporal_depth;
  Microsoft::WRL::ComPtr<ID3D12Resource> working_image_texture;
  UINT working_image_width = 0u;
  UINT working_image_height = 0u;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> depth_history;
  Microsoft::WRL::ComPtr<ID3D12Resource> native_aligned_depth;
  UINT depth_history_width = 0u;
  UINT depth_history_height = 0u;
  uint32_t depth_history_slot = 0u;
  bool depth_history_valid = false;
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, rendering::d3d12_bridge::Bridge::MAX_IN_FLIGHT> retained_aligned_depth;
  std::array<compute::Frame, rendering::d3d12_bridge::Bridge::MAX_IN_FLIGHT> frames;
  UINT width = 0u;
  UINT height = 0u;
  // The engine's river scroll updates as of the last preparation, and how many
  // preparations in a row saw none, counted to two.
  uint64_t river_scroll_updates = 0u;
  uint32_t river_scroll_pauses = 0u;
  bool last_exposure_active = false;
  bool has_exposure_history = false;
  float last_exposure_scale = 1.f;
};

// Used only under the submission execution lock, including at Present and
// while DLSS probes the device. Each submission queues a D3D11 wait on the
// D3D12 work, so the next preparation cannot overwrite inputs D3D12 is still
// reading.
static Runtime runtime;

// Live replacement of the preparation shader for the lighting probe
// (probe_api.hpp). QueueProbeReload stores a request; the scene's dispatch applies
// it before the next reconstruction.
struct ProbeUpdate {
  std::vector<uint8_t> code;
  uint64_t revision = 0u;
  bool restore = false;
};
struct ProbeState {
  std::shared_mutex mutex;
  ProbeUpdate pending;
  probe::Status status;
  // The probe bytecode in use, empty for the built-in shader. Kept as bytes so
  // the shader can be rebuilt on a new device. Changed only during submission,
  // under the execution lock.
  std::vector<uint8_t> active_code;
  bool report_submission = false;
};
static ProbeState probe_state;
static std::atomic<bool> probe_pending = false;

inline bool QueueProbeReload(const probe::Request* request, probe::Status* status) {
  if (request == nullptr || status == nullptr
      || (!request->restore && (request->code == nullptr || request->size == 0u || request->size > 16u * 1024u * 1024u))) return false;
  try {
    const std::unique_lock lock(probe_state.mutex);
    if (request->expected_revision != probe_state.status.revision) return false;
    std::vector<uint8_t> code;
    if (!request->restore) {
      code.assign(request->code, request->code + request->size);
    }
    probe_state.pending.code = std::move(code);
    probe_state.pending.restore = request->restore;
    probe_state.pending.revision = ++probe_state.status.revision;
    probe_state.status.pending = true;
    probe_state.status.error = {};
    *status = probe_state.status;
    probe_pending.store(true, std::memory_order_release);
    return true;
  } catch (...) {
    return false;  // Never unwind an allocation failure through another DLL.
  }
}

inline void ReadProbeStatus(probe::Status* status) {
  if (status == nullptr) return;
  const std::shared_lock lock(probe_state.mutex);
  *status = probe_state.status;
  const auto counts = engine::post_filter::ReadCounts();
  status->post_filter = {
      .starts = counts.starts,
      .cuts = counts.cuts,
      .lists_open_at_start = counts.lists_open_at_start,
      .unused_starts = counts.unused_starts,
      .repeated_starts = counts.repeated_starts,
  };
}

inline void UseProbe(bool attach) {
  if (attach) {
    probe::shared.RegisterModule();
    if (probe::shared.data == nullptr) return;
    const std::unique_lock lock(probe::shared.data->mutex);
    probe::shared.data->request = QueueProbeReload;
    probe::shared.data->read = ReadProbeStatus;
  } else if (probe::shared.data != nullptr) {
    {
      const std::unique_lock lock(probe::shared.data->mutex);
      probe::shared.data->request = nullptr;
      probe::shared.data->read = nullptr;
    }
    probe::shared.UnregisterModule();
  }
}

inline rendering::d3d12_bridge::Bridge& GetBridge(ID3D11Device* device) {
  runtime.bridge = &rendering::d3d12_bridge::Get(device);
  return *runtime.bridge;
}

// Waits on the CPU until all queued D3D12 work is done. Only size, model and
// method changes and teardown wait; ordinary frames never do. Release SDK
// history only after its last queued use has completed.
inline void Drain() {
  rendering::d3d12_bridge::Drain();
}

inline void Destroy() {
  Drain();
  postprocess::depth_of_field::enhanced::Destroy();
  postprocess::bloom::fft::Destroy();
  postprocess::scene_pyramid::Destroy();
  runtime = {};
}

inline InputTexture CreateInput(DXGI_FORMAT format, UINT width, UINT height) {
  auto& bridge = *runtime.bridge;
  const D3D11_TEXTURE2D_DESC description = {
      .Width = width,
      .Height = height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
      .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
  };
  InputTexture input;
  Check(bridge.device11->CreateTexture2D(&description, nullptr, &input.texture), "Create shared reconstruction input");
  Check(bridge.device11->CreateUnorderedAccessView(input.texture.Get(), nullptr, &input.uav), "Create reconstruction input UAV");
  input.allocation = rendering::ExportTexture(input.texture.Get());
  if (input.allocation == nullptr) throw std::runtime_error("Cannot export reconstruction input");
  input.shared = rendering::d3d12_bridge::SharedImage(bridge.device11.Get(), bridge.device12.Get(), input.texture.Get(), description,
                                                      D3D11_BIND_SHADER_RESOURCE, input.allocation.get());
  if (!input.shared.direct) throw std::runtime_error("Reconstruction input was not directly shared");
  return input;
}

// What a method's record callback gets for one scene: the D3D12 command list
// and the shared inputs and output, already in shader-readable states.
struct Evaluation {
  ID3D12Device* device;
  ID3D11Device* device11;
  ID3D12GraphicsCommandList* commands;
  compute::Frame* frame;
  ID3D12Resource* color;
  ID3D12Resource* motion;
  ID3D12Resource* depth;
  ID3D12Resource* rain_layer = nullptr;
  ID3D12Resource* motion_debug;
  ID3D12Resource* exposure;
  ID3D12Resource* output;
  D3D12_GPU_VIRTUAL_ADDRESS constants;
  std::array<float, 2> current_jitter_uv = {};
  float post_scene_exposure_scale = 1.f;
  bool reset = false;
  bool history_valid = false;
  bool has_rain_layer = false;
  // GPU timing of this recording, active only on a diagnostic request.
  rendering::d3d12_timing::Scope* timing;
};

// Writes the linear scene to the output in the game's encoded format.
inline void Encode(const Evaluation& evaluation, ID3D12Resource* linear_output, bool already_exposed) {
  if (runtime.encode.state == nullptr) {
    runtime.encode.Create(evaluation.device, __encode_reconstruction, 3u, 1u);
  }
  const UINT first = evaluation.frame->Allocate(4u);
  evaluation.device->CreateShaderResourceView(linear_output, nullptr, evaluation.frame->Cpu(first));
  evaluation.device->CreateShaderResourceView(evaluation.color, nullptr, evaluation.frame->Cpu(first + 1u));
  const D3D12_SHADER_RESOURCE_VIEW_DESC rain_null_srv = {
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Texture2D = {.MipLevels = 1u},
  };
  evaluation.device->CreateShaderResourceView(evaluation.rain_layer, (evaluation.rain_layer != nullptr ? nullptr : &rain_null_srv), evaluation.frame->Cpu(first + 2u));
  evaluation.device->CreateUnorderedAccessView(evaluation.output, nullptr, nullptr, evaluation.frame->Cpu(first + 3u));
  PrepareConstants encode_constants = {};
  encode_constants.current_jitter_uv = evaluation.current_jitter_uv;
  encode_constants.post_scene_exposure_scale = evaluation.post_scene_exposure_scale;
  encode_constants.padding[0] = (already_exposed ? 1.f : 0.f);
  runtime.encode.Bind(evaluation.commands, *evaluation.frame, first);
  evaluation.commands->SetComputeRootConstantBufferView(1u, evaluation.frame->Upload(&encode_constants, sizeof(encode_constants)));
  const auto target = evaluation.output->GetDesc();
  evaluation.commands->Dispatch((static_cast<UINT>(target.Width) + 7u) / 8u, (target.Height + 7u) / 8u, 1u);
  if (evaluation.timing != nullptr) {
    evaluation.timing->Mark("encode");
  }
}

// Prepares the scene's inputs on D3D11, then records `record` (the method's
// evaluation) on D3D12 and submits it. `reset` starts fresh history for this
// scene. Returns false when the bridge rejects the submission.
template <typename Record>
[[nodiscard]] bool Execute(const ValidatedFrameInputs& inputs, bool reset, Record record) {
  auto* device = reinterpret_cast<ID3D11Device*>(inputs.device->get_native());            // NOLINT(performance-no-int-to-ptr)
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(inputs.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const bool analytical = state::GetTemporalMode() == state::TemporalMode::ANALYTICAL_TAA;
  const UINT width = inputs.render_width;
  const UINT height = inputs.render_height;
  auto& bridge = GetBridge(device);
  if (runtime.prepare == nullptr) {
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> prepare;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
    compute::Pipeline temporal_depth;
    const std::span<const uint8_t> code = (probe_state.active_code.empty() ? std::span<const uint8_t>(__prepare_reconstruction) : std::span<const uint8_t>(probe_state.active_code));
    Check(device->CreateComputeShader(code.data(), code.size(), nullptr, &prepare), "Create reconstruction preparation shader");
    const D3D11_BUFFER_DESC description = {
        .ByteWidth = sizeof(PrepareConstants),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    Check(device->CreateBuffer(&description, nullptr, &constants), "Create reconstruction constants");
    temporal_depth.Create(bridge.device12.Get(), __temporal_depth, 3u, 2u, 1u);
    runtime.prepare = std::move(prepare);
    runtime.constants = std::move(constants);
    runtime.temporal_depth = std::move(temporal_depth);
  }
  // The shared inputs are reused until the render size changes.
  if (runtime.width != width || runtime.height != height) {
    Drain();
    // Create all three before replacing the old set, so a failure keeps it.
    auto color = CreateInput(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height);
    auto motion = CreateInput(DXGI_FORMAT_R16G16_FLOAT, width, height);
    auto depth = CreateInput(DXGI_FORMAT_R32_FLOAT, width, height);
    runtime.color = std::move(color);
    runtime.motion = std::move(motion);
    runtime.depth = std::move(depth);
    runtime.rain_layer_source.Reset();
    runtime.rain_layer_import = {};
    runtime.retained_rain_layer = {};
    runtime.motion_debug = {};
    runtime.width = width;
    runtime.height = height;
    logging::Info("created shared reconstruction inputs size=", width, "x", height);
  }
  if (analytical && runtime.motion_debug.texture == nullptr) {
    runtime.motion_debug = CreateInput(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height);
  }
  if (runtime.exposure == nullptr) {
    const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = 1u,
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_R32_FLOAT,
        .SampleDesc = {.Count = 1u},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    Check(bridge.device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                   D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&runtime.exposure)),
          "Create reconstruction exposure texture");
  }

  const auto exposure_record = engine::exposure::Find(inputs.camera.scene, inputs.camera.owner_generation);
  const float post_scene_exposure_scale = ((exposure_record.active && exposure_record.post_scale > 0.f) ? exposure_record.post_scale : 1.f);
  if (runtime.has_exposure_history && runtime.last_exposure_active != exposure_record.active) {
    reset = true;
  }
  runtime.has_exposure_history = true;
  runtime.last_exposure_active = exposure_record.active;
  runtime.last_exposure_scale = post_scene_exposure_scale;
  // Water's surface record holds both ocean/river depth and river pattern
  // flow. Always bind it when the size matches so ocean and paused-river depth
  // remain valid; gate only the flow delta on pause state and scroll updates.
  uint64_t river_scroll_updates = 0u;
  {
    const std::shared_lock lock(engine::river_scroll::history.mutex);
    river_scroll_updates = engine::river_scroll::history.updates;
  }
  runtime.river_scroll_pauses = (std::exchange(runtime.river_scroll_updates, river_scroll_updates) != river_scroll_updates ? 0u : std::min(runtime.river_scroll_pauses + 1u, 2u));
  const bool surface_flow_valid = (engine::frame_state::Get().pause_mask == 0u && runtime.river_scroll_pauses < 2u);
  const PrepareConstants constants = {
      .current_jitter_uv = {inputs.camera.jitter_uv_x, inputs.camera.jitter_uv_y},
      .camera_reprojection_valid = (!reset && inputs.camera.camera_reprojection_valid ? 1.f : 0.f),
      .analytical_taa = (analytical ? 1.f : 0.f),
      .render_size = {inputs.render_width, inputs.render_height},
      .reciprocal_render_size = {1.f / static_cast<float>(inputs.render_width), 1.f / static_cast<float>(inputs.render_height)},
      .current_to_previous_clip = inputs.camera.current_to_previous_clip,
      .post_scene_exposure_scale = post_scene_exposure_scale,
      .surface_flow_valid = (surface_flow_valid ? 1.f : 0.f),
  };
  // The preparation shader writes straight into the shared textures; there is
  // no extra copy.
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  Check(context->Map(runtime.constants.Get(), 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped), "Map reconstruction constants");
  std::memcpy(mapped.pData, &constants, sizeof(constants));
  context->Unmap(runtime.constants.Get(), 0u);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> surface_record;
  {
    const std::shared_lock lock(rendering::surface_record::state.mutex);
    if (rendering::surface_record::state.width == width && rendering::surface_record::state.height == height) {
      surface_record = rendering::surface_record::state.image.input;
    }
  }
  // ReShade's D3D11 handles are native COM pointers. Only this boundary touches
  // game bindings; the SDK adapters receive D3D12 resources and commands.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const std::array<ID3D11ShaderResourceView*, 5> srvs = {
      reinterpret_cast<ID3D11ShaderResourceView*>(inputs.color_srv.handle),
      reinterpret_cast<ID3D11ShaderResourceView*>(inputs.velocity_srv.handle),
      reinterpret_cast<ID3D11ShaderResourceView*>(inputs.depth_srv.handle),
      reinterpret_cast<ID3D11ShaderResourceView*>(inputs.object_velocity_srv.handle),
      surface_record.Get(),
  };
  // NOLINTEND(performance-no-int-to-ptr)
  std::array<ID3D11UnorderedAccessView*, 4> uavs = {
      runtime.color.uav.Get(),
      runtime.motion.uav.Get(),
      runtime.depth.uav.Get(),
      analytical ? runtime.motion_debug.uav.Get() : nullptr,
  };
  context->CSSetShader(runtime.prepare.Get(), nullptr, 0u);
  context->CSSetConstantBuffers(0u, 1u, runtime.constants.GetAddressOf());
  context->CSSetShaderResources(0u, static_cast<UINT>(srvs.size()), srvs.data());
  context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(uavs.size()), uavs.data(), nullptr);
  context->Dispatch((inputs.render_width + 7u) / 8u, (inputs.render_height + 7u) / 8u, 1u);
  uavs.fill(nullptr);
  context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(uavs.size()), uavs.data(), nullptr);
  const std::array<ID3D11ShaderResourceView*, 5> empty = {};
  context->CSSetShaderResources(0u, static_cast<UINT>(empty.size()), empty.data());
  if (postprocess::scene_pyramid::NeedsShaderReload() || postprocess::bloom::fft::NeedsShaderReload()
      || postprocess::depth_of_field::enhanced::NeedsShaderReload()) {
    Drain();
    postprocess::scene_pyramid::InvalidatePipeline();
    postprocess::bloom::fft::InvalidatePipelines();
    postprocess::depth_of_field::enhanced::InvalidatePipelines();
    runtime.working_image = {};
  }
  if (postprocess::scene_pyramid::NeedsResize(inputs.output.width, inputs.output.height)
      || postprocess::bloom::fft::NeedsResize(inputs.output.width, inputs.output.height)
      || postprocess::depth_of_field::enhanced::NeedsResize(inputs.output.width, inputs.output.height)
      || (runtime.working_image_texture != nullptr
          && (runtime.working_image_width != inputs.output.width || runtime.working_image_height != inputs.output.height))) {
    Drain();
    postprocess::bloom::fft::InvalidateSize();
    postprocess::scene_pyramid::InvalidateSize();
    postprocess::depth_of_field::enhanced::InvalidateSize();
    runtime.working_image_texture.Reset();
    runtime.working_image_width = 0u;
    runtime.working_image_height = 0u;
  }
  Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d11_rain_texture;
  std::shared_ptr<rendering::SharedTexture> rain_allocation;
  {
    const std::shared_lock lock(rendering::rain_layer::state.mutex);
    if (rendering::rain_layer::state.width == inputs.render_width
        && rendering::rain_layer::state.height == inputs.render_height
        && rendering::rain_layer::state.active_scene == inputs.camera.scene
        && rendering::rain_layer::state.texture != nullptr
        && rendering::rain_layer::state.allocation != nullptr) {
      d3d11_rain_texture = rendering::rain_layer::state.texture;
      rain_allocation = rendering::rain_layer::state.allocation;
    }
  }
  ID3D12Resource* rain_layer = nullptr;
  if (d3d11_rain_texture != nullptr) {
    if (runtime.rain_layer_source.Get() != d3d11_rain_texture.Get()) {
      D3D11_TEXTURE2D_DESC rain_desc = {};
      d3d11_rain_texture->GetDesc(&rain_desc);
      auto imported = rendering::d3d12_bridge::SharedImage(
          runtime.bridge->device11.Get(), runtime.bridge->device12.Get(), d3d11_rain_texture.Get(), rain_desc,
          D3D11_BIND_SHADER_RESOURCE, rain_allocation.get());
      if (imported.direct) {
        runtime.rain_layer_import = std::move(imported);
        runtime.rain_layer_source = d3d11_rain_texture;
      } else {
        static uint64_t last_rain_import_log = std::numeric_limits<uint64_t>::max();
        if (logging::ShouldLogFrame(state::CurrentFrameToken(), last_rain_import_log)) {
          logging::Warn("rain layer was not directly shared; skipping rain composite");
        }
      }
    }
    if (runtime.rain_layer_source.Get() == d3d11_rain_texture.Get()) {
      rain_layer = runtime.rain_layer_import.resource.Get();
    }
  }
  postprocess::depth_of_field::enhanced::SceneParams dof_params;
  const bool run_enhanced_dof = postprocess::depth_of_field::enhanced::TryGetBypassedParams(
      inputs.camera.scene, inputs.camera.owner_generation, &dof_params);
  ID3D12Resource* aligned_depth_d3d12 = nullptr;
  rendering::d3d12_bridge::SharedImage aligned_depth_import;
  if (inputs.output.aligned_depth.handle != 0u && inputs.output.aligned_depth_shared != nullptr) {
    auto* aligned_tex = reinterpret_cast<ID3D11Texture2D*>(inputs.output.aligned_depth.handle);  // NOLINT(performance-no-int-to-ptr)
    D3D11_TEXTURE2D_DESC aligned_desc = {};
    aligned_tex->GetDesc(&aligned_desc);
    aligned_depth_import = rendering::d3d12_bridge::SharedImage(
        bridge.device11.Get(), bridge.device12.Get(), aligned_tex, aligned_desc,
        D3D11_BIND_UNORDERED_ACCESS, inputs.output.aligned_depth_shared.get());
    if (!aligned_depth_import.direct) throw std::runtime_error("Aligned output depth was not directly shared");
    aligned_depth_d3d12 = aligned_depth_import.resource.Get();
  }
  if (aligned_depth_d3d12 != nullptr || run_enhanced_dof) {
    if (runtime.depth_history_width != inputs.output.width || runtime.depth_history_height != inputs.output.height) {
      Drain();
      auto prev = compute::CreateTexture(bridge.device12.Get(), inputs.output.width, inputs.output.height, DXGI_FORMAT_R32G32_FLOAT);
      auto next = compute::CreateTexture(bridge.device12.Get(), inputs.output.width, inputs.output.height, DXGI_FORMAT_R32G32_FLOAT);
      runtime.depth_history = {std::move(prev), std::move(next)};
      runtime.native_aligned_depth.Reset();
      runtime.depth_history_width = inputs.output.width;
      runtime.depth_history_height = inputs.output.height;
      runtime.depth_history_slot = 0u;
      runtime.depth_history_valid = false;
    }
    if (aligned_depth_d3d12 == nullptr) {
      if (runtime.native_aligned_depth == nullptr) {
        runtime.native_aligned_depth = compute::CreateTexture(bridge.device12.Get(), inputs.output.width, inputs.output.height, DXGI_FORMAT_R32_FLOAT);
      }
      aligned_depth_d3d12 = runtime.native_aligned_depth.Get();
    }
  }
  rendering::d3d12_timing::CpuSubmission::EndPart("input preparation");
  rendering::d3d12_bridge::SubmissionTiming submission_timing;
  bool diagnostic_output = false;
  const bool succeeded = runtime.bridge->Execute(
      context, runtime.color.texture.Get(),
      reinterpret_cast<ID3D11Texture2D*>(inputs.output.resource.handle),  // NOLINT(performance-no-int-to-ptr)
      {.id = inputs.camera.scene, .generation = inputs.camera.owner_generation},
      [&](const rendering::d3d12_bridge::Dispatch& dispatch) {
        auto& frame = runtime.frames[dispatch.slot_index];
        frame.Reset(runtime.bridge->device12.Get());
        const D3D12_GPU_VIRTUAL_ADDRESS constants_address = frame.Upload(&constants, sizeof(constants));
        const UINT exposure_offset = (frame.upload_cursor + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u);
        if (exposure_offset + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT > compute::Frame::UPLOAD_BYTES) {
          throw std::runtime_error("Compute upload arena exhausted");
        }
        std::memcpy(frame.mapped + exposure_offset, &post_scene_exposure_scale, sizeof(post_scene_exposure_scale));
        frame.upload_cursor = exposure_offset + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        compute::Transition(dispatch.commands, runtime.exposure.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        const D3D12_TEXTURE_COPY_LOCATION destination = {
            .pResource = runtime.exposure.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
            .SubresourceIndex = 0u,
        };
        const D3D12_TEXTURE_COPY_LOCATION source = {
            .pResource = frame.upload.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {
                .Offset = exposure_offset,
                .Footprint = {
                    .Format = DXGI_FORMAT_R32_FLOAT,
                    .Width = 1u,
                    .Height = 1u,
                    .Depth = 1u,
                    .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT,
                },
            },
        };
        dispatch.commands->CopyTextureRegion(&destination, 0u, 0u, 0u, &source, nullptr);
        compute::Transition(dispatch.commands, runtime.exposure.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        runtime.retained_rain_layer[dispatch.slot_index] = rain_layer;
        const Evaluation evaluation = {
            .device = runtime.bridge->device12.Get(),
            .device11 = runtime.bridge->device11.Get(),
            .commands = dispatch.commands,
            .frame = &frame,
            .color = dispatch.input,
            .motion = runtime.motion.shared.resource.Get(),
            .depth = runtime.depth.shared.resource.Get(),
            .rain_layer = rain_layer,
            .motion_debug = (analytical ? runtime.motion_debug.shared.resource.Get() : nullptr),
            .exposure = runtime.exposure.Get(),
            .output = dispatch.output,
            .constants = constants_address,
            .current_jitter_uv = {inputs.camera.jitter_uv_x, inputs.camera.jitter_uv_y},
            .post_scene_exposure_scale = post_scene_exposure_scale,
            .reset = reset,
            .history_valid = (!reset && inputs.camera.camera_reprojection_valid),
            .has_rain_layer = rain_layer != nullptr,
            .timing = dispatch.timing,
        };
        for (auto* input : {evaluation.color, evaluation.motion, evaluation.depth, evaluation.rain_layer, evaluation.motion_debug}) {
          if (input != nullptr) {
            compute::Transition(dispatch.commands, input, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          }
        }
        compute::Transition(dispatch.commands, dispatch.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto* linear_output = record(evaluation);
        diagnostic_output = (linear_output == nullptr);
        if (evaluation.timing != nullptr) {
          evaluation.timing->Mark("evaluate");
        }
        if (aligned_depth_d3d12 != nullptr) {
          runtime.retained_aligned_depth[dispatch.slot_index] = aligned_depth_d3d12;
          auto* prev_history = runtime.depth_history[runtime.depth_history_slot].Get();
          auto* next_history = runtime.depth_history[runtime.depth_history_slot ^ 1u].Get();
          const TemporalDepthConstants depth_constants = {
              .render_size = {inputs.render_width, inputs.render_height},
              .output_size = {inputs.output.width, inputs.output.height},
              .current_jitter_uv = {inputs.camera.jitter_uv_x, inputs.camera.jitter_uv_y},
              .history_valid = (!reset && inputs.camera.camera_reprojection_valid && runtime.depth_history_valid ? 1u : 0u),
          };
          const D3D12_GPU_VIRTUAL_ADDRESS depth_constants_address = frame.Upload(&depth_constants, sizeof(depth_constants));
          compute::Transition(dispatch.commands, aligned_depth_d3d12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          compute::Transition(dispatch.commands, prev_history, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          compute::Transition(dispatch.commands, next_history, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          const UINT first = frame.Allocate(5u);
          runtime.bridge->device12->CreateShaderResourceView(evaluation.depth, nullptr, frame.Cpu(first));
          runtime.bridge->device12->CreateShaderResourceView(evaluation.motion, nullptr, frame.Cpu(first + 1u));
          runtime.bridge->device12->CreateShaderResourceView(prev_history, nullptr, frame.Cpu(first + 2u));
          runtime.bridge->device12->CreateUnorderedAccessView(aligned_depth_d3d12, nullptr, nullptr, frame.Cpu(first + 3u));
          runtime.bridge->device12->CreateUnorderedAccessView(next_history, nullptr, nullptr, frame.Cpu(first + 4u));
          runtime.temporal_depth.Bind(dispatch.commands, frame, first);
          dispatch.commands->SetComputeRootConstantBufferView(1u, depth_constants_address);
          dispatch.commands->Dispatch((inputs.output.width + 7u) / 8u, (inputs.output.height + 7u) / 8u, 1u);
          dispatch.Mark("temporal depth");
          compute::Transition(dispatch.commands, aligned_depth_d3d12, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                              run_enhanced_dof ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON);
          compute::Transition(dispatch.commands, prev_history, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
          compute::Transition(dispatch.commands, next_history, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        }
        if (linear_output != nullptr) {
          try {
            const bool bloom_active = postprocess::bloom::fft::active.load(std::memory_order_acquire);
            const bool need_working_image = bloom_active || run_enhanced_dof;
            ID3D12Resource* encode_source = linear_output;
            bool already_exposed = false;
            bool encoded = false;
            if (need_working_image) {
              if (runtime.working_image.state == nullptr) {
                runtime.working_image.Create(evaluation.device, rendering::live_shaders::Bytes("working_image", __working_image), 2u, 1u, 1u);
              }
              if (runtime.working_image_texture == nullptr) {
                runtime.working_image_texture = compute::CreateTexture(evaluation.device, inputs.output.width, inputs.output.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
                runtime.working_image_width = inputs.output.width;
                runtime.working_image_height = inputs.output.height;
              }
              auto* working = runtime.working_image_texture.Get();
              compute::Transition(evaluation.commands, working, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
              const UINT working_first = evaluation.frame->Allocate(3u);
              evaluation.device->CreateShaderResourceView(linear_output, nullptr, evaluation.frame->Cpu(working_first));
              const D3D12_SHADER_RESOURCE_VIEW_DESC rain_null_srv = {
                  .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                  .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                  .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                  .Texture2D = {.MipLevels = 1u},
              };
              evaluation.device->CreateShaderResourceView(evaluation.rain_layer, (evaluation.rain_layer != nullptr ? nullptr : &rain_null_srv), evaluation.frame->Cpu(working_first + 1u));
              evaluation.device->CreateUnorderedAccessView(working, nullptr, nullptr, evaluation.frame->Cpu(working_first + 2u));
              const WorkingImageConstants working_constants = {
                  .exposure_scale = evaluation.post_scene_exposure_scale,
                  .jitter_uv = evaluation.current_jitter_uv,
                  .has_rain_layer = (evaluation.rain_layer != nullptr ? 1u : 0u),
              };
              runtime.working_image.Bind(evaluation.commands, *evaluation.frame, working_first);
              evaluation.commands->SetComputeRootConstantBufferView(1u, evaluation.frame->Upload(&working_constants, sizeof(working_constants)));
              evaluation.commands->Dispatch((inputs.output.width + 7u) / 8u, (inputs.output.height + 7u) / 8u, 1u);
              if (evaluation.timing != nullptr) {
                evaluation.timing->Mark("working image");
              }
              compute::Transition(evaluation.commands, working, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
              if (bloom_active) {
                postprocess::scene_pyramid::Record(evaluation.device, evaluation.commands, evaluation.frame,
                                                   working, evaluation.color,
                                                   inputs.output.width, inputs.output.height,
                                                   evaluation.current_jitter_uv, evaluation.post_scene_exposure_scale,
                                                   evaluation.timing);
                postprocess::bloom::fft::Record(evaluation.device, evaluation.device11, evaluation.commands, evaluation.frame,
                                                working, evaluation.motion, evaluation.current_jitter_uv,
                                                evaluation.history_valid, inputs.output.width, inputs.output.height,
                                                evaluation.post_scene_exposure_scale, evaluation.timing);
              }
              if (run_enhanced_dof && aligned_depth_d3d12 != nullptr) {
                encoded = postprocess::depth_of_field::enhanced::Record(
                    runtime.bridge->device12.Get(), dispatch.commands, &frame, working,
                    aligned_depth_d3d12, evaluation.color, evaluation.output, inputs, dof_params,
                    inputs.output.width, inputs.output.height, evaluation.current_jitter_uv, dispatch.timing);
                compute::Transition(dispatch.commands, aligned_depth_d3d12, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
              }
              encode_source = working;
              already_exposed = true;
            }
            // Enhanced DoF writes the encoded scene itself. Every other path
            // encodes here, including bloom-only and reconstruction-only.
            if (!encoded) {
              Encode(evaluation, encode_source, already_exposed);
            }
            if (need_working_image) {
              compute::Transition(dispatch.commands, runtime.working_image_texture.Get(),
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
            }
          } catch (const std::exception& error) {
            // Discard the whole recording. An interrupted pass can leave private
            // resources in any state, and the selected upscaler stays available.
            postprocess::bloom::fft::Finish(false);
            runtime.depth_history_valid = false;
            throw PostProcessError(error.what());
          }
          compute::Transition(dispatch.commands, linear_output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        } else if (run_enhanced_dof && aligned_depth_d3d12 != nullptr) {
          compute::Transition(dispatch.commands, aligned_depth_d3d12, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
        if (aligned_depth_d3d12 != nullptr) {
          rendering::d3d12_capture::Capture(runtime.bridge->device12.Get(), dispatch.commands, "recon_aligned_depth", aligned_depth_d3d12, D3D12_RESOURCE_STATE_COMMON);
        }
        // Shared resources always return to COMMON before D3D11 resumes.
        compute::Transition(dispatch.commands, dispatch.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        for (auto* input : {evaluation.color, evaluation.motion, evaluation.depth, evaluation.rain_layer, evaluation.motion_debug, evaluation.exposure}) {
          if (input != nullptr) {
            compute::Transition(dispatch.commands, input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
          }
        }
        rendering::d3d12_capture::Capture(runtime.bridge->device12.Get(), dispatch.commands, "recon_color", evaluation.color, D3D12_RESOURCE_STATE_COMMON);
        rendering::d3d12_capture::Capture(runtime.bridge->device12.Get(), dispatch.commands, "recon_motion", evaluation.motion, D3D12_RESOURCE_STATE_COMMON);
        rendering::d3d12_capture::Capture(runtime.bridge->device12.Get(), dispatch.commands, "recon_depth", evaluation.depth, D3D12_RESOURCE_STATE_COMMON);
        if (evaluation.has_rain_layer) {
          rendering::d3d12_capture::Capture(runtime.bridge->device12.Get(), dispatch.commands, "recon_rain_layer", evaluation.rain_layer, D3D12_RESOURCE_STATE_COMMON);
        }
        rendering::d3d12_capture::Capture(runtime.bridge->device12.Get(), dispatch.commands, "recon_encoded_output", evaluation.output, D3D12_RESOURCE_STATE_COMMON);
      },
      runtime.color.allocation.get(), inputs.output.shared_texture.get(),
      rendering::d3d12_timing::CpuSubmission::IsTiming() ? &submission_timing : nullptr);
  rendering::d3d12_timing::CpuSubmission::AddPart("bridge slot", submission_timing.preparation_us / 1000.);
  rendering::d3d12_timing::CpuSubmission::AddPart("method recording", submission_timing.recording_us / 1000.);
  // Mostly the D3D11 signal, which makes the driver submit what the frame has queued so far.
  rendering::d3d12_timing::CpuSubmission::AddPart("signal11", submission_timing.signal11_us / 1000.);
  rendering::d3d12_timing::CpuSubmission::AddPart("wait12", submission_timing.wait12_us / 1000.);
  rendering::d3d12_timing::CpuSubmission::AddPart("execute12", submission_timing.execute12_us / 1000.);
  rendering::d3d12_timing::CpuSubmission::AddPart("signal12", submission_timing.signal12_us / 1000.);
  rendering::d3d12_timing::CpuSubmission::AddPart("wait11", submission_timing.wait11_us / 1000.);
  rendering::d3d12_timing::CpuSubmission::AddPart("return_copy", submission_timing.return_copy_us / 1000.);
  if (!succeeded && runtime.bridge->rejection != nullptr) {
    // A rejected submission never reached the method's callback, so only this
    // scene fails and its history restarts. If the bridge is marked failed
    // because a submission stopped partway, throw: the caller treats that as
    // a method failure.
    if (runtime.bridge->failed) throw std::runtime_error(runtime.bridge->rejection);
    static uint64_t last_rejection_log = std::numeric_limits<uint64_t>::max();
    if (logging::ShouldLogFrame(state::CurrentFrameToken(), last_rejection_log)) {
      logging::Warn("reconstruction submission rejected scene=", inputs.camera.scene, " reason=", runtime.bridge->rejection);
    }
  }
  if (succeeded && diagnostic_output && postprocess::bloom::fft::active.load(std::memory_order_acquire)) {
    postprocess::bloom::fft::ClearOutput(context);
  }
  postprocess::bloom::fft::Finish(succeeded);
  if (succeeded && aligned_depth_d3d12 != nullptr) {
    runtime.depth_history_slot ^= 1u;
    runtime.depth_history_valid = true;
  } else {
    runtime.depth_history_valid = false;
  }
  return succeeded;
}

}  // namespace mgsv::reconstruction::dx12

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_D3D12_HPP_
