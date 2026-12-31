#ifndef RENODX_GAMES_MGSV_RENDERING_D3D11_STATE_HPP_
#define RENODX_GAMES_MGSV_RENDERING_D3D11_STATE_HPP_

// Saves and restores the D3D11 state that added compute work can disturb: every
// compute binding, shader resources of all stages, and the output-merger state.
// Reconstruction, shadows and the added lighting passes wrap their dispatches
// in the game's command list with Capture and Restore. CopyConstants keeps
// copies of a draw's bound constants for added passes in later lists.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "cpu_timing.hpp"

namespace mgsv::rendering::d3d11_compute_state {

struct State {
  std::array<Microsoft::WRL::ComPtr<ID3D11SamplerState>, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> samplers;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      shader_resources;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      vertex_shader_resources;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      hull_shader_resources;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      domain_shader_resources;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      geometry_shader_resources;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      pixel_shader_resources;
  std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, D3D11_PS_CS_UAV_REGISTER_COUNT> unordered_access_views;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> constant_buffers;
  std::array<UINT, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> first_constants = {};
  std::array<UINT, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> constant_counts = {};
  bool constant_ranges_captured = false;
  std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets;
  UINT render_target_count = 0u;
  std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, D3D11_PS_CS_UAV_REGISTER_COUNT>
      output_merger_unordered_access_views;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_stencil;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend_state;
  std::array<float, 4> blend_factor = {};
  UINT sample_mask = 0u;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_stencil_state;
  UINT stencil_reference = 0u;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> compute_shader;
  std::vector<Microsoft::WRL::ComPtr<ID3D11ClassInstance>> class_instances;
  bool native_descriptors_captured = false;
};

// Also unbinds the output-merger targets so compute outputs can be bound without
// conflicts. Always call Restore afterward, even if the added work is skipped.
inline State Capture(reshade::api::command_list* cmd_list) {
  State result = {};
  if (cmd_list == nullptr || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return result;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return result;
  cpu_timing::Scope timing_scope(cpu_timing::Bucket::COMPUTE_STATE_CAPTURE);
  if (cpu_timing::IsImmediateStateSaved() && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    timing_scope.MarkRedundantCapture();
  }

  // Capture the game's bindings once. Added work binds through the native context
  // or ReShade commands and does not change the game's tracked pipeline and
  // descriptor state.
  std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> samplers = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> vertex_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> hull_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> domain_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> geometry_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> pixel_shader_resources = {};
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> unordered_access_views = {};
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> constant_buffers = {};
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> output_merger_unordered_access_views = {};
  ID3D11DepthStencilView* depth_stencil = nullptr;
  ID3D11BlendState* blend_state = nullptr;
  ID3D11DepthStencilState* depth_stencil_state = nullptr;
  std::array<ID3D11ClassInstance*, 256> class_instances = {};
  ID3D11ComputeShader* compute_shader = nullptr;
  UINT class_instance_count = static_cast<UINT>(class_instances.size());
  context->CSGetShader(&compute_shader, class_instances.data(), &class_instance_count);
  context->CSGetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
  context->CSGetShaderResources(0u, static_cast<UINT>(shader_resources.size()), shader_resources.data());
  context->VSGetShaderResources(0u, static_cast<UINT>(vertex_shader_resources.size()), vertex_shader_resources.data());
  context->HSGetShaderResources(0u, static_cast<UINT>(hull_shader_resources.size()), hull_shader_resources.data());
  context->DSGetShaderResources(0u, static_cast<UINT>(domain_shader_resources.size()), domain_shader_resources.data());
  context->GSGetShaderResources(0u, static_cast<UINT>(geometry_shader_resources.size()), geometry_shader_resources.data());
  context->PSGetShaderResources(0u, static_cast<UINT>(pixel_shader_resources.size()), pixel_shader_resources.data());
  context->CSGetUnorderedAccessViews(
      0u,
      static_cast<UINT>(unordered_access_views.size()),
      unordered_access_views.data());
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->CSGetConstantBuffers1(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data(),
                                    result.first_constants.data(), result.constant_counts.data());
    result.constant_ranges_captured = true;
  } else {
    context->CSGetConstantBuffers(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data());
  }
  // Preserve graphics bindings that compute outputs can displace.
  context->OMGetRenderTargets(
      static_cast<UINT>(render_targets.size()),
      render_targets.data(),
      &depth_stencil);
  context->OMGetRenderTargetsAndUnorderedAccessViews(
      0u,
      nullptr,
      nullptr,
      0u,
      static_cast<UINT>(output_merger_unordered_access_views.size()),
      output_merger_unordered_access_views.data());
  context->OMGetBlendState(&blend_state, result.blend_factor.data(), &result.sample_mask);
  context->OMGetDepthStencilState(&depth_stencil_state, &result.stencil_reference);
  for (size_t index = 0u; index < samplers.size(); ++index) {
    result.samplers[index].Attach(samplers[index]);
  }
  for (size_t index = 0u; index < shader_resources.size(); ++index) {
    result.shader_resources[index].Attach(shader_resources[index]);
    result.vertex_shader_resources[index].Attach(vertex_shader_resources[index]);
    result.hull_shader_resources[index].Attach(hull_shader_resources[index]);
    result.domain_shader_resources[index].Attach(domain_shader_resources[index]);
    result.geometry_shader_resources[index].Attach(geometry_shader_resources[index]);
    result.pixel_shader_resources[index].Attach(pixel_shader_resources[index]);
  }
  for (size_t index = 0u; index < unordered_access_views.size(); ++index) {
    result.unordered_access_views[index].Attach(unordered_access_views[index]);
  }
  for (size_t index = 0u; index < constant_buffers.size(); ++index) {
    result.constant_buffers[index].Attach(constant_buffers[index]);
  }
  for (size_t index = 0u; index < render_targets.size(); ++index) {
    result.render_targets[index].Attach(render_targets[index]);
    if (render_targets[index] != nullptr) result.render_target_count = static_cast<UINT>(index + 1u);
  }
  for (size_t index = 0u; index < output_merger_unordered_access_views.size(); ++index) {
    result.output_merger_unordered_access_views[index].Attach(output_merger_unordered_access_views[index]);
  }
  result.depth_stencil.Attach(depth_stencil);
  result.blend_state.Attach(blend_state);
  result.depth_stencil_state.Attach(depth_stencil_state);
  result.compute_shader.Attach(compute_shader);
  result.class_instances.resize(class_instance_count);
  for (size_t index = 0u; index < result.class_instances.size(); ++index) {
    result.class_instances[index].Attach(class_instances[index]);
  }
  result.native_descriptors_captured = true;

  constexpr std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT>
      null_output_merger_unordered_access_views = {};
  context->OMSetRenderTargetsAndUnorderedAccessViews(
      0u,
      nullptr,
      nullptr,
      0u,
      static_cast<UINT>(null_output_merger_unordered_access_views.size()),
      null_output_merger_unordered_access_views.data(),
      nullptr);
  return result;
}

inline void Restore(reshade::api::command_list* cmd_list, const State& state) {
  if (!state.native_descriptors_captured
      || cmd_list == nullptr
      || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) {
    return;
  }

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;
  const cpu_timing::Scope timing_scope(cpu_timing::Bucket::COMPUTE_STATE_RESTORE);
  std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> samplers = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> vertex_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> hull_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> domain_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> geometry_shader_resources = {};
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> pixel_shader_resources = {};
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> unordered_access_views = {};
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> constant_buffers = {};
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets = {};
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> output_merger_unordered_access_views = {};
  for (size_t index = 0u; index < samplers.size(); ++index) {
    samplers[index] = state.samplers[index].Get();
  }
  for (size_t index = 0u; index < shader_resources.size(); ++index) {
    shader_resources[index] = state.shader_resources[index].Get();
    vertex_shader_resources[index] = state.vertex_shader_resources[index].Get();
    hull_shader_resources[index] = state.hull_shader_resources[index].Get();
    domain_shader_resources[index] = state.domain_shader_resources[index].Get();
    geometry_shader_resources[index] = state.geometry_shader_resources[index].Get();
    pixel_shader_resources[index] = state.pixel_shader_resources[index].Get();
  }
  for (size_t index = 0u; index < unordered_access_views.size(); ++index) {
    unordered_access_views[index] = state.unordered_access_views[index].Get();
  }
  for (size_t index = 0u; index < constant_buffers.size(); ++index) {
    constant_buffers[index] = state.constant_buffers[index].Get();
  }
  for (size_t index = 0u; index < render_targets.size(); ++index) {
    render_targets[index] = state.render_targets[index].Get();
  }
  for (size_t index = 0u; index < output_merger_unordered_access_views.size(); ++index) {
    output_merger_unordered_access_views[index] = state.output_merger_unordered_access_views[index].Get();
  }
  std::vector<ID3D11ClassInstance*> class_instances(state.class_instances.size());
  for (size_t index = 0u; index < class_instances.size(); ++index) {
    class_instances[index] = state.class_instances[index].Get();
  }

  // Clear the added work's compute views first. D3D11 drops a shader resource
  // whose resource is still bound as an unordered access view.
  constexpr std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
      null_shader_resources = {};
  constexpr std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> null_unordered_access_views = {};
  context->CSSetShaderResources(
      0u,
      static_cast<UINT>(shader_resources.size()),
      null_shader_resources.data());
  context->CSSetUnorderedAccessViews(
      0u,
      static_cast<UINT>(null_unordered_access_views.size()),
      null_unordered_access_views.data(),
      nullptr);
  context->CSSetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
  context->CSSetShaderResources(
      0u,
      static_cast<UINT>(shader_resources.size()),
      shader_resources.data());
  context->VSSetShaderResources(
      0u,
      static_cast<UINT>(vertex_shader_resources.size()),
      vertex_shader_resources.data());
  context->HSSetShaderResources(
      0u,
      static_cast<UINT>(hull_shader_resources.size()),
      hull_shader_resources.data());
  context->DSSetShaderResources(
      0u,
      static_cast<UINT>(domain_shader_resources.size()),
      domain_shader_resources.data());
  context->GSSetShaderResources(
      0u,
      static_cast<UINT>(geometry_shader_resources.size()),
      geometry_shader_resources.data());
  context->PSSetShaderResources(
      0u,
      static_cast<UINT>(pixel_shader_resources.size()),
      pixel_shader_resources.data());
  context->CSSetUnorderedAccessViews(
      0u,
      static_cast<UINT>(unordered_access_views.size()),
      unordered_access_views.data(),
      nullptr);
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  if (state.constant_ranges_captured && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->CSSetConstantBuffers1(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data(),
                                    state.first_constants.data(), state.constant_counts.data());
  } else {
    context->CSSetConstantBuffers(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data());
  }
  context->CSSetShader(
      state.compute_shader.Get(),
      class_instances.empty() ? nullptr : class_instances.data(),
      static_cast<UINT>(class_instances.size()));

  context->OMSetRenderTargetsAndUnorderedAccessViews(
      state.render_target_count,
      render_targets.data(),
      state.depth_stencil.Get(),
      state.render_target_count,
      static_cast<UINT>(output_merger_unordered_access_views.size()) - state.render_target_count,
      output_merger_unordered_access_views.data() + state.render_target_count,
      nullptr);
  context->OMSetBlendState(state.blend_state.Get(), state.blend_factor.data(), state.sample_mask);
  context->OMSetDepthStencilState(state.depth_stencil_state.Get(), state.stencil_reference);
}

}  // namespace mgsv::rendering::d3d11_compute_state

// Copies of a draw's bound constants, recorded in the draw's command list, so
// a later list reads the values of the latest executed draw.
namespace mgsv::rendering::d3d11_constants {

struct ConstantRange {
  UINT slot = 0u;
  UINT bytes = 0u;
};

// ID3D11DeviceContext1's PSGetConstantBuffers1 or VSGetConstantBuffers1.
using BoundConstants = void (STDMETHODCALLTYPE ID3D11DeviceContext1::*)(UINT, UINT, ID3D11Buffer**, UINT*, UINT*);

// Records copies of one stage's bound constants into buffers that persist,
// one per range, from the start of each bound range. False when a range is not
// bound in full. The caller serializes access to the copies.
inline bool CopyConstants(ID3D11DeviceContext* context, BoundConstants bound, std::span<const ConstantRange> ranges,
                          std::span<Microsoft::WRL::ComPtr<ID3D11Buffer>> copies) {
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
  if (FAILED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) return false;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  for (size_t index = 0u; index < ranges.size(); ++index) {
    const auto& range = ranges[index];
    Microsoft::WRL::ComPtr<ID3D11Buffer> source;
    UINT first = 0u;
    UINT count = 0u;
    (ranged.Get()->*bound)(range.slot, 1u, &source, &first, &count);
    if (source == nullptr) return false;
    D3D11_BUFFER_DESC source_description;
    source->GetDesc(&source_description);
    if (first > source_description.ByteWidth / 16u || source_description.ByteWidth - (first * 16u) < range.bytes) return false;
    if (copies[index] == nullptr) {
      // Zeros until the list holding the first copy has run; readers treat
      // zeros as a draw not yet seen.
      const std::vector<uint8_t> zeros(range.bytes);
      const D3D11_BUFFER_DESC copy = {.ByteWidth = range.bytes, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      const D3D11_SUBRESOURCE_DATA initial = {.pSysMem = zeros.data()};
      if (FAILED(device->CreateBuffer(&copy, &initial, &copies[index]))) return false;
    }
    const D3D11_BOX box = {.left = first * 16u, .top = 0u, .front = 0u, .right = (first * 16u) + range.bytes, .bottom = 1u, .back = 1u};
    context->CopySubresourceRegion(copies[index].Get(), 0u, 0u, 0u, 0u, source.Get(), 0u, &box);
  }
  return true;
}

}  // namespace mgsv::rendering::d3d11_constants

#endif  // RENODX_GAMES_MGSV_RENDERING_D3D11_STATE_HPP_
