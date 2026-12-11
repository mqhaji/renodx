// SPDX-License-Identifier: MIT
// Copyright and license notices: README.md#credits-and-license.

#ifndef SRC_GAMES_MGSV_GTVBGI_AMBIENT_DIFFUSE_HPP_
#define SRC_GAMES_MGSV_GTVBGI_AMBIENT_DIFFUSE_HPP_

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../../utils/data.hpp"
#include "../../rendering/inputs.hpp"
#include "../../rendering/producer_records.hpp"

// Native ambient diffuse inputs for the diffuse AO/GI chain. A sky lighting
// draw writes a half-size ambient image, which the game then upsamples into the
// native diffuse target. Capture snapshots that upsampler's small inputs, so the
// application shader can rebuild the ambient term and apply AO to it alone.
// OnDiffuseCopied publishes the native diffuse copy that the chain starts from.
// The light probe volume callbacks add the target that holds the probes'
// direction.
namespace mgsv::lighting::ambient_diffuse {

inline constexpr GUID SKY_SOURCE_GUID = {.Data1 = 0xa1465c18, .Data2 = 0x1276, .Data3 = 0x4697, .Data4 = {0x8a, 0xd0, 0x9c, 0x21, 0x35, 0xf7, 0xd8, 0x43}};
// The sky draw's light probe sum (t4), whose alpha is the sky's weight against
// the probes, as an interface on the sky draw's output.
inline constexpr GUID SKY_WEIGHT_GUID = {.Data1 = 0x5d0c7e21, .Data2 = 0x8b3f, .Data3 = 0x4c1a, .Data4 = {0x9e, 0x47, 0x2f, 0x61, 0xd8, 0x0b, 0xa3, 0x95}};
// The light probe volumes' second target, as an interface on the probe sum they
// draw into: how each pixel's probe light changes with direction.
inline constexpr GUID PROBE_DIRECTION_GUID = {.Data1 = 0x3be7a4c9, .Data2 = 0x61d2, .Data3 = 0x4f08, .Data4 = {0xb3, 0x5a, 0x7c, 0x90, 0x1e, 0x46, 0xd2, 0x8f}};

// Snapshot the small inputs to native ambient upsampling, not a new full-size
// ambient image. The application shader reproduces that upsampling later.
struct Target {
  uint64_t generation = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> clear_view;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> weights;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> weight_view;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth;
  // The game's probe sum, read in place by the application: nothing writes it
  // between the sky draw and the skin scatter (all twelve reference captures).
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sky_weight_view;
  // The probes' direction target (OnProbeVolumeDraw), also read in place.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> probe_direction;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> probe_direction_view;
  UINT first_constant = 0u;
  UINT constant_count = 0u;
  UINT width = 0u;
  UINT height = 0u;
  UINT source_width = 0u;
  UINT source_height = 0u;
  UINT constant_bytes = 0u;
  DXGI_FORMAT source_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT weight_format = DXGI_FORMAT_UNKNOWN;
};

// Pairs each native diffuse texture with its copied ambient inputs. The key
// texture is not kept alive; its destruction releases the stored copies.
inline renodx::utils::data::ParallelFlatHashMap<ID3D11Resource*, std::shared_ptr<Target>, std::shared_mutex> targets;

inline std::shared_ptr<Target> Read(reshade::api::device* device, ID3D11Resource* diffuse) {
  const auto selected = inputs::ReadSelection(device);
  if (selected.device == nullptr || diffuse == nullptr) return {};
  std::shared_ptr<Target> result;
  targets.if_contains(diffuse, [&](const auto& entry) {
    const auto& [resource, target] = entry;
    if (target != nullptr && target->generation == selected.generation) {
      result = target;
    }
  });
  return result;
}

inline void OnSkyDrawn(reshade::api::command_list* cmd_list) {
  const auto selected = inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  context->OMGetRenderTargets(1u, &output, nullptr);
  if (output == nullptr) return;
  output->GetResource(&resource);
  // The tag marks the texture as this sky draw's output, not that its contents
  // are current. Capture copies the upsampler's actual input in GPU order, which
  // also covers replayed command lists.
  resource->SetPrivateData(SKY_SOURCE_GUID, sizeof(selected.generation), &selected.generation);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> probe_sum;
  context->PSGetShaderResources(4u, 1u, &probe_sum);
  if (probe_sum != nullptr) {
    resource->SetPrivateDataInterface(SKY_WEIGHT_GUID, probe_sum.Get());
  } else {
    resource->SetPrivateData(SKY_WEIGHT_GUID, 0u, nullptr);
  }
}

// Set once a command list has started the direction target over. One job draws
// all of a view's volumes (ExecuteDrawLight, docs/render-engine.html) and the
// game clears its probe sum in another list, so the first volume draw of a list
// clears the direction target; a replayed list then clears it too.
struct __declspec(uuid("5C0F7A36-2E84-4D19-A6B1-93D07C4E5F28")) ProbeVolumeList {
  bool started = false;
  // The direction target is bound for the draw in progress, which the port
  // then replaces.
  bool bound = false;
};

inline void OnInitCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->create_private_data<ProbeVolumeList>();
}

inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* list = cmd_list->get_private_data<ProbeVolumeList>()) {
    *list = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  cmd_list->destroy_private_data<ProbeVolumeList>();
}

// Draw callbacks of the light probe volume ports (SSLighting2_SH_MultiBlend).
// The port's second output goes to a target of the probe sum's size, bound for
// the draw only. The game's blend state covers both targets, so the direction
// is blended as the light is.
inline void OnProbeVolumeDraw(reshade::api::command_list* cmd_list) {
  auto* list = cmd_list->get_private_data<ProbeVolumeList>();
  if (list == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  Microsoft::WRL::ComPtr<ID3D11Resource> probe_sum;
  context->OMGetRenderTargets(1u, &output, &depth);
  if (output == nullptr) return;
  output->GetResource(&probe_sum);
  Microsoft::WRL::ComPtr<IUnknown> tagged;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> direction;
  UINT bytes = sizeof(IUnknown*);
  if (SUCCEEDED(probe_sum->GetPrivateData(PROBE_DIRECTION_GUID, &bytes, tagged.ReleaseAndGetAddressOf()))) {
    tagged.As(&direction);
  }
  if (direction == nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> created;
    if (FAILED(probe_sum.As(&texture))) return;
    D3D11_TEXTURE2D_DESC description = {};
    texture->GetDesc(&description);
    if (description.ArraySize != 1u || description.MipLevels != 1u || description.SampleDesc.Count != 1u) return;
    description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    description.CPUAccessFlags = description.MiscFlags = 0u;
    auto* device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
    if (FAILED(device->CreateTexture2D(&description, nullptr, &created))
        || FAILED(device->CreateRenderTargetView(created.Get(), nullptr, &direction))) return;
    probe_sum->SetPrivateDataInterface(PROBE_DIRECTION_GUID, direction.Get());
  }
  if (!list->started) {
    // No direction, and the alpha the game's blend multiplies the first volume by.
    const std::array<float, 4> start = {0.f, 0.f, 0.f, 1.f};
    context->ClearRenderTargetView(direction.Get(), start.data());
    list->started = true;
  }
  const std::array<ID3D11RenderTargetView*, 2> targets = {output.Get(), direction.Get()};
  context->OMSetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), depth.Get());
  list->bound = true;
}

inline void OnProbeVolumeDrawn(reshade::api::command_list* cmd_list) {
  auto* list = cmd_list->get_private_data<ProbeVolumeList>();
  if (list == nullptr || !list->bound) return;
  list->bound = false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
  context->OMGetRenderTargets(1u, &output, &depth);
  context->OMSetRenderTargets(1u, output.GetAddressOf(), depth.Get());
}

// The sky's light as the game last drew it (every frame), for directional AO
// and for the ambient light to follow the physical sky. Rows 0 to 11 are
// PsWork (b7) of SH_SphereMap_ps's tile 0, the sky: one 4x4 matrix per channel
// of the sky's unexposed irradiance over pi. Rows 12 to 14 are rows 8 to 10 of
// that draw's cPSScene (b2), view space to world space, and row 15 is its
// row 23, m_exposure.
inline constexpr UINT SKY_RECORD_BYTES = 16u * 16u;

struct SkyRecord {
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  reshade::api::device* device = nullptr;
  uint64_t generation = 0u;
};

inline SkyRecord sky_record;

// Draw callback of SH_SphereMap_ps, which draws each 16x16 tile of the SH
// sphere maps; tile 0 is at the viewport's origin. The copies are recorded in
// the draw's command list, so a replayed list refreshes the record too.
inline void OnSkyTileDrawn(reshade::api::command_list* cmd_list) {
  const auto selected = inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  context->RSGetViewports(&viewport_count, &viewport);
  if (viewport_count == 0u || viewport.TopLeftX != 0.f || viewport.TopLeftY != 0.f) return;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context1)))) return;
  Microsoft::WRL::ComPtr<ID3D11Buffer> work;
  Microsoft::WRL::ComPtr<ID3D11Buffer> scene;
  UINT work_first = 0u;
  UINT work_count = 0u;
  UINT scene_first = 0u;
  UINT scene_count = 0u;
  context1->PSGetConstantBuffers1(7u, 1u, &work, &work_first, &work_count);
  context1->PSGetConstantBuffers1(2u, 1u, &scene, &scene_first, &scene_count);
  if (work == nullptr || scene == nullptr) return;
  D3D11_BUFFER_DESC work_desc = {};
  D3D11_BUFFER_DESC scene_desc = {};
  work->GetDesc(&work_desc);
  scene->GetDesc(&scene_desc);
  const UINT work_begin = work_first * 16u;
  const UINT scene_begin = (scene_first + 8u) * 16u;
  const UINT exposure_begin = (scene_first + 23u) * 16u;
  if (work_begin + (12u * 16u) > work_desc.ByteWidth || exposure_begin + 16u > scene_desc.ByteWidth) return;
  const std::unique_lock lock(sky_record.mutex);
  if (sky_record.device != selected.device || sky_record.buffer == nullptr) {
    auto* device = reinterpret_cast<ID3D11Device*>(selected.device->get_native());  // NOLINT(performance-no-int-to-ptr)
    const D3D11_BUFFER_DESC record = {.ByteWidth = SKY_RECORD_BYTES, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    sky_record.buffer.Reset();
    if (FAILED(device->CreateBuffer(&record, nullptr, &sky_record.buffer))) return;
    sky_record.device = selected.device;
  }
  const D3D11_BOX work_box = {.left = work_begin, .top = 0u, .front = 0u, .right = work_begin + (12u * 16u), .bottom = 1u, .back = 1u};
  const D3D11_BOX scene_box = {.left = scene_begin, .top = 0u, .front = 0u, .right = scene_begin + (3u * 16u), .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(sky_record.buffer.Get(), 0u, 0u, 0u, 0u, work.Get(), 0u, &work_box);
  context->CopySubresourceRegion(sky_record.buffer.Get(), 0u, 12u * 16u, 0u, 0u, scene.Get(), 0u, &scene_box);
  const D3D11_BOX exposure_box = {.left = exposure_begin, .top = 0u, .front = 0u, .right = exposure_begin + 16u, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(sky_record.buffer.Get(), 0u, 15u * 16u, 0u, 0u, scene.Get(), 0u, &exposure_box);
  sky_record.generation = selected.generation;
}

inline void Capture(reshade::api::command_list* cmd_list) {
  // 1. Recognize the native ambient upsampler by its tagged half-size input.
  // t0 is ambient, t2 is full-size depth, and t3 is the 4x4 phase-weight table.
  const auto selected = inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11ShaderResourceView*, 4> bound = {};
  context->PSGetShaderResources(0u, static_cast<UINT>(bound.size()), bound.data());
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 4> inputs;
  for (UINT index = 0u; index < bound.size(); ++index) {
    inputs[index].Attach(bound[index]);
  }
  if (inputs[0] == nullptr || inputs[2] == nullptr || inputs[3] == nullptr) return;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output;
  Microsoft::WRL::ComPtr<ID3D11Resource> destination;
  Microsoft::WRL::ComPtr<ID3D11Resource> source;
  Microsoft::WRL::ComPtr<ID3D11Resource> depth;
  Microsoft::WRL::ComPtr<ID3D11Resource> weights;
  context->OMGetRenderTargets(1u, &output, nullptr);
  if (output == nullptr) return;
  output->GetResource(&destination);
  inputs[0]->GetResource(&source);
  inputs[2]->GetResource(&depth);
  inputs[3]->GetResource(&weights);
  uint64_t generation = 0u;
  UINT bytes = sizeof(generation);
  if (FAILED(source->GetPrivateData(SKY_SOURCE_GUID, &bytes, &generation)) || generation != selected.generation) return;
  // GetPrivateData adds a reference to an interface stored with
  // SetPrivateDataInterface; Attach takes it over.
  Microsoft::WRL::ComPtr<IUnknown> tagged_probe_sum;
  bytes = sizeof(IUnknown*);
  if (FAILED(source->GetPrivateData(SKY_WEIGHT_GUID, &bytes, tagged_probe_sum.ReleaseAndGetAddressOf()))) tagged_probe_sum.Reset();
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sky_weight_view;
  if (tagged_probe_sum != nullptr) tagged_probe_sum.As(&sky_weight_view);
  // The sky draw writes over the probe sum the volumes drew into, so the
  // upsampler's input carries the direction target.
  Microsoft::WRL::ComPtr<IUnknown> tagged_direction;
  bytes = sizeof(IUnknown*);
  if (FAILED(source->GetPrivateData(PROBE_DIRECTION_GUID, &bytes, tagged_direction.ReleaseAndGetAddressOf()))) {
    tagged_direction.Reset();
  }
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> probe_direction;
  if (tagged_direction != nullptr) {
    tagged_direction.As(&probe_direction);
  }
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source_texture;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> output_texture;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> weight_texture;
  if (FAILED(source.As(&source_texture)) || FAILED(destination.As(&output_texture))
      || FAILED(depth.As(&depth_texture)) || FAILED(weights.As(&weight_texture))) return;
  D3D11_TEXTURE2D_DESC source_desc = {};
  D3D11_TEXTURE2D_DESC output_desc = {};
  D3D11_TEXTURE2D_DESC depth_desc = {};
  D3D11_TEXTURE2D_DESC weight_desc = {};
  source_texture->GetDesc(&source_desc);
  output_texture->GetDesc(&output_desc);
  depth_texture->GetDesc(&depth_desc);
  weight_texture->GetDesc(&weight_desc);
  // 2. Check the exact upsampling setup: texture layouts, full-size viewport,
  // point-wrap sampler s8, and matching vertex and pixel b5 ranges. A different
  // upsampler must not be mistaken for the ambient contribution.
  D3D11_SHADER_RESOURCE_VIEW_DESC source_view = {};
  D3D11_SHADER_RESOURCE_VIEW_DESC weight_view = {};
  inputs[0]->GetDesc(&source_view);
  inputs[3]->GetDesc(&weight_view);
  if (source_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || source_view.Texture2D.MostDetailedMip != 0u
      || source_view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT
      || weight_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || weight_view.Texture2D.MostDetailedMip != 0u
      || source_desc.MipLevels != 1u || source_desc.ArraySize != 1u || source_desc.SampleDesc.Count != 1u
      || weight_desc.MipLevels != 1u || weight_desc.ArraySize != 1u || weight_desc.SampleDesc.Count != 1u
      || weight_desc.Width != 4u || weight_desc.Height != 4u
      || (weight_view.Format != DXGI_FORMAT_B8G8R8A8_UNORM && weight_view.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
      || source_desc.Width != output_desc.Width / 2u || source_desc.Height != output_desc.Height / 2u
      || depth_desc.Width != output_desc.Width || depth_desc.Height != output_desc.Height
      || (output_desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS && output_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
      || output_desc.MipLevels != 1u || output_desc.ArraySize != 1u || output_desc.SampleDesc.Count != 1u) return;
  D3D11_RENDER_TARGET_VIEW_DESC output_view = {};
  output->GetDesc(&output_view);
  if (output_view.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || output_view.Texture2D.MipSlice != 0u
      || output_view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) return;
  // Without a probe sum of the ambient image's size, the sky weight reads 0.
  if (sky_weight_view != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> probe_sum;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> probe_sum_texture;
    D3D11_SHADER_RESOURCE_VIEW_DESC probe_sum_view = {};
    D3D11_TEXTURE2D_DESC probe_sum_desc = {};
    sky_weight_view->GetDesc(&probe_sum_view);
    sky_weight_view->GetResource(&probe_sum);
    if (SUCCEEDED(probe_sum.As(&probe_sum_texture))) probe_sum_texture->GetDesc(&probe_sum_desc);
    if (probe_sum_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || probe_sum_view.Texture2D.MostDetailedMip != 0u
        || probe_sum_desc.Width != source_desc.Width || probe_sum_desc.Height != source_desc.Height) sky_weight_view.Reset();
  }
  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  context->RSGetViewports(&viewport_count, &viewport);
  if (viewport_count != 1u || viewport.TopLeftX != 0.f || viewport.TopLeftY != 0.f
      || viewport.Width != static_cast<float>(output_desc.Width) || viewport.Height != static_cast<float>(output_desc.Height)) return;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
  context->PSGetSamplers(8u, 1u, &sampler);
  if (sampler == nullptr) return;
  D3D11_SAMPLER_DESC sampler_desc = {};
  sampler->GetDesc(&sampler_desc);
  if (sampler_desc.Filter != D3D11_FILTER_MIN_MAG_MIP_POINT || sampler_desc.AddressU != D3D11_TEXTURE_ADDRESS_WRAP
      || sampler_desc.AddressV != D3D11_TEXTURE_ADDRESS_WRAP) return;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  Microsoft::WRL::ComPtr<ID3D11Buffer> pixel_constants;
  Microsoft::WRL::ComPtr<ID3D11Buffer> vertex_constants;
  UINT first = 0u;
  UINT count = 0u;
  UINT vertex_first = 0u;
  UINT vertex_count = 0u;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->PSGetConstantBuffers1(5u, 1u, &pixel_constants, &first, &count);
    context1->VSGetConstantBuffers1(5u, 1u, &vertex_constants, &vertex_first, &vertex_count);
  } else {
    context->PSGetConstantBuffers(5u, 1u, &pixel_constants);
    context->VSGetConstantBuffers(5u, 1u, &vertex_constants);
  }
  if (pixel_constants == nullptr || pixel_constants != vertex_constants || first != vertex_first || count != vertex_count) return;
  D3D11_BUFFER_DESC constant_desc = {};
  pixel_constants->GetDesc(&constant_desc);
  if (context1 == nullptr) {
    count = constant_desc.ByteWidth / 16u;
  }
  if (count < 13u || (static_cast<uint64_t>(first) * 16u) + 208u > constant_desc.ByteWidth) return;
  // 3. Reuse the snapshots, keyed by the native diffuse target, while their
  // sizes, formats, and binding ranges still match. Those properties are cached
  // in Target instead of queried from the snapshots on every ambient draw.
  auto target = Read(cmd_list->get_device(), destination.Get());
  if (target == nullptr || target->source_width != source_desc.Width || target->source_height != source_desc.Height
      || target->constant_bytes != constant_desc.ByteWidth || target->depth.Get() != depth.Get()
      || target->weight_format != weight_view.Format || target->source_format != source_desc.Format
      || target->sampler.Get() != sampler.Get() || target->first_constant != first || target->constant_count != count
      || target->sky_weight_view.Get() != sky_weight_view.Get() || target->probe_direction.Get() != probe_direction.Get()) {
    auto created = std::make_shared<Target>();
    created->generation = selected.generation;
    created->width = output_desc.Width;
    created->height = output_desc.Height;
    created->source_width = source_desc.Width;
    created->source_height = source_desc.Height;
    created->constant_bytes = constant_desc.ByteWidth;
    created->source_format = source_desc.Format;
    created->weight_format = weight_view.Format;
    created->depth = depth;
    created->sampler = sampler;
    created->sky_weight_view = std::move(sky_weight_view);
    created->first_constant = first;
    created->constant_count = count;
    auto* device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
    source_desc.Usage = D3D11_USAGE_DEFAULT;
    source_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    source_desc.CPUAccessFlags = source_desc.MiscFlags = 0u;
    weight_desc.Usage = D3D11_USAGE_DEFAULT;
    weight_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    weight_desc.CPUAccessFlags = weight_desc.MiscFlags = 0u;
    constant_desc.Usage = D3D11_USAGE_DEFAULT;
    constant_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constant_desc.CPUAccessFlags = constant_desc.MiscFlags = constant_desc.StructureByteStride = 0u;
    const D3D11_RENDER_TARGET_VIEW_DESC clear_desc = {.Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
    if (FAILED(device->CreateTexture2D(&source_desc, nullptr, &created->image))
        || FAILED(device->CreateShaderResourceView(created->image.Get(), &source_view, &created->view))
        || FAILED(device->CreateRenderTargetView(created->image.Get(), &clear_desc, &created->clear_view))
        || FAILED(device->CreateTexture2D(&weight_desc, nullptr, &created->weights))
        || FAILED(device->CreateShaderResourceView(created->weights.Get(), &weight_view, &created->weight_view))
        || FAILED(device->CreateBuffer(&constant_desc, nullptr, &created->constants))) return;
    // Without a view the probes' share keeps AO alone.
    if (probe_direction != nullptr) {
      Microsoft::WRL::ComPtr<ID3D11Resource> direction;
      probe_direction->GetResource(&direction);
      device->CreateShaderResourceView(direction.Get(), nullptr, &created->probe_direction_view);
    }
    created->probe_direction = std::move(probe_direction);
    const std::array<float, 4> missing = {0.f, 0.f, 0.f, -1.f};
    context->ClearRenderTargetView(created->clear_view.Get(), missing.data());
    std::shared_ptr<Target> retired;
    targets.erase_if(destination.Get(), [&](auto& entry) {
      auto& [resource, previous] = entry;
      retired = std::move(previous);
      return true;
    });
    target = std::move(created);
    targets.insert_or_assign(destination.Get(), target);
  }
  // 4. Record the copies in this command list, so they capture the pixels and
  // constants as they are at this draw, also when the list is replayed.
  context->CopyResource(target->image.Get(), source.Get());
  context->CopyResource(target->weights.Get(), weights.Get());
  context->CopyResource(target->constants.Get(), pixel_constants.Get());
  static std::atomic_flag reported = {};
  if (!reported.test_and_set(std::memory_order_relaxed)) {
    reshade::log::message(reshade::log::level::info, "MgsvLighting: ambient diffuse snapshot commands recorded before direct lighting");
  }
}

inline void OnDiffuseCopied(reshade::api::command_list* cmd_list,
                            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prepared_source = {}) {
  const auto selected = inputs::ReadSelection(cmd_list->get_device());
  if (selected.device == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output;
  Microsoft::WRL::ComPtr<ID3D11Resource> source;
  Microsoft::WRL::ComPtr<ID3D11Resource> destination;
  context->PSGetShaderResources(0u, 1u, &input);
  context->OMGetRenderTargets(1u, &output, nullptr);
  if (input == nullptr || output == nullptr) return;
  input->GetResource(&source);
  output->GetResource(&destination);
  // Publish the copy's source and destination as a producer record. It reaches
  // consumers in submission order, after the native copy and before the
  // lighting inserted at the skin scatter. A record needs no command-list split.
  temporal_inputs::Record(cmd_list, {
                                        .device = selected.device,
                                        .generation = selected.generation,
                                        .kind = temporal_inputs::ProducerKind::DIFFUSE_COPY,
                                        .copy_source = std::move(source),
                                        .copy_destination = std::move(destination),
                                        .prepared_source = std::move(prepared_source),
                                    });
}

inline bool OnClearRenderTarget(reshade::api::command_list* cmd_list, reshade::api::resource_view view,
                                const float* /*color*/, uint32_t /*count*/, const reshade::api::rect* /*rects*/) {
  // When the game clears a diffuse target, mark its snapshot missing (alpha -1)
  // in GPU order. Until the ambient upsampler copies it again, the application
  // pass must leave direct lighting untouched.
  if (view.handle == 0u || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11) return false;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  reinterpret_cast<ID3D11RenderTargetView*>(view.handle)->GetResource(&resource);  // NOLINT(performance-no-int-to-ptr)
  const auto target = Read(cmd_list->get_device(), resource.Get());
  if (target != nullptr) {
    const std::array<float, 4> missing = {0.f, 0.f, 0.f, -1.f};
    reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native())->ClearRenderTargetView(target->clear_view.Get(), missing.data());  // NOLINT(performance-no-int-to-ptr)
  }
  return false;
}

inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  std::shared_ptr<Target> retired;
  targets.erase_if(reinterpret_cast<ID3D11Resource*>(resource.handle), [&](auto& entry) {  // NOLINT(performance-no-int-to-ptr)
    auto& [native_diffuse, target] = entry;
    retired = std::move(target);
    return true;
  });
}

inline void Reset() {
  std::vector<std::shared_ptr<Target>> retired;
  targets.for_each_m([&](auto& entry) {
    auto& [resource, target] = entry;
    retired.push_back(std::move(target));
  });
  targets.clear();
  const std::unique_lock lock(sky_record.mutex);
  sky_record.buffer.Reset();
  sky_record.device = nullptr;
}

}  // namespace mgsv::lighting::ambient_diffuse

#endif  // SRC_GAMES_MGSV_GTVBGI_AMBIENT_DIFFUSE_HPP_
