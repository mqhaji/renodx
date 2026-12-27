// SPDX-License-Identifier: MIT

#ifndef RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_COMPOSITE_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_COMPOSITE_HPP_

#include <array>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <shared_mutex>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../engine/views.hpp"
#include "../../rendering/camera_state.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/submission.hpp"
#include "../indirect_lighting_mode.hpp"
#include "result.hpp"
#include "runtime.hpp"

// The native reflection composite with Enhanced reflections. BeginComposite
// schedules a D3D11 pass just before the draw, which records this frame's scene
// for the next frame's rays and marks the pixels that take the result, and the
// composite's port then reads the result.
namespace mgsv::lighting::reflections {

// The shader view of the scene depth that the late pass reads, made once per
// depth texture. It is kept here rather than on the texture,
// where the view would keep its own resource alive. The previous texture is
// released when it is replaced.
struct SceneDepthView {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;  // Null when the texture cannot be read.
};
inline SceneDepthView scene_depth_view;

inline void ReleaseSceneDepthView() {
  const std::unique_lock lock(scene_depth_view.mutex);
  scene_depth_view.resource.Reset();
  scene_depth_view.view.Reset();
}

struct __declspec(uuid("1EE8B040-9DA4-48C3-B2F7-072AC1B4E522")) CompositeState {
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 4> previous;
  bool active = false;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) { cmd_list->create_private_data<CompositeState>(); }
inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) { cmd_list->destroy_private_data<CompositeState>(); }
inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* state = cmd_list->get_private_data<CompositeState>()) *state = {};
}

// Runs at the native reflection composite, which still writes the scene. Insert
// the late pass just before it, after sky and forward lighting have drawn, and
// bind the result at t18-t21 for the composite to read.
inline bool BeginComposite(reshade::api::command_list* cmd_list) {
  if (!UsesEnhancedIndirectLighting()) return true;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> material;
  context->PSGetShaderResources(0u, 1u, &source);
  context->PSGetShaderResources(2u, 1u, &material);
  Microsoft::WRL::ComPtr<ID3D11Resource> material_resource;
  if (material != nullptr) material->GetResource(&material_resource);
  auto result = reflections::result::Read(cmd_list->get_device(), material_resource.Get());
  // The late scene must cover the same pixel grid as the G-buffer.
  if (source != nullptr && result != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    D3D11_TEXTURE2D_DESC description = {};
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
    source->GetResource(&resource);
    source->GetDesc(&view);
    if (SUCCEEDED(resource.As(&texture))) texture->GetDesc(&description);
    if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0u
        || description.Width != result->width || description.Height != result->height
        || description.SampleDesc.Count != 1u || description.ArraySize != 1u
        || (view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && view.Format != DXGI_FORMAT_R32G32B32A32_FLOAT)) {
      source.Reset();
      Report("MgsvReflections: late scene format or pixel grid does not match the G-buffer");
    }
  }
  auto* state = cmd_list->get_private_data<CompositeState>();
  if (state == nullptr) return true;
  std::array<ID3D11ShaderResourceView*, 4> outputs = {};
  if (result != nullptr) {
    // Bound readiness tells the composite this view's native trace was
    // canceled. If the late scene is unusable, readiness stays unavailable and
    // the scene is left unchanged instead of exposing the canceled trace.
    outputs[3] = result->ready.srv.Get();
  }
  if (source != nullptr && result != nullptr) {
    outputs = {result->images[0].srv.Get(), result->images[1].srv.Get(), result->environment.srv.Get(), result->ready.srv.Get()};
    // The depth bound to this draw is the scene depth: the G-buffer depth the
    // engine copies after composition, made nearer by every forward draw since
    // that wrote depth. The late pass compares the two to find pixels a forward
    // layer covers. Without a readable view it treats every pixel as uncovered.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scene_depth;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
    context->OMGetRenderTargets(0u, nullptr, &depth_target);
    if (depth_target == nullptr) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) reshade::log::message(reshade::log::level::warning, "MgsvReflections: no depth target at the reflection composite; forward layers do not exclude reflection receivers");
    } else {
      Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
      depth_target->GetResource(&depth_resource);
      const std::unique_lock lock(scene_depth_view.mutex);
      if (scene_depth_view.resource != depth_resource) {
        scene_depth_view.resource = depth_resource;
        scene_depth_view.view.Reset();
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        D3D11_TEXTURE2D_DESC description = {};
        if (SUCCEEDED(depth_resource.As(&texture))) texture->GetDesc(&description);
        // Typeless depth storage permits a typed view of the depth plane.
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        switch (description.Format) {
          case DXGI_FORMAT_R32G8X24_TYPELESS: format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
          case DXGI_FORMAT_R24G8_TYPELESS:    format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
          case DXGI_FORMAT_R32_TYPELESS:      format = DXGI_FORMAT_R32_FLOAT; break;
          default:                            break;
        }
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        depth_resource->GetDevice(&device);
        const D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u}};
        if (format == DXGI_FORMAT_UNKNOWN || (description.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0u
            || description.Width != result->width || description.Height != result->height
            || description.SampleDesc.Count != 1u || description.ArraySize != 1u
            || FAILED(device->CreateShaderResourceView(depth_resource.Get(), &view, &scene_depth_view.view))) {
          Report("MgsvReflections: scene depth is not readable on the G-buffer's pixel grid; forward layers do not exclude reflection receivers");
        }
      }
      scene_depth = scene_depth_view.view;
    }
    const auto record_scene = [source, result, scene_depth](auto* submitted, const rendering::submission::Execution&) {
      auto* context = reinterpret_cast<ID3D11DeviceContext*>(submitted->get_native());  // NOLINT(performance-no-int-to-ptr)
      // Clear readiness first, so a frame that was not traced keeps native
      // environment light and never exposes the canceled trace's old texture.
      const std::array<float, 4> fallback = {};
      context->ClearUnorderedAccessViewFloat(result->ready.uav.Get(), fallback.data());
      // Match this scene with the frame the hand-off prepared at submission,
      // not at worker recording time.
      const auto owner = engine::views::GetScope().owner;
      const auto camera = rendering::camera_state::GetForCapture();
      const auto& frame = runtime.frame;
      if (!frame.camera.valid || !camera.valid || camera.scene != owner.scene || camera.owner_generation != owner.generation
          || camera.reservation != frame.camera.reservation || camera.scene != frame.camera.scene
          || camera.owner_generation != frame.camera.owner_generation || frame.result.lock() != result) {
        Report("MgsvReflections: late scene has no matching hand-off; retaining native fallback");
        return;
      }
      const auto saved = rendering::d3d11_compute_state::Capture(submitted);
      Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
      auto* geometry = frame.geometry.Get();
      if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
        ranged->CSSetConstantBuffers1(0u, 1u, &geometry, &frame.geometry_first, &frame.geometry_count);
      } else {
        context->CSSetConstantBuffers(0u, 1u, &geometry);
      }
      std::array<ID3D11ShaderResourceView*, 4> inputs = {source.Get(), frame.depth.Get(), scene_depth.Get(), result->environment.srv.Get()};
      std::array<ID3D11UnorderedAccessView*, 2> outputs = {runtime.scene.uav.Get(), frame.traced ? result->ready.uav.Get() : nullptr};
      context->CSSetShader(runtime.pipelines.record_scene.Get(), nullptr, 0u);
      context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      context->Dispatch((result->width + 7u) / 8u, (result->height + 7u) / 8u, 1u);
      inputs.fill(nullptr);
      outputs.fill(nullptr);
      context->CSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
      context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
      rendering::d3d11_compute_state::Restore(submitted, saved);
      runtime.scene_camera = frame.camera;
    };
    if (!rendering::submission::Schedule(cmd_list, {.run = record_scene})) {
      // native_chain::OnTrace already cleared readiness in GPU order, so the
      // composite keeps environment light.
      Report("MgsvReflections: could not insert work at native reflection composition");
    }
  } else {
    Report("MgsvReflections: missing late scene or reflection material target");
  }
  // Scheduling can close the command list recorded so far and reset its
  // private data. Save the displaced inputs afterward, so EndComposite can
  // always restore them.
  std::array<ID3D11ShaderResourceView*, 4> previous = {};
  context->PSGetShaderResources(18u, static_cast<UINT>(previous.size()), previous.data());
  for (size_t index = 0u; index < previous.size(); ++index) state->previous[index].Attach(previous[index]);
  state->active = true;
  context->PSSetShaderResources(18u, static_cast<UINT>(outputs.size()), outputs.data());
  return true;
}

inline void EndComposite(reshade::api::command_list* cmd_list) {
  auto* state = cmd_list->get_private_data<CompositeState>();
  if (state == nullptr || !state->active) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11ShaderResourceView*, 4> previous = {};
  for (size_t index = 0u; index < previous.size(); ++index) previous[index] = state->previous[index].Get();
  context->PSSetShaderResources(18u, static_cast<UINT>(previous.size()), previous.data());
  *state = {};
}

}  // namespace mgsv::lighting::reflections

#endif  // RENODX_GAMES_MGSV_LIGHTING_REFLECTIONS_COMPOSITE_HPP_
