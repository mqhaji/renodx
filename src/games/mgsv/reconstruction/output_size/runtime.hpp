/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_OUTPUT_SIZE_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_OUTPUT_SIZE_RUNTIME_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../../../utils/command_action.hpp"
#include "../../../../utils/hash.hpp"
#include "../../engine/draw_2d.hpp"
#include "../../engine/render_targets.hpp"
#include "../../engine/shader_names.hpp"
#include "../../rendering/cpu_timing.hpp"
#include "../../rendering/submission.hpp"
#include "../logging.hpp"
#include "../resolution.hpp"
#include "../state.hpp"
#include "resources.hpp"

// Routes the game's post-processing draws, copies, and clears that follow
// reconstruction to the output textures in resources.hpp, and restores the
// native bindings after each draw. It runs in ReShade callbacks on the game's
// recording threads.
namespace mgsv::reconstruction::output_size {

// Set by the settings and read by the game's UI recording workers. Hiding UI
// draws does not disable menu input or the RenoDX overlay.
static std::atomic_bool ui_visible = true;

// Native pixel-shader constant buffers that hold dimensions or sampling offsets
// this file adjusts for output-sized targets.
struct ConstantBinding {
  UINT slot;           // Shader register: b0 system, b2 scene, or b5 object data.
  UINT minimum_bytes;  // Minimum supported native layout size within the bound range.
};
inline constexpr auto CONSTANT_BINDINGS = std::to_array<ConstantBinding>({
    {.slot = 0u, .minimum_bytes = 64u},
    {.slot = 2u, .minimum_bytes = 480u},
    {.slot = 5u, .minimum_bytes = 208u},
});
inline constexpr uint32_t CONSTANT_BINDINGS_MASK = (1u << CONSTANT_BINDINGS.size()) - 1u;
// Begin saves all of t0..t15, so End also restores unused slots that a target
// change displaced.
inline constexpr uint32_t PIXEL_INPUT_COUNT = 16u;
inline constexpr uint32_t PIXEL_INPUT_MASK = (1u << PIXEL_INPUT_COUNT) - 1u;
// Native DoF sprites also read their baked color and mask through VS t0/t1.
inline constexpr uint32_t VERTEX_INPUT_COUNT = 2u;
// The sprite port reads the size patch here; the game's shader leaves b1 unused.
inline constexpr UINT DOF_SPRITE_SIZE_SLOT = 1u;
// One metadata word records the shader's actual reads: bits 0..2 identify the
// constant bindings above, bit 3 marks the lens flare shader (it draws
// depth-tested flare sprites into a separate layer), and bit 4 says the
// texture reads are known. Bits 16..31 identify sampled texture slots t0..t15.
inline constexpr uint32_t LENS_FLARE_SHADER_FLAG = 8u;
inline constexpr uint32_t PIXEL_INPUTS_KNOWN_FLAG = 16u;
inline constexpr uint32_t PIXEL_INPUTS_SHIFT = 16u;

// Byte offsets in MGSV's native b0, b2, and b5 layouts. The remaining fields
// are copied unchanged, including values outside a draw's selected range.
inline constexpr UINT SYSTEM_BUFFER_SIZE_OFFSET = 32u;
inline constexpr UINT SCENE_VIEWPORT_SIZE_OFFSET = 352u;
inline constexpr UINT OBJECT_LOCAL_PARAM_OFFSET = 144u;
inline constexpr UINT OBJECT_LAST_PARAM_OFFSET = 192u;

// How one existing native draw is routed to output-sized textures.
struct Pass {
  uint32_t shader_hash;
  uint32_t observation_bit;  // Groups related draws under one success log message.
  const char* name;
  bool resize_targets = false;               // Allow a qualified draw to create enlarged targets.
  bool require_scene_input = false;          // Require a redirected t0 before changing this draw.
  bool display_output = false;               // Read our scene, but keep the game's final output target.
  bool keep_scene_size = false;              // Keep native b2 dimensions (motion-blur input bake).
  bool dof_pass = false;                     // Require the matching native DoF call when scaling.
  Surface::Role role = Surface::Role::DATA;  // Purpose assigned to intermediate writes.
};

// Native bindings saved for one replayed draw. End restores only the groups
// changed by Begin, including empty slots and constant-buffer subranges.
struct DrawBindings {
  std::shared_ptr<Output> output;
  std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, PIXEL_INPUT_COUNT> srvs;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, VERTEX_INPUT_COUNT> vertex_srvs;
  uint32_t rtv_count = 0u;
  bool targets_changed = false;
  bool inputs_changed = false;
  bool vertex_inputs_changed = false;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors;
  UINT viewport_count = 0u;
  UINT scissor_count = 0u;
  bool rectangles_changed = false;
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, CONSTANT_BINDINGS.size()> constants;
  // D3D11.1 expresses these ranges in four-float constants, not bytes.
  std::array<UINT, CONSTANT_BINDINGS.size()> first_constants = {};
  std::array<UINT, CONSTANT_BINDINGS.size()> constant_counts = {};
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;  // Set when the DoF sprite port replaced it.
  Microsoft::WRL::ComPtr<ID3D11Buffer> vertex_constants;
  UINT vertex_first_constant = 0u;
  UINT vertex_constant_count = 0u;
  uint32_t changed_constants = 0u;
};

// Per-context state follows native bindings and reuses temporary GPU buffers.
// It describes command recording; it does not establish GPU execution order.
struct __declspec(uuid("9b2bb264-b9a8-4c77-b7e3-d72a281b1460")) DrawState {
  bool draw_2d = false;
  bool ui_draw = false;
  // A target marker routes as interface but is a mesh drawn on the scene.
  bool target_marker = false;
  bool flare_sprite = false;
  // Tie the DoF chain to one native call, even if several calls share a frame.
  uint64_t dof_token = 0u;
  uint64_t dof_frame = 0u;
  bool dof_active = false;
  DrawBindings bindings;
  // Copies preserve unrelated native fields while selected size fields change.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, CONSTANT_BINDINGS.size()> output_constants;
  std::array<UINT, CONSTANT_BINDINGS.size()> output_constant_bytes = {};
  // The compute shaders preserve the native prefix and adjust its size fields.
  // One contiguous copy installs that prefix in the draw's constant buffer.
  Microsoft::WRL::ComPtr<ID3D11Buffer> system_scratch;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> system_scratch_uav;
};

// Private-data keys attach classifications to shader objects. Their numbers are
// unique identifiers, not shader hashes, register numbers, or tuning values.
inline constexpr GUID DRAW_2D_SHADER_GUID = {
    .Data1 = 0xEF97CA65u,
    .Data2 = 0x4F71u,
    .Data3 = 0x49B5u,
    .Data4 = {0x9Cu, 0x95u, 0xBCu, 0xE6u, 0x3Fu, 0x31u, 0x44u, 0x6Du},
};

inline constexpr GUID PIXEL_CONSTANTS_GUID = {
    .Data1 = 0x64241BC9u,
    .Data2 = 0xC51Au,
    .Data3 = 0x4A33u,
    .Data4 = {0x84u, 0x7Du, 0x52u, 0xBFu, 0xC7u, 0x09u, 0xF2u, 0x1Au},
};

// Classify once when a shader is created. Reflection identifies what it reads;
// the main source filename distinguishes UI/color draws from packed-data work.
inline void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout /*layout*/,
                           uint32_t count, const reshade::api::pipeline_subobject* objects, reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d11 || pipeline.handle == 0u || count != 1u
      || objects[0].data == nullptr) return;
  if (objects[0].type != reshade::api::pipeline_subobject_type::vertex_shader
      && objects[0].type != reshade::api::pipeline_subobject_type::pixel_shader) return;
  const auto& shader = *static_cast<const reshade::api::shader_desc*>(objects[0].data);
  if (shader.code == nullptr) return;
  const std::span<const uint8_t> code(static_cast<const uint8_t*>(shader.code), shader.code_size);
  // Byte lengths defined by the compiled DXBC format: container/chunk headers,
  // resource bindings (RDEF), and source-file debug tables (SDBG). These are
  // file-layout constants; bounds checks must precede every table read.
  static constexpr size_t CONTAINER_HEADER_BYTES = 32u;
  static constexpr size_t CHUNK_HEADER_BYTES = 8u;
  static constexpr size_t RESOURCE_BINDING_BYTES = 32u;
  static constexpr size_t DEBUG_HEADER_BYTES = 84u;
  static constexpr size_t SOURCE_FILE_BYTES = 16u;
  const auto read_word = [](std::span<const uint8_t> bytes, size_t offset) {
    uint32_t value = 0u;
    if (offset <= bytes.size() && bytes.size() - offset >= sizeof(value)) {
      std::memcpy(&value, bytes.data() + offset, sizeof(value));
    }
    return value;
  };
  const auto find_chunk = [&read_word](std::span<const uint8_t> bytes, std::string_view kind) -> std::span<const uint8_t> {
    if (bytes.size() < CONTAINER_HEADER_BYTES || std::memcmp(bytes.data(), "DXBC", 4u) != 0) return {};
    const size_t container_size = read_word(bytes, 24u);
    if (container_size < CONTAINER_HEADER_BYTES || container_size > bytes.size()) return {};
    bytes = bytes.first(container_size);
    const size_t chunks = read_word(bytes, 28u);
    if (chunks > (bytes.size() - CONTAINER_HEADER_BYTES) / sizeof(uint32_t)) return {};
    for (size_t i = 0u; i < chunks; ++i) {
      const size_t offset = read_word(bytes, CONTAINER_HEADER_BYTES + (i * sizeof(uint32_t)));
      if (offset > bytes.size() - CHUNK_HEADER_BYTES) return {};
      const size_t length = read_word(bytes, offset + 4u);
      if (length > bytes.size() - offset - CHUNK_HEADER_BYTES) return {};
      if (std::memcmp(bytes.data() + offset, kind.data(), 4u) == 0) return bytes.subspan(offset + CHUNK_HEADER_BYTES, length);
    }
    return {};
  };
  if (objects[0].type == reshade::api::pipeline_subobject_type::pixel_shader) {
    const auto definition = find_chunk(code, "RDEF");
    if (definition.size() < 20u || (read_word(definition, 16u) & 0xFFFFu) != 0x0500u) return;
    const size_t bindings = read_word(definition, 8u);
    const size_t offset = read_word(definition, 12u);
    if (offset > definition.size() || bindings > (definition.size() - offset) / RESOURCE_BINDING_BYTES) return;
    uint32_t flags = PIXEL_INPUTS_KNOWN_FLAG;
    for (size_t i = 0u; i < bindings; ++i) {
      const size_t binding = offset + (i * RESOURCE_BINDING_BYTES);
      const uint32_t type = read_word(definition, binding + 4u);
      const uint32_t slot = read_word(definition, binding + 20u);
      if (type == 2u || type == 5u || type == 7u) {
        const uint32_t array_size = read_word(definition, binding + 24u);
        if (slot < PIXEL_INPUT_COUNT) {
          for (uint32_t index = slot; index < slot + std::min(array_size, PIXEL_INPUT_COUNT - slot); ++index) {
            flags |= 1u << (PIXEL_INPUTS_SHIFT + index);
          }
        }
      }
      if (type != 0u) continue;
      for (size_t index = 0u; index < CONSTANT_BINDINGS.size(); ++index) {
        if (slot == CONSTANT_BINDINGS[index].slot) {
          flags |= 1u << index;
        }
      }
    }
    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(code.data(), code.size());
    if (shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_PS
        || shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_ARC_ALPHA_PS
        || shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_SHAPE_MSK_PS
        || shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_FIELD_PS
        || shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_ASY_FIELD_PS) {
      flags |= LENS_FLARE_SHADER_FLAG;
    }
    auto* pixel = reinterpret_cast<ID3D11PixelShader*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
    pixel->SetPrivateData(PIXEL_CONSTANTS_GUID, sizeof(flags), &flags);
    return;
  }
  // Read the main source filename, excluding Draw2D mentions in shared headers.
  const auto debug = find_chunk(code, "SDBG");
  if (debug.size() < DEBUG_HEADER_BYTES || read_word(debug, 0u) != DEBUG_HEADER_BYTES || read_word(debug, 20u) == 0u) return;
  // SDBG table offsets start after its 84-byte header.
  const size_t files = DEBUG_HEADER_BYTES + static_cast<size_t>(read_word(debug, 24u));
  const size_t strings = DEBUG_HEADER_BYTES + static_cast<size_t>(read_word(debug, 80u));
  if (files > debug.size() || static_cast<size_t>(read_word(debug, 20u)) > (debug.size() - files) / SOURCE_FILE_BYTES || strings > debug.size()) return;
  const size_t name_offset = read_word(debug, files);
  const size_t name_size = read_word(debug, files + 4u);
  if (name_offset > debug.size() - strings || name_size > debug.size() - strings - name_offset) return;
  std::string_view name(reinterpret_cast<const char*>(debug.data() + strings + name_offset), name_size);
  if (const size_t slash = name.find_last_of("/\\"); slash != std::string_view::npos) {
    name.remove_prefix(slash + 1u);
  }
  // Target markers (a marked enemy's outline seen through cover) are skinned
  // meshes drawn over the finished image after FXAA, so they route as interface.
  const bool target_marker = name == "tpp3dfw_TargetMaker_vs.hlsl";
  if (!target_marker && (!name.starts_with("Draw2D") || !name.ends_with("_vs.hlsl"))) return;
  // These Draw2D programs prepare packed material data, not scene color or UI.
  // Their native textures can later be reused as scene-color storage.
  if (name == "Draw2D_BlendNormal_vs.hlsl" || name == "Draw2D_BlendNormal_ln_vs.hlsl"
      || name == "Draw2D_EncodeNormal_vs.hlsl" || name == "Draw2D_BlendRoughness_vs.hlsl") return;
  auto* vertex = reinterpret_cast<ID3D11VertexShader*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
  // Plain Draw2D, the Ui variants and Border draw the interface: the UI model's
  // menus, HUD, iDroid, subtitles and binoculars, splash screens and the
  // loading icon. Camera filters (reflex, grenade shock, damage direction) use
  // their own Draw2D_Tpp programs and draw into the scene.
  uint32_t draw_2d = 1u;
  if (target_marker) {
    draw_2d = 3u;
  } else if (name == "Draw2D_vs.hlsl" || name.starts_with("Draw2D_Ui") || name == "Draw2D_Border_vs.hlsl") {
    draw_2d = 2u;
  }
  vertex->SetPrivateData(DRAW_2D_SHADER_GUID, sizeof(draw_2d), &draw_2d);
}

inline void OnBindPipeline(reshade::api::command_list* command_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  auto* draw = command_list->get_private_data<DrawState>();
  if (draw == nullptr) return;
  if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(reshade::api::pipeline_stage::pixel_shader)) != 0u) {
    draw->flare_sprite = false;
    if (pipeline.handle != 0u && stages == reshade::api::pipeline_stage::pixel_shader) {
      auto* pixel = reinterpret_cast<ID3D11PixelShader*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
      uint32_t flags = 0u;
      UINT bytes = sizeof(flags);
      if (SUCCEEDED(pixel->GetPrivateData(PIXEL_CONSTANTS_GUID, &bytes, &flags))) {
        draw->flare_sprite = (flags & LENS_FLARE_SHADER_FLAG) != 0u;
      }
    }
  }
  if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(reshade::api::pipeline_stage::vertex_shader)) == 0u) return;
  draw->draw_2d = false;
  draw->ui_draw = false;
  draw->target_marker = false;
  if (pipeline.handle == 0u || stages != reshade::api::pipeline_stage::vertex_shader) return;
  auto* vertex = reinterpret_cast<ID3D11VertexShader*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
  uint32_t kind = 0u;
  UINT size = sizeof(kind);
  if (SUCCEEDED(vertex->GetPrivateData(DRAW_2D_SHADER_GUID, &size, &kind))) {
    draw->draw_2d = kind >= 1u && kind <= 3u;
    draw->ui_draw = kind == 2u || kind == 3u;
    draw->target_marker = kind == 3u;
  }
}

// UI is what the 2D renderer draws with a UI program after the tone map. The
// screen fade uses plain Draw2D but covers the scene, so it is scene too.
inline bool IsInterfaceDraw(const DrawState& draw) {
  return draw.ui_draw && !draw.target_marker && engine::draw_2d::Current() == engine::draw_2d::Source::OBJECT;
}

inline void OnResetCommandList(reshade::api::command_list* command_list) {
  // ReShade also emits this after failed FinishCommandList calls. Only the
  // successful completion callback may release an unfinished output route.
  if (auto* draw = command_list->get_private_data<DrawState>(); draw != nullptr) {
    draw->draw_2d = false;
    draw->ui_draw = false;
    draw->target_marker = false;
    draw->flare_sprite = false;
    draw->dof_active = false;
  }
}

inline void OnInitCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->create_private_data<DrawState>();
    command_list->create_private_data<Recording>();
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->destroy_private_data<DrawState>();
    command_list->destroy_private_data<Recording>();
  }
}

// The binding event carries a draw's native color and depth views together,
// including a depth view a fullscreen composition draw does not use.
inline void OnBindTargets(reshade::api::command_list* command_list, uint32_t count,
                          const reshade::api::resource_view* targets, reshade::api::resource_view depth) {
  if (count == 0u || targets == nullptr || targets[0].handle == 0u || depth.handle == 0u
      || command_list->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  auto* view = reinterpret_cast<ID3D11RenderTargetView*>(targets[0].handle);  // NOLINT(performance-no-int-to-ptr)
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  view->GetResource(&resource);
  if (FAILED(resource.As(&texture))) return;
  D3D11_TEXTURE2D_DESC description;
  texture->GetDesc(&description);
  const auto render = resolution::ReadActual();
  // Render-sized color images that can hold the scene: the engine's float
  // scene images, the float copy DoF and motion blur make, and 8-bit temporaries.
  if (description.Width != render.width || description.Height != render.height
      || (description.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS && description.Format != DXGI_FORMAT_B8G8R8A8_UNORM
          && engine::render_targets::ReadSceneRole(resource.Get()) == 0u)) return;
  auto* native_depth = reinterpret_cast<ID3D11DepthStencilView*>(depth.handle);  // NOLINT(performance-no-int-to-ptr)
  resource->SetPrivateDataInterface(SCENE_DEPTH_GUID, native_depth);
}

// Loading screens and UI recorded on other workers get output storage for their
// scene here. Their clears and draws can run before reconstruction is scheduled
// for that scene, or with none at all. Callers still check the bound scene and
// depth resources before redirecting them.
inline Recording GetUiRoute(reshade::api::command_list* command_list) {
  Recording route;
  if (GetActive(command_list, &route, true) != nullptr) return route;
  const auto* device = command_list->get_device();
  const auto owner = engine::views::GetScope().owner;
  // A utility view can draw into the same pooled texture as the main scene.
  // Its clears and Draw2D work must keep the utility view's pixel grid.
  if (owner.scene != 0u && (!owner.main_view || !owner.active_member || !owner.presentation_matches)) return {};
  const auto plan = resolution::Read();
  if (!plan.IsScaled() || resolution::failed.load(std::memory_order_acquire)) return {};
  std::shared_ptr<Output> cached;
  {
    const std::shared_lock lock(state.mutex);
    cached = state.cached;
  }
  if (cached == nullptr || cached->device != device
      || cached->render_width != plan.render.width || cached->render_height != plan.render.height
      || cached->target.width != plan.output.width || cached->target.height != plan.output.height) return {};
  if (!owner.presentation_matches || (owner.scene == 0u && owner.presentation_scene == 0u)) return {};
  auto inputs = cached->allocation_inputs;
  inputs.frame_token = reconstruction::state::CurrentFrameToken();
  // cached keeps these inputs' views alive until the new output holds them.
  // The game's UI clears and draws initialize the acquired storage.
  try {
    AcquireOutput(inputs);
  } catch (const std::exception& error) {
    logging::Warn(error.what());
    resolution::Fail("UI output allocation failed");
    return {};
  }
  GetActive(command_list, &route, true);
  return route;
}

inline bool Begin(reshade::api::command_list* command_list, const Pass* pass = nullptr, const Recording* resolved_route = nullptr) {
  // Resolve ownership before changing any bindings. An unfinished older scene
  // must keep its own route even if another worker has published the next one.
  Recording route;
  std::shared_ptr<Output> output;
  if (resolved_route != nullptr && resolved_route->output != nullptr) {
    route = *resolved_route;
    output = route.output;
  } else {
    output = GetActive(command_list, &route);
  }
  auto* draw = command_list->get_private_data<DrawState>();
  if (draw == nullptr || draw->bindings.output != nullptr) return false;
  if (output == nullptr && pass != nullptr && (pass->display_output || (pass->shader_hash == 0u && draw->ui_draw))) {
    route = GetUiRoute(command_list);
    output = route.output;
  }
  if (output == nullptr) {
    // Otherwise a late pass (tonemap, FXAA, display) that misses its route
    // looks like a normal native draw. Warn only when it reads the cached scene,
    // at most once every 600 recording intervals.
    if (pass != nullptr && (pass->observation_bit & (8u | 16u | 32u)) != 0u) {
      const auto plan = resolution::Read();
      std::shared_ptr<Output> cached;
      uint64_t published_frame = 0u;
      if (plan.IsScaled()) {
        const std::shared_lock lock(state.mutex);
        cached = state.cached;
        published_frame = state.frame;
      }
      if (cached != nullptr && cached->device == command_list->get_device()
          && cached->render_width == plan.render.width && cached->render_height == plan.render.height
          && cached->target.width == plan.output.width && cached->target.height == plan.output.height) {
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        context->PSGetShaderResources(0u, 1u, &input);
        if (input != nullptr) {
          input->GetResource(&resource);
        }
        if (cached->IsSceneTarget(resource.Get())) {
          const uint64_t frame = reconstruction::state::CurrentFrameToken();
          static std::atomic<uint64_t> last_reported = std::numeric_limits<uint64_t>::max();
          auto previous = last_reported.load(std::memory_order_relaxed);
          if ((previous == std::numeric_limits<uint64_t>::max() || frame - previous >= 600u)
              && last_reported.compare_exchange_strong(previous, frame, std::memory_order_relaxed)) {
            logging::Warn("scaled post-processing route unavailable during recording; pass=", pass->name,
                          " shader=", logging::Hex{pass->shader_hash}, " recording_interval=", frame,
                          " published_interval=", published_frame, " deferred=", context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED);
          }
        }
      }
    }
    return false;
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const bool scene_only = pass != nullptr && pass->shader_hash == 0u;
  if (scene_only) {
    // Draw2D also initializes fixed-size captures in pooled scene textures.
    // Resource identity alone cannot qualify those color and stencil writes
    // for the main view. UI clipping uses scissors, not a smaller viewport.
    std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
    UINT viewport_count = static_cast<UINT>(viewports.size());
    context->RSGetViewports(&viewport_count, viewports.data());
    if (viewport_count != 1u) return false;
    const auto& viewport = viewports[0];
    // Some UI already uses output coordinates and must not be enlarged twice.
    const bool main_view = (viewport.Width == static_cast<float>(output->render_width) && viewport.Height == static_cast<float>(output->render_height))
                           || (viewport.Width == static_cast<float>(output->target.width) && viewport.Height == static_cast<float>(output->target.height));
    if (viewport.TopLeftX != 0.f || viewport.TopLeftY != 0.f || !main_view) return false;
  }
  auto* saved = &draw->bindings;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
  // Read the metadata of the pixel shader actually bound, after any RenoDX
  // replacement. Without metadata, every constant buffer and texture slot is
  // treated as read; with it, slots the shader never reads are not remapped.
  uint32_t constant_mask = CONSTANT_BINDINGS_MASK;
  bool constant_reads_known = false;
  uint32_t pixel_inputs = PIXEL_INPUT_MASK;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel;
  context->PSGetShader(&pixel, nullptr, nullptr);
  if (pixel == nullptr) {
    constant_mask = 0u;
    pixel_inputs = 0u;
  } else {
    uint32_t flags = 0u;
    UINT bytes = sizeof(flags);
    if (SUCCEEDED(pixel->GetPrivateData(PIXEL_CONSTANTS_GUID, &bytes, &flags)) && bytes == sizeof(flags)) {
      constant_mask = flags & CONSTANT_BINDINGS_MASK;
      constant_reads_known = true;
      if ((flags & PIXEL_INPUTS_KNOWN_FLAG) != 0u) {
        pixel_inputs = flags >> PIXEL_INPUTS_SHIFT;
      }
    }
  }
  std::array<ID3D11ShaderResourceView*, PIXEL_INPUT_COUNT> inputs = {};
  std::array<ID3D11ShaderResourceView*, VERTEX_INPUT_COUNT> vertex_inputs = {};
  context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), &saved->dsv);
  context->PSGetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  for (size_t index = 0u; index < targets.size(); ++index) {
    saved->rtvs[index].Attach(targets[index]);
  }
  for (size_t index = 0u; index < inputs.size(); ++index) {
    saved->srvs[index].Attach(inputs[index]);
  }
  bool qualified_flare = true;
  if (pass != nullptr && output->IsScaled()) {
    const bool depth_tested_flare = pass->shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_PS
                                    || pass->shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_ARC_ALPHA_PS
                                    || pass->shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_SHAPE_MSK_PS;
    const bool shrink_layer_draw = pass->shader_hash == engine::shaders::PRIMITIVE_TPP_DROPLETS_PS
                                   || pass->shader_hash == engine::shaders::PRIMITIVE_TPP_RESIDUAL_WATER_PS
                                   || pass->shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_FIELD_PS
                                   || pass->shader_hash == engine::shaders::DRAW2D_TPP_LENS_FLARE_ASY_FIELD_PS;
    if (depth_tested_flare) {
      Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
      if (inputs[1] != nullptr) {
        inputs[1]->GetResource(&depth_resource);
      }
      qualified_flare = depth_resource != nullptr && depth_resource == output->geometry_depth && targets[0] != nullptr;
      if (qualified_flare) {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        targets[0]->GetResource(&resource);
        if (!output->IsSceneTarget(resource.Get())) {
          D3D11_TEXTURE2D_DESC description = {};
          if (SUCCEEDED(resource.As(&texture))) {
            texture->GetDesc(&description);
          }
          qualified_flare = description.Width == (output->render_width >> 1u) && description.Height == (output->render_height >> 1u);
          if (!qualified_flare) {
            resolution::Fail("unsupported depth-tested lens-flare target");
          }
        }
      }
    } else if (shrink_layer_draw) {
      qualified_flare = targets[0] != nullptr;
      if (qualified_flare) {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        targets[0]->GetResource(&resource);
        if (!output->IsSceneTarget(resource.Get())
            && engine::render_targets::ReadSceneRole(resource.Get()) != engine::render_targets::SHRINK_HALF_COLOR) {
          D3D11_TEXTURE2D_DESC description = {};
          if (SUCCEEDED(resource.As(&texture))) {
            texture->GetDesc(&description);
          }
          qualified_flare = description.Width == (output->render_width >> 1u) && description.Height == (output->render_height >> 1u);
        }
      }
    }
  }
  // The exposure meter measures the render-size scene, and its later draws are
  // not routed. The copy that feeds it stays native too, whatever it reads.
  bool feeds_exposure_meter = false;
  if (pass != nullptr && pass->shader_hash == engine::shaders::COPY_RENDER_BUFFER_PS && targets[0] != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    targets[0]->GetResource(&resource);
    feeds_exposure_meter = engine::render_targets::ReadSceneRole(resource.Get()) == engine::render_targets::EXPOSURE_SOURCE;
  }
  if (!qualified_flare || feeds_exposure_meter) {
    *saved = {};
    return false;
  }
  // A draw can read one native view from several slots or shader stages.
  // Resolve it once and retain the replacement until the bindings are set.
  // This cache lasts only for this draw; the next draw rechecks its producer.
  struct InputMapping {
    ID3D11ShaderResourceView* original;  // Retained by saved PS/VS bindings.
    MappedInput mapped;
  };
  std::array<InputMapping, PIXEL_INPUT_COUNT + VERTEX_INPUT_COUNT> input_mappings;
  size_t input_mapping_count = 0u;
  const auto map_input = [&](ID3D11ShaderResourceView* view) -> const MappedInput& {
    for (const auto& mapping : std::span(input_mappings).first(input_mapping_count)) {
      if (mapping.original == view) return mapping.mapped;
    }
    auto& mapping = input_mappings[input_mapping_count++];
    mapping = {.original = view, .mapped = output->MapInput(view, scene_only, route.frame, route.producer.get())};
    return mapping.mapped;
  };
  // Follow the purpose of t0 through reductions and copies. Equal-sized native
  // textures can hold scene color, bloom, or unrelated data at different times.
  auto input_role = Surface::Role::DATA;
  if ((pixel_inputs & 1u) != 0u && inputs[0] != nullptr) {
    input_role = map_input(inputs[0]).role;
  }
  if (pass != nullptr && pass->role == Surface::Role::BLOOM && input_role != Surface::Role::SCENE_COLOR && input_role != Surface::Role::BLOOM && input_role != Surface::Role::BLOOM_FIXED_GRID) {
    *saved = {};
    return false;
  }
  // One reduction writes only the fixed bloom rectangle. Keep that rectangle's
  // viewport and carry its sampling rules through flare generation and the copy.
  bool fixed_bloom_reduction = false;
  if (pass != nullptr && pass->shader_hash == engine::shaders::COPY_REDUCTION_X4_PS && input_role == Surface::Role::BLOOM && targets[0] != nullptr) {
    D3D11_VIEWPORT viewport = {};
    UINT count = 1u;
    context->RSGetViewports(&count, &viewport);
    if (count == 1u && viewport.TopLeftX == 0.f && viewport.TopLeftY == 0.f
        && viewport.Width == static_cast<float>(BLOOM_GRID_WIDTH) && viewport.Height == static_cast<float>(BLOOM_GRID_HEIGHT)) {
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      targets[0]->GetResource(&resource);
      D3D11_TEXTURE2D_DESC description = {};
      if (SUCCEEDED(resource.As(&texture))) {
        texture->GetDesc(&description);
      }
      fixed_bloom_reduction = description.Width == (output->render_width >> 2u) && description.Height == (output->render_height >> 2u);
    }
  }
  const bool patch_fixed_bloom = pass != nullptr
                                 && (fixed_bloom_reduction || (input_role == Surface::Role::BLOOM_FIXED_GRID && (pass->shader_hash == engine::shaders::SSLENS_FLARE_PASS1_PS || pass->shader_hash == engine::shaders::SSLENS_FLARE_PASS2_PS || pass->shader_hash == engine::shaders::COPY_RENDER_BUFFER_PS)));
  if (pass != nullptr && pass->shader_hash == engine::shaders::DOF_SCATTER_SPRITE_PS && output->IsScaled()) {
    // Native DoF sprites fetch their prepared color and mask in the VS.
    // Their output-sized grid must sample the output-sized textures the bake wrote.
    context->VSGetShaderResources(0u, static_cast<UINT>(vertex_inputs.size()), vertex_inputs.data());
    for (size_t index = 0u; index < vertex_inputs.size(); ++index) {
      saved->vertex_srvs[index].Attach(vertex_inputs[index]);
      if (vertex_inputs[index] == nullptr) continue;
      const auto& mapped = map_input(vertex_inputs[index]);
      if (mapped.view != nullptr) {
        vertex_inputs[index] = mapped.view.Get();
        saved->vertex_inputs_changed = true;
      }
    }
  }
  bool ui_view = false;
  if (scene_only && output->IsScaled() && saved->dsv != nullptr && output->native_depth != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    saved->dsv->GetResource(&resource);
    ui_view = resource == output->native_depth;
  }
  for (size_t index = 0u; index < inputs.size(); ++index) {
    if ((pixel_inputs & (1u << index)) == 0u) continue;
    auto& input = inputs[index];
    if (input == nullptr) continue;
    const auto& mapped = map_input(input);
    if (mapped.view != nullptr) {
      input = mapped.view.Get();
      saved->inputs_changed = true;
    }
  }
  // ColorDownsample reads the native TEMPORARY_OUTPUT replica in Stage 12
  // (before Tonemap's CopyResource). Redirect it to the reconstructed, exposed
  // scene output while keeping its fixed 256x144 destination untouched.
  const bool color_downsample = pass != nullptr && pass->shader_hash == engine::shaders::COLOR_DOWNSAMPLE_PS;
  if (color_downsample && inputs[0] != nullptr && inputs[0] == saved->srvs[0].Get()) {
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    inputs[0]->GetResource(&resource);
    if (engine::render_targets::ReadSceneRole(resource.Get()) == engine::render_targets::SCENE_IMAGE) {
      inputs[0] = output->srv.Get();
      saved->inputs_changed = true;
    }
  }
  // These passes must read a redirected t0. Other slots can still hold scene or
  // depth views from an earlier draw, and CopyRenderBuffer reads only t0, so
  // those slots must not qualify an unrelated copy's destination.
  if (pass != nullptr && pass->require_scene_input && inputs[0] == saved->srvs[0].Get()) {
    *saved = {};
    return false;
  }
  const bool resize_targets = pass != nullptr && pass->resize_targets;
  const bool display_output = pass != nullptr && pass->display_output;
  auto target_role = (pass != nullptr ? pass->role : Surface::Role::DATA);
  if (target_role == Surface::Role::BLOOM && (fixed_bloom_reduction || input_role == Surface::Role::BLOOM_FIXED_GRID)) {
    target_role = Surface::Role::BLOOM_FIXED_GRID;
  }
  if (pass != nullptr && pass->require_scene_input && pass->role != Surface::Role::BLOOM) {
    target_role = input_role;
    if (pass->shader_hash == engine::shaders::COPY_RENDER_BUFFER_PS && input_role == Surface::Role::BLOOM_FIXED_GRID) {
      // This copy expands the fixed working region into the final bloom image.
      target_role = Surface::Role::BLOOM;
    }
  }
  // Creating a target does not make its pixels valid. Delay clears and role
  // updates until the entire draw passes validation.
  std::array<MappedTarget, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> mapped_targets;
  std::array<std::optional<ClearColor>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> pending_clears;
  const bool create_targets = (resize_targets || ui_view) && !display_output;
  // Qualify each destination separately. The first color write may also need
  // the native clear observed before its enlarged counterpart was allocated.
  for (size_t i = 0u; i < targets.size(); ++i) {
    if (targets[i] == nullptr) continue;
    saved->rtv_count = static_cast<uint32_t>(i) + 1u;
    auto& mapped = mapped_targets[i];
    mapped = output->MapTarget(targets[i], create_targets, scene_only, route.frame, route.producer.get());
    const auto& target_resource = mapped.original;
    const bool first_color_write = output->IsScaled() && target_role != Surface::Role::DATA
                                   && !output->IsSceneTarget(target_resource.Get())
                                   && (!mapped.has_previous_write || mapped.previous_role != target_role);
    if (mapped.view != nullptr) {
      if (first_color_write) {
        // Cropped bloom and blended flare layers need their native initial
        // color and alpha, including clears recorded before this texture existed.
        bool already_cleared = false;
        {
          const std::shared_lock lock(output->surface_mutex);
          already_cleared = route.producer != nullptr
                            && std::ranges::find(route.producer->cleared_surfaces, target_resource.Get()) != route.producer->cleared_surfaces.end();
        }
        if (!already_cleared) {
          pending_clears[i] = GetRecordedClear(target_resource.Get(), route.owner.scene, route.owner.generation);
        }
        if (!already_cleared && !pending_clears[i].has_value() && pass != nullptr && pass->role == Surface::Role::FLARE_LAYER) {
          // A blended layer must not start with undefined color or alpha.
          std::ostringstream reason;
          reason << "native shrink/flare layer clear was not observed; pass=" << pass->name
                 << " scene=" << route.owner.scene
                 << " generation=" << route.owner.generation << " target=" << target_resource.Get()
                 << " deferred=" << (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED);
          resolution::Fail(reason.str().c_str());
          *saved = {};
          return false;
        }
      }
      targets[i] = mapped.view.Get();
      saved->targets_changed = true;
    } else if (output->IsScaled() && resize_targets && (!pass->require_scene_input || pass->role == Surface::Role::BLOOM)) {
      // Qualified DoF and motion-blur passes require matching output targets.
      // Generic copies and 2D draws may legitimately keep fixed-size targets.
      if (!resolution::failed.load(std::memory_order_acquire)) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        D3D11_TEXTURE2D_DESC description = {};
        if (SUCCEEDED(target_resource.As(&texture))) {
          texture->GetDesc(&description);
        }
        logging::Warn("required post-processing target unavailable pass=", pass->name, " shader=", logging::Hex{pass->shader_hash},
                      " slot=", i, " resource=", description.Width, "x", description.Height,
                      " format=", static_cast<uint32_t>(description.Format), " render=", output->render_width, "x", output->render_height,
                      " output=", output->target.width, "x", output->target.height);
      }
      resolution::Fail("required post-processing target unavailable");
      *saved = {};
      return false;
    }
  }
  const bool depth_only = ui_view && saved->rtv_count == 0u;
  if (!saved->targets_changed && !saved->inputs_changed && !saved->vertex_inputs_changed && !depth_only) {
    *saved = {};
    return false;
  }
  saved->output = std::move(output);
  saved->targets_changed = saved->targets_changed || depth_only;
  auto depth = saved->dsv;
  if (saved->targets_changed && depth != nullptr && saved->output->IsScaled()) {
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> tests;
    context->OMGetDepthStencilState(&tests, nullptr);
    // A null state uses D3D11's default depth test and writes.
    D3D11_DEPTH_STENCIL_DESC test_description = {.DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, .DepthFunc = D3D11_COMPARISON_LESS};
    if (tests != nullptr) {
      tests->GetDesc(&test_description);
    }
    const bool depth_unused = (test_description.DepthEnable == FALSE
                               || (test_description.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ZERO && test_description.DepthFunc == D3D11_COMPARISON_ALWAYS))
                              && test_description.StencilEnable == FALSE;
    if (depth_unused) {
      // An unused native depth target must not force a resize or accompany
      // the enlarged color target. End restores the original binding.
      depth.Reset();
    } else {
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      depth->GetResource(&resource);
      D3D11_TEXTURE2D_DESC extent = {};
      if (SUCCEEDED(resource.As(&texture))) {
        texture->GetDesc(&extent);
      }
      auto& routed_output = *saved->output;
      // Primitive_TppDroplets_vs and Primitive_TppResidualWater_vs write
      // constant z = 1.0 against the clear-only half-res SHRINK_HALF_DEPTH
      // buffer; unbind it cleanly.
      if (pass != nullptr
          && (pass->shader_hash == engine::shaders::PRIMITIVE_TPP_DROPLETS_PS
              || pass->shader_hash == engine::shaders::PRIMITIVE_TPP_RESIDUAL_WATER_PS)
          && test_description.StencilEnable == FALSE
          && extent.Width == (routed_output.render_width >> 1u)
          && extent.Height == (routed_output.render_height >> 1u)) {
        depth.Reset();
      } else if (extent.Width != routed_output.target.width || extent.Height != routed_output.target.height) {
        if (resource != routed_output.native_depth || routed_output.output_depth == nullptr) {
          if (!resolution::failed.load(std::memory_order_acquire)) {
            logging::Warn("unqualified active depth/stencil pass=", (pass != nullptr ? pass->name : "scene"),
                          " shader=", logging::Hex{pass != nullptr ? pass->shader_hash : 0u},
                          " depth=", extent.Width, "x", extent.Height, " format=", static_cast<uint32_t>(extent.Format),
                          " depth_test=", test_description.DepthEnable, " stencil_test=", test_description.StencilEnable);
          }
          resolution::Fail("unqualified depth/stencil bound to output-sized rendering");
          *saved = {};
          return false;
        }
        D3D11_DEPTH_STENCIL_VIEW_DESC description;
        depth->GetDesc(&description);
        if (description.Flags >= routed_output.output_depth_views.size()) {
          resolution::Fail("unsupported output depth/stencil view flags");
          *saved = {};
          return false;
        }
        {
          const std::unique_lock lock(routed_output.surface_mutex);
          auto& mapped = routed_output.output_depth_views[description.Flags];
          if (mapped == nullptr) {
            auto* native_device = reinterpret_cast<ID3D11Device*>(command_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
            if (FAILED(native_device->CreateDepthStencilView(routed_output.output_depth.Get(), &description, &mapped))) {
              resolution::Fail("output depth/stencil view creation failed");
            }
          }
          depth = mapped;
        }
        if (depth == nullptr) {
          *saved = {};
          return false;
        }
      }
    }
  }
  // Raster rectangles and shader dimensions must agree about the enlarged
  // target. Some native DoF helpers already use output dimensions; preserve
  // those views while updating the dimensions of the textures they sample.
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
  if (saved->output->IsScaled() && (saved->targets_changed || display_output)) {
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
      resolution::Fail("D3D11.1 post-processing context unavailable");
      *saved = {};
      return false;
    }
    saved->viewport_count = static_cast<UINT>(saved->viewports.size());
    saved->scissor_count = static_cast<UINT>(saved->scissors.size());
    context->RSGetViewports(&saved->viewport_count, saved->viewports.data());
    context->RSGetScissorRects(&saved->scissor_count, saved->scissors.data());
    if (saved->viewport_count != 1u) {
      resolution::Fail("unsupported output viewport layout");
      *saved = {};
      return false;
    }
    auto viewports = saved->viewports;
    auto scissors = saved->scissors;
    auto patch = saved->output->size_patches[0];
    resolution::Size native_size;
    resolution::Size output_size;
    const auto& native_target = mapped_targets[0].original;
    if (saved->rtv_count != 0u && saved->rtvs[0] == nullptr) {
      resolution::Fail("unsupported output target layout");
      *saved = {};
      return false;
    }
    if (native_target != nullptr && targets[0] != nullptr) {
      const auto& surface = mapped_targets[0].surface;
      if (surface != nullptr) {
        patch = surface->size_patch;
      }
      if (mapped_targets[0].view != nullptr && surface != nullptr) {
        // The accepted mapping already owns these immutable dimensions and
        // constants. Its write role is still committed at the end of Begin.
        native_size = surface->native_size;
        output_size = surface->output_size;
      } else {
        // Scene and display targets can follow separate allocation paths.
        // Read their actual extents, including native-size and utility targets.
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        D3D11_TEXTURE2D_DESC description = {};
        if (SUCCEEDED(native_target.As(&texture))) {
          texture->GetDesc(&description);
          native_size = {.width = description.Width, .height = description.Height};
        }
        targets[0]->GetResource(&resource);
        texture.Reset();
        if (SUCCEEDED(resource.As(&texture))) {
          texture->GetDesc(&description);
          output_size = {.width = description.Width, .height = description.Height};
        }
      }
    }
    float scale_x = 1.f;
    float scale_y = 1.f;
    if (depth_only && saved->rtv_count == 0u) {
      if (viewports[0].Width == static_cast<float>(saved->output->render_width)
          && viewports[0].Height == static_cast<float>(saved->output->render_height)) {
        scale_x = static_cast<float>(saved->output->target.width) / static_cast<float>(saved->output->render_width);
        scale_y = static_cast<float>(saved->output->target.height) / static_cast<float>(saved->output->render_height);
      }
      output_size = {.width = saved->output->target.width, .height = saved->output->target.height};
    }
    const bool native_output_view = pass != nullptr && resolution::active_dof.Matches(route.owner)
                                    && !saved->output->IsSceneTarget(native_target.Get());
    if (!native_output_view && !fixed_bloom_reduction && native_size.width != 0u && native_size.height != 0u && saved->viewport_count != 0u
        && viewports[0].Width <= static_cast<float>(native_size.width)
        && viewports[0].Height <= static_cast<float>(native_size.height)) {
      scale_x = static_cast<float>(output_size.width) / static_cast<float>(native_size.width);
      scale_y = static_cast<float>(output_size.height) / static_cast<float>(native_size.height);
    }
    for (UINT i = 0u; i < saved->viewport_count; ++i) {
      viewports[i].TopLeftX *= scale_x;
      viewports[i].TopLeftY *= scale_y;
      viewports[i].Width *= scale_x;
      viewports[i].Height *= scale_y;
    }
    for (UINT i = 0u; i < saved->scissor_count; ++i) {
      scissors[i].left = static_cast<LONG>(std::floor(static_cast<float>(scissors[i].left) * scale_x));
      scissors[i].top = static_cast<LONG>(std::floor(static_cast<float>(scissors[i].top) * scale_y));
      scissors[i].right = static_cast<LONG>(std::ceil(static_cast<float>(scissors[i].right) * scale_x));
      scissors[i].bottom = static_cast<LONG>(std::ceil(static_cast<float>(scissors[i].bottom) * scale_y));
    }
    if (display_output && output_size.width != 0u && output_size.height != 0u) {
      // The game's last pass (DgDx11::EndRender) fits its image into the back
      // buffer, centered and with the aspect ratio kept; in exclusive full
      // screen it centers the image unscaled, which is the same rectangle
      // there. The engine sizes the rectangle from its render size, which is
      // below the reconstructed image's size here, so the same fit is made for
      // that image. output_size is this pass's target, the back buffer.
      const auto& image = saved->output->target;
      auto fitted = output_size;
      if (static_cast<uint64_t>(image.width) * output_size.height <= static_cast<uint64_t>(output_size.width) * image.height) {
        fitted.width = static_cast<uint32_t>(static_cast<uint64_t>(output_size.height) * image.width / image.height);
      } else {
        fitted.height = static_cast<uint32_t>(static_cast<uint64_t>(output_size.width) * image.height / image.width);
      }
      const auto left = static_cast<LONG>((output_size.width - fitted.width) / 2u);
      const auto top = static_cast<LONG>((output_size.height - fitted.height) / 2u);
      const D3D11_RECT area = {.left = left, .top = top, .right = left + static_cast<LONG>(fitted.width), .bottom = top + static_cast<LONG>(fitted.height)};
      viewports[0].TopLeftX = static_cast<float>(area.left);
      viewports[0].TopLeftY = static_cast<float>(area.top);
      viewports[0].Width = static_cast<float>(fitted.width);
      viewports[0].Height = static_cast<float>(fitted.height);
      if (saved->scissor_count == 1u) {
        scissors[0] = area;
      }
    }
    struct ComputeBindings {
      ID3D11DeviceContext1* context;
      Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
      std::array<ID3D11ClassInstance*, 256> classes = {};
      std::array<Microsoft::WRL::ComPtr<ID3D11ClassInstance>, 256> owned_classes;
      UINT class_count = static_cast<UINT>(classes.size());
      std::array<ID3D11Buffer*, 2> buffers = {};
      std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 2> owned_buffers;
      std::array<UINT, 2> first = {};
      std::array<UINT, 2> counts = {};
      Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> writable;

      explicit ComputeBindings(ID3D11DeviceContext1* context) : context(context) {
        context->CSGetShader(&shader, classes.data(), &class_count);
        for (UINT i = 0u; i < class_count; ++i) {
          owned_classes[i].Attach(classes[i]);
        }
        context->CSGetConstantBuffers1(0u, 2u, buffers.data(), first.data(), counts.data());
        for (size_t i = 0u; i < buffers.size(); ++i) {
          owned_buffers[i].Attach(buffers[i]);
        }
        context->CSGetUnorderedAccessViews(0u, 1u, &writable);
      }
      ComputeBindings(const ComputeBindings&) = delete;
      ComputeBindings& operator=(const ComputeBindings&) = delete;
      ~ComputeBindings() {
        context->CSSetUnorderedAccessViews(0u, 1u, writable.GetAddressOf(), nullptr);
        context->CSSetConstantBuffers1(0u, 2u, buffers.data(), first.data(), counts.data());
        context->CSSetShader(shader.Get(), classes.data(), class_count);
      }
    };
    // Capture only when a patch dispatch is needed, once for this draw.
    std::optional<ComputeBindings> compute_bindings;
    const auto run_constants = [&](ID3D11ComputeShader* shader, ID3D11Buffer* constants, UINT first_constant, UINT constant_count) {
      auto* native_device = reinterpret_cast<ID3D11Device*>(command_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
      if (draw->system_scratch == nullptr || draw->system_scratch_uav == nullptr) {
        // The object prefix is the larger of the two supported native layouts.
        static constexpr UINT SCRATCH_BYTES = CONSTANT_BINDINGS[2].minimum_bytes;
        const D3D11_BUFFER_DESC scratch = {.ByteWidth = SCRATCH_BYTES, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_UNORDERED_ACCESS, .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS};
        const D3D11_UNORDERED_ACCESS_VIEW_DESC scratch_view = {
            .Format = DXGI_FORMAT_R32_TYPELESS,
            .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
            .Buffer = {
                .FirstElement = 0u,
                .NumElements = SCRATCH_BYTES / sizeof(uint32_t),
                .Flags = D3D11_BUFFER_UAV_FLAG_RAW,
            },
        };
        if (FAILED(native_device->CreateBuffer(&scratch, nullptr, draw->system_scratch.ReleaseAndGetAddressOf()))
            || FAILED(native_device->CreateUnorderedAccessView(draw->system_scratch.Get(), &scratch_view, draw->system_scratch_uav.ReleaseAndGetAddressOf()))) {
          resolution::Fail("post-processing constants scratch allocation failed");
          return false;
        }
      }
      if (!compute_bindings.has_value()) {
        compute_bindings.emplace(context1.Get());
        context->CSSetConstantBuffers(1u, 1u, patch.GetAddressOf());
      }
      context->CSSetShader(shader, nullptr, 0u);
      context1->CSSetConstantBuffers1(0u, 1u, &constants, &first_constant, &constant_count);
      context->CSSetUnorderedAccessViews(0u, 1u, draw->system_scratch_uav.GetAddressOf(), nullptr);
      context->Dispatch(1u, 1u, 1u);
      // The following copy reads scratch; it must no longer be bound for writes.
      context->CSSetUnorderedAccessViews(0u, 1u, std::array<ID3D11UnorderedAccessView*, 1>{nullptr}.data(), nullptr);
      return true;
    };
    // Buffer-copy boxes use byte offsets, unlike texture-copy rectangles.
    const auto copy_bytes = [&](ID3D11Buffer* destination, UINT destination_offset,
                                ID3D11Buffer* source, UINT source_offset, UINT bytes) {
      const D3D11_BOX region = {.left = source_offset, .top = 0u, .front = 0u, .right = source_offset + bytes, .bottom = 1u, .back = 1u};
      context1->CopySubresourceRegion1(destination, 0u, destination_offset, 0u, 0u, source, 0u, &region, 0u);
    };
    const bool patch_dof_cutoff = pass != nullptr
                                  && (pass->shader_hash == engine::shaders::DOF_SCATTER_BAKE_FIRST_PS
                                      || pass->shader_hash == engine::shaders::DOF_SCATTER_COMPOSITE_NEAR_PS
                                      || pass->shader_hash == engine::shaders::DOF_SCATTER_COMPOSITE_FAR_PS);
    // Start from the native buffer, including its selected range, then replace
    // only the dimensions/offsets this shader reads. Most fields stay untouched.
    for (size_t i = 0u; i < saved->constants.size(); ++i) {
      if ((constant_mask & (1u << i)) == 0u) continue;
      if (i == 1u && pass != nullptr && pass->keep_scene_size) continue;
      if (i == 2u && (pass == nullptr || (!patch_dof_cutoff && pass->shader_hash != engine::shaders::BLUR_KAWASE_PS && !patch_fixed_bloom))) continue;
      const UINT slot = CONSTANT_BINDINGS[i].slot;
      context1->PSGetConstantBuffers1(slot, 1u, &saved->constants[i], &saved->first_constants[i], &saved->constant_counts[i]);
      if (saved->constants[i] == nullptr) {
        if (!constant_reads_known) continue;
        resolution::Fail("required post-processing constants are not bound");
        *saved = {};
        return false;
      }
      D3D11_BUFFER_DESC description;
      saved->constants[i]->GetDesc(&description);
      const uint64_t offset_bytes = static_cast<uint64_t>(saved->first_constants[i]) * 16u;
      // The buffer and its bound range must both contain the native fields.
      // A large allocation does not make fields outside that range readable.
      if (offset_bytes > description.ByteWidth
          || CONSTANT_BINDINGS[i].minimum_bytes > description.ByteWidth - offset_bytes
          || static_cast<uint64_t>(saved->constant_counts[i]) * 16u < CONSTANT_BINDINGS[i].minimum_bytes) {
        if (!constant_reads_known) continue;
        resolution::Fail("required post-processing constant range is unavailable");
        *saved = {};
        return false;
      }
      const auto offset = static_cast<UINT>(offset_bytes);
      if (draw->output_constants[i] == nullptr || draw->output_constant_bytes[i] != description.ByteWidth) {
        description.Usage = D3D11_USAGE_DEFAULT;
        description.CPUAccessFlags = 0u;
        description.MiscFlags = 0u;
        description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        auto* native_device = reinterpret_cast<ID3D11Device*>(command_list->get_device()->get_native());  // NOLINT(performance-no-int-to-ptr)
        if (FAILED(native_device->CreateBuffer(&description, nullptr, draw->output_constants[i].ReleaseAndGetAddressOf()))) {
          resolution::Fail("post-processing constants allocation failed");
          *saved = {};
          return false;
        }
        draw->output_constant_bytes[i] = description.ByteWidth;
      }
      const bool compute_patch = (i == 0u && !native_output_view)
                                 || (i == 2u && pass != nullptr && pass->shader_hash == engine::shaders::BLUR_KAWASE_PS);
      // A complete native buffer needs only the compute result. Larger buffers
      // can contain other ranges, so preserve those bytes before replacing the
      // selected prefix. Replaying the list reads the native data again.
      if (!compute_patch || offset != 0u || description.ByteWidth != CONSTANT_BINDINGS[i].minimum_bytes) {
        context->CopyResource(draw->output_constants[i].Get(), saved->constants[i].Get());
      }
      if (i == 0u) {
        if (native_output_view) {
          // The native DoF helper already supplied the view size.
          copy_bytes(draw->output_constants[i].Get(), offset + SYSTEM_BUFFER_SIZE_OFFSET, patch.Get(), offsetof(SizePatch, buffer_size), 16u);
        } else {
          if (!run_constants(saved->output->pipelines->system_shader.Get(), saved->constants[i].Get(), saved->first_constants[i], saved->constant_counts[i])) {
            *saved = {};
            return false;
          }
          copy_bytes(draw->output_constants[i].Get(), offset, draw->system_scratch.Get(), 0u, CONSTANT_BINDINGS[i].minimum_bytes);
        }
      } else if (i == 1u) {
        // Scene b2 keeps the viewport dimensions in c22.xy.
        copy_bytes(draw->output_constants[i].Get(), offset + SCENE_VIEWPORT_SIZE_OFFSET, patch.Get(), offsetof(SizePatch, output_size), 8u);
      } else if (pass != nullptr && pass->shader_hash == engine::shaders::BLUR_KAWASE_PS) {
        // Kawase stores four UV offsets in c9 and reciprocal size in c12.xy.
        // Preserve c12.zw and the rest of the native object buffer.
        if (!run_constants(saved->output->pipelines->bloom_shader.Get(), saved->constants[i].Get(), saved->first_constants[i], saved->constant_counts[i])) {
          *saved = {};
          return false;
        }
        copy_bytes(draw->output_constants[i].Get(), offset, draw->system_scratch.Get(), 0u, CONSTANT_BINDINGS[i].minimum_bytes);
      } else if (patch_fixed_bloom) {
        // The native bloom region stays 246x138. Its offsets, flare center,
        // edge fade, and final-copy crop must describe the output-sized buffer.
        switch (pass->shader_hash) {
          case engine::shaders::COPY_REDUCTION_X4_PS: {
            copy_bytes(draw->output_constants[i].Get(), offset + OBJECT_LAST_PARAM_OFFSET, patch.Get(), offsetof(SizePatch, sample_step), 8u);
            break;
          }
          case engine::shaders::SSLENS_FLARE_PASS1_PS: {
            copy_bytes(draw->output_constants[i].Get(), offset + OBJECT_LOCAL_PARAM_OFFSET, patch.Get(), offsetof(SizePatch, flare_center), 12u);
            copy_bytes(draw->output_constants[i].Get(), offset + OBJECT_LOCAL_PARAM_OFFSET + 16u, patch.Get(), offsetof(SizePatch, flare_edge), 8u);
            break;
          }
          case engine::shaders::SSLENS_FLARE_PASS2_PS: {
            copy_bytes(draw->output_constants[i].Get(), offset + OBJECT_LOCAL_PARAM_OFFSET, patch.Get(), offsetof(SizePatch, flare_center), 8u);
            break;
          }
          case engine::shaders::COPY_RENDER_BUFFER_PS: {
            copy_bytes(draw->output_constants[i].Get(), offset + OBJECT_LAST_PARAM_OFFSET, patch.Get(), offsetof(SizePatch, bloom_crop), 16u);
            break;
          }
        }
      } else {
        // The scatter bake and near/far composites' cutoff follows output width.
        copy_bytes(draw->output_constants[i].Get(), offset + OBJECT_LAST_PARAM_OFFSET, patch.Get(), offsetof(SizePatch, dof_cutoff), 4u);
      }
      saved->changed_constants |= 1u << i;
    }
    if (saved->vertex_inputs_changed && native_output_view) {
      // DoF sprite UVs use VS b0's view/buffer ratio too. The native rectangle
      // helper already supplied the output view; only its buffer grid changes.
      context->VSGetShader(&saved->vertex_shader, nullptr, nullptr);
      context1->VSGetConstantBuffers1(DOF_SPRITE_SIZE_SLOT, 1u, &saved->vertex_constants, &saved->vertex_first_constant, &saved->vertex_constant_count);
      context->VSSetShader(saved->output->pipelines->dof_sprite_vertex.Get(), nullptr, 0u);
      context->VSSetConstantBuffers(DOF_SPRITE_SIZE_SLOT, 1u, patch.GetAddressOf());
    }
    saved->rectangles_changed = true;
    if (fixed_bloom_reduction && (saved->output->observed_passes.fetch_or(8192u, std::memory_order_relaxed) & 8192u) == 0u) {
      logging::Info("recorded fixed bloom region=", BLOOM_GRID_WIDTH, "x", BLOOM_GRID_HEIGHT,
                    " buffer=", native_size.width, "x", native_size.height,
                    " -> ", output_size.width, "x", output_size.height);
    }
    context->RSSetViewports(saved->viewport_count, viewports.data());
    context->RSSetScissorRects(saved->scissor_count, scissors.data());
  } else if (saved->output->IsScaled() && color_downsample) {
    // TEMPORARY_QUATER_RGBA32_0 keeps its fixed 256x144 backing size and VS
    // b0[2].xy, while DropletsFilter always samples with viewportScaling=0.125.
    // Scale the write viewport from render >> shift to min(rt, output >> shift)
    // so droplets sample the same screen region as native output resolution.
    saved->viewport_count = static_cast<UINT>(saved->viewports.size());
    saved->scissor_count = static_cast<UINT>(saved->scissors.size());
    context->RSGetViewports(&saved->viewport_count, saved->viewports.data());
    context->RSGetScissorRects(&saved->scissor_count, saved->scissors.data());
    if (saved->viewport_count != 1u || targets[0] == nullptr) {
      resolution::Fail("unsupported color downsample viewport layout");
      *saved = {};
      return false;
    }
    Microsoft::WRL::ComPtr<ID3D11Resource> target_resource;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target_texture;
    D3D11_TEXTURE2D_DESC target_description = {};
    targets[0]->GetResource(&target_resource);
    if (SUCCEEDED(target_resource.As(&target_texture))) {
      target_texture->GetDesc(&target_description);
    }
    if (target_description.Width == 0u || target_description.Height == 0u) {
      resolution::Fail("unsupported color downsample target");
      *saved = {};
      return false;
    }
    const auto rt_width = static_cast<float>(target_description.Width);
    const auto rt_height = static_cast<float>(target_description.Height);
    auto viewports = saved->viewports;
    auto scissors = saved->scissors;
    const auto original_viewport = viewports[0];
    bool matched_shift = false;
    if (original_viewport.TopLeftX == 0.f && original_viewport.TopLeftY == 0.f) {
      for (uint32_t shift = 1u; shift <= 8u; ++shift) {
        const uint32_t render_w = std::max(1u, saved->output->render_width >> shift);
        const uint32_t render_h = std::max(1u, saved->output->render_height >> shift);
        if (original_viewport.Width == static_cast<float>(render_w)
            && original_viewport.Height == static_cast<float>(render_h)) {
          viewports[0].Width = static_cast<float>(std::clamp(std::max(1u, saved->output->target.width >> shift), 1u, target_description.Width));
          viewports[0].Height = static_cast<float>(std::clamp(std::max(1u, saved->output->target.height >> shift), 1u, target_description.Height));
          matched_shift = true;
          break;
        }
      }
    }
    if (!matched_shift) {
      const float scale_x = static_cast<float>(saved->output->target.width) / static_cast<float>(saved->output->render_width);
      const float scale_y = static_cast<float>(saved->output->target.height) / static_cast<float>(saved->output->render_height);
      viewports[0].Width = std::clamp(original_viewport.Width * scale_x, 1.f, rt_width);
      viewports[0].Height = std::clamp(original_viewport.Height * scale_y, 1.f, rt_height);
      viewports[0].TopLeftX = std::clamp(original_viewport.TopLeftX * scale_x, 0.f, rt_width - viewports[0].Width);
      viewports[0].TopLeftY = std::clamp(original_viewport.TopLeftY * scale_y, 0.f, rt_height - viewports[0].Height);
    }
    const float scissor_scale_x = (original_viewport.Width > 0.f ? (viewports[0].Width / original_viewport.Width) : 1.f);
    const float scissor_scale_y = (original_viewport.Height > 0.f ? (viewports[0].Height / original_viewport.Height) : 1.f);
    for (UINT i = 0u; i < saved->scissor_count; ++i) {
      if (original_viewport.TopLeftX == 0.f && original_viewport.TopLeftY == 0.f
          && scissors[i].left == 0 && scissors[i].top == 0
          && scissors[i].right == static_cast<LONG>(original_viewport.Width)
          && scissors[i].bottom == static_cast<LONG>(original_viewport.Height)) {
        scissors[i].right = static_cast<LONG>(viewports[0].Width);
        scissors[i].bottom = static_cast<LONG>(viewports[0].Height);
      } else {
        scissors[i].left = std::clamp(static_cast<LONG>(std::floor(static_cast<float>(scissors[i].left) * scissor_scale_x)), 0L, static_cast<LONG>(target_description.Width));
        scissors[i].top = std::clamp(static_cast<LONG>(std::floor(static_cast<float>(scissors[i].top) * scissor_scale_y)), 0L, static_cast<LONG>(target_description.Height));
        scissors[i].right = std::clamp(static_cast<LONG>(std::ceil(static_cast<float>(scissors[i].right) * scissor_scale_x)), 0L, static_cast<LONG>(target_description.Width));
        scissors[i].bottom = std::clamp(static_cast<LONG>(std::ceil(static_cast<float>(scissors[i].bottom) * scissor_scale_y)), 0L, static_cast<LONG>(target_description.Height));
      }
    }
    saved->rectangles_changed = true;
    context->RSSetViewports(saved->viewport_count, viewports.data());
    context->RSSetScissorRects(saved->scissor_count, scissors.data());
  }
  for (size_t i = 0u; i < mapped_targets.size(); ++i) {
    bool clear_bloom = false;
    if (mapped_targets[i].view != nullptr && mapped_targets[i].surface != nullptr) {
      const std::unique_lock lock(saved->output->surface_mutex);
      clear_bloom = std::exchange(mapped_targets[i].surface->needs_bloom_clear, false);
    }
    if (pending_clears[i].has_value()) {
      context->ClearRenderTargetView(targets[i], pending_clears[i]->color.data());
    } else if (clear_bloom) {
      constexpr std::array<float, 4> black = {};
      context->ClearRenderTargetView(targets[i], black.data());
    }
    if (create_targets && mapped_targets[i].view != nullptr && mapped_targets[i].surface != nullptr) {
      const auto& surface = mapped_targets[i].surface;
      const std::unique_lock lock(saved->output->surface_mutex);
      surface->routed_frame = route.frame;
      surface->role = (scene_only ? Surface::Role::SCENE_COLOR : target_role);
      if (route.producer != nullptr) {
        route.producer->SetSurfaceRole(surface->original.Get(), surface->role);
      }
    }
  }
  if (context1 != nullptr) {
    for (size_t i = 0u; i < saved->constants.size(); ++i) {
      if ((saved->changed_constants & (1u << i)) == 0u) continue;
      context1->PSSetConstantBuffers1(CONSTANT_BINDINGS[i].slot, 1u, draw->output_constants[i].GetAddressOf(), &saved->first_constants[i], &saved->constant_counts[i]);
    }
  }
  // Keep native UAVs and pair redirected color with its qualified depth/stencil.
  if (saved->targets_changed) {
    context->OMSetRenderTargetsAndUnorderedAccessViews(saved->rtv_count, targets.data(), depth.Get(),
                                                       0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
  }
  if (saved->inputs_changed) {
    context->PSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  }
  if (saved->vertex_inputs_changed) {
    context->VSSetShaderResources(0u, static_cast<UINT>(vertex_inputs.size()), vertex_inputs.data());
  }
  if (pass != nullptr && pass->shader_hash == engine::shaders::COPY_RENDER_BUFFER_PS && input_role == Surface::Role::FLARE_LAYER
      && targets[0] == saved->output->rtv.Get()
      && (saved->output->observed_passes.fetch_or(16384u, std::memory_order_relaxed) & 16384u) == 0u) {
    logging::Info("recorded flare layer composite to output scene size=", saved->output->target.width, "x", saved->output->target.height);
  }
  if (saved->output->IsScaled() && input_role == Surface::Role::SCENE_COLOR && pass != nullptr
      && (pass->shader_hash == engine::shaders::COPY_REDUCTION_X4_PS || pass->shader_hash == engine::shaders::DOF_SCATTER_BAKE_FIRST_PS)) {
    // A bloom or DoF pass reading the scene publishes this route as the scene's
    // open sequence, so other workers find it. retired is declared before the
    // lock so the replaced route is released after unlocking; destroying its
    // resources can call back into the addon.
    Recording retired;
    const std::unique_lock lock(state.mutex);
    const auto sequence = std::ranges::find_if(state.sequences, [&](const Recording& candidate) {
      return candidate.owner.scene == route.owner.scene && candidate.owner.generation == route.owner.generation;
    });
    if (sequence == state.sequences.end()) {
      state.sequences.push_back(route);
    } else {
      retired = std::exchange(*sequence, route);
    }
  }
  // A deferred recording keeps its current route and every output it used;
  // a successful FinishCommandList hands those outputs to the finished list.
  if (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
    if (auto* recording = command_list->get_private_data<Recording>(); recording != nullptr) {
      RetainOutput(command_list, recording->output);
      route.retained_outputs = std::move(recording->retained_outputs);
      *recording = std::move(route);
    }
  }
  return true;
}

// Put the original draw state back so routing one effect cannot change the
// next native draw. Unbind redirected reads before restoring original targets.
inline void End(reshade::api::command_list* command_list) {
  auto* draw = command_list->get_private_data<DrawState>();
  if (draw == nullptr || draw->bindings.output == nullptr) return;
  auto* saved = &draw->bindings;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (saved->rectangles_changed) {
    context->RSSetViewports(saved->viewport_count, saved->viewports.data());
    context->RSSetScissorRects(saved->scissor_count, saved->scissors.data());
  }
  if (saved->changed_constants != 0u || saved->vertex_shader != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
      for (size_t i = 0u; i < saved->constants.size(); ++i) {
        if ((saved->changed_constants & (1u << i)) == 0u) continue;
        context1->PSSetConstantBuffers1(CONSTANT_BINDINGS[i].slot, 1u, saved->constants[i].GetAddressOf(), &saved->first_constants[i], &saved->constant_counts[i]);
      }
      if (saved->vertex_shader != nullptr) {
        context->VSSetShader(saved->vertex_shader.Get(), nullptr, 0u);
        context1->VSSetConstantBuffers1(DOF_SPRITE_SIZE_SLOT, 1u, saved->vertex_constants.GetAddressOf(), &saved->vertex_first_constant, &saved->vertex_constant_count);
      }
    }
  }
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
  std::array<ID3D11ShaderResourceView*, PIXEL_INPUT_COUNT> inputs = {};
  std::array<ID3D11ShaderResourceView*, VERTEX_INPUT_COUNT> vertex_inputs = {};
  if (saved->inputs_changed) {
    context->PSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  }
  if (saved->vertex_inputs_changed) {
    context->VSSetShaderResources(0u, static_cast<UINT>(vertex_inputs.size()), vertex_inputs.data());
  }
  if (saved->targets_changed) {
    for (size_t i = 0u; i < targets.size(); ++i) {
      targets[i] = saved->rtvs[i].Get();
    }
    context->OMSetRenderTargetsAndUnorderedAccessViews(saved->rtv_count, targets.data(), saved->dsv.Get(),
                                                       0u, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
  }
  if (saved->inputs_changed) {
    for (size_t i = 0u; i < inputs.size(); ++i) {
      inputs[i] = saved->srvs[i].Get();
    }
    context->PSSetShaderResources(0u, static_cast<UINT>(inputs.size()), inputs.data());
  }
  if (saved->vertex_inputs_changed) {
    for (size_t index = 0u; index < vertex_inputs.size(); ++index) {
      vertex_inputs[index] = saved->vertex_srvs[index].Get();
    }
    context->VSSetShaderResources(0u, static_cast<UINT>(vertex_inputs.size()), vertex_inputs.data());
  }
  *saved = {};
}

// Forward qualified clears to the enlarged target and remember full clears for
// output-sized textures created later. Return false so the native target is
// cleared as usual.
inline bool OnClearRenderTarget(reshade::api::command_list* command_list, reshade::api::resource_view view,
                                const float* color, uint32_t rect_count, const reshade::api::rect* rects) {
  const auto owner = engine::views::GetScope().owner;
  if (owner.scene != 0u && (!owner.main_view || !owner.active_member || !owner.presentation_matches)) return false;
  const uint64_t scene = (owner.scene != 0u ? owner.scene : owner.presentation_scene);
  if (scene == 0u || !owner.presentation_matches) return false;
  Recording route;
  auto output = GetActive(command_list, &route);
  const uint64_t recording_frame = (output != nullptr ? route.frame : reconstruction::state::CurrentFrameToken());
  const auto plan = (output == nullptr ? resolution::Read() : resolution::Plan{});
  if (output == nullptr && !plan.IsScaled()) return false;
  const auto resource = command_list->get_device()->get_resource_from_view(view);
  const bool shrink_target = resource.handle != 0u
                             && engine::render_targets::ReadSceneRole(reinterpret_cast<ID3D11Resource*>(resource.handle)) == engine::render_targets::SHRINK_HALF_COLOR;  // NOLINT(performance-no-int-to-ptr)
  if (output == nullptr && resource.handle != 0u) {
    auto ui_route = GetUiRoute(command_list);
    if (ui_route.output != nullptr) {
      auto* native_resource = reinterpret_cast<ID3D11Resource*>(resource.handle);  // NOLINT(performance-no-int-to-ptr)
      bool matched = ui_route.output->IsSceneTarget(native_resource) || shrink_target;
      if (!matched) {
        auto role = Surface::Role::DATA;
        if (ui_route.output->GetSurface(native_resource, false, recording_frame, nullptr, &role) != nullptr) {
          matched = role == Surface::Role::FLARE_LAYER;
        }
      }
      if (matched) {
        // Preserve native clear order even when no scene reconstruction runs.
        route = std::move(ui_route);
        output = route.output;
      }
    }
  }
  bool full_clear = rect_count == 0u;
  if (rect_count == 1u && rects != nullptr && resource.handle != 0u) {
    const auto description = command_list->get_device()->get_resource_desc(resource);
    full_clear = description.type == reshade::api::resource_type::texture_2d && rects[0].left <= 0 && rects[0].top <= 0
                 && std::cmp_greater_equal(rects[0].right, description.texture.width)
                 && std::cmp_greater_equal(rects[0].bottom, description.texture.height);
  }
  if ((output == nullptr || output->IsScaled()) && full_clear && resource.handle != 0u) {
    ClearColor clear = {.scene = scene, .generation = owner.generation};
    std::copy_n(color, clear.color.size(), clear.color.begin());
    RecordClear(reinterpret_cast<ID3D11Resource*>(resource.handle), clear);  // NOLINT(performance-no-int-to-ptr)
  }
  if (output == nullptr) return false;
  RetainOutput(command_list, output);
  const auto* draw = command_list->get_private_data<DrawState>();
  const bool dof = resolution::active_dof.Matches(route.owner) && draw != nullptr && draw->dof_active
                   && draw->dof_token == resolution::active_dof.invocation && draw->dof_frame == recording_frame;
  if (resolution::active_dof.IsScaled() && !dof && !output->IsSceneTarget(reinterpret_cast<ID3D11Resource*>(resource.handle))) return false;  // NOLINT(performance-no-int-to-ptr)
  // Mirror clears for known output targets. A clear alone cannot identify a
  // post-processing surface; its first qualified draw can use the saved clear.
  auto mapped = output->MapTarget(reinterpret_cast<ID3D11RenderTargetView*>(view.handle), dof || shrink_target, !dof && !shrink_target,  // NOLINT(performance-no-int-to-ptr)
                                  recording_frame, route.producer.get());
  if (mapped.view != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> mapped_resource;
    mapped.view->GetResource(&mapped_resource);
    if (reinterpret_cast<uint64_t>(mapped_resource.Get()) == resource.handle) return false;
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
    if (full_clear) {
      context->ClearRenderTargetView(mapped.view.Get(), color);
      if (route.producer != nullptr) {
        const std::unique_lock lock(output->surface_mutex);
        if (std::ranges::find(route.producer->cleared_surfaces, reinterpret_cast<ID3D11Resource*>(resource.handle)) == route.producer->cleared_surfaces.end()) {  // NOLINT(performance-no-int-to-ptr)
          route.producer->cleared_surfaces.push_back(reinterpret_cast<ID3D11Resource*>(resource.handle));                                                         // NOLINT(performance-no-int-to-ptr)
        }
      }
    } else {
      Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
      if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
        // Native DoF rectangle helpers already use output extents. Other
        // partial clears still need the render-to-output rectangle conversion.
        std::vector<D3D11_RECT> converted;
        const auto* native_rects = reinterpret_cast<const D3D11_RECT*>(rects);
        if (output->IsScaled() && !resolution::active_dof.IsScaled()) {
          converted.assign(native_rects, native_rects + rect_count);
          const float scale_x = static_cast<float>(output->target.width) / static_cast<float>(output->render_width);
          const float scale_y = static_cast<float>(output->target.height) / static_cast<float>(output->render_height);
          for (auto& rectangle : converted) {
            rectangle.left = static_cast<LONG>(std::floor(static_cast<float>(rectangle.left) * scale_x));
            rectangle.top = static_cast<LONG>(std::floor(static_cast<float>(rectangle.top) * scale_y));
            rectangle.right = static_cast<LONG>(std::ceil(static_cast<float>(rectangle.right) * scale_x));
            rectangle.bottom = static_cast<LONG>(std::ceil(static_cast<float>(rectangle.bottom) * scale_y));
          }
          native_rects = converted.data();
        }
        context1->ClearView(mapped.view.Get(), color, native_rects, rect_count);
      }
    }
  }
  return false;
}

inline bool OnClearDepth(reshade::api::command_list* command_list, reshade::api::resource_view view,
                         const float* depth, const uint8_t* stencil, uint32_t rect_count, const reshade::api::rect* /*rects*/) {
  auto output = GetActive(command_list);
  if (output == nullptr) {
    output = GetUiRoute(command_list).output;
  }
  if (output == nullptr || !output->IsScaled() || output->native_depth == nullptr) return false;
  RetainOutput(command_list, output);
  auto* original = reinterpret_cast<ID3D11DepthStencilView*>(view.handle);  // NOLINT(performance-no-int-to-ptr)
  if (original == nullptr) return false;
  Microsoft::WRL::ComPtr<ID3D11Resource> resource;
  original->GetResource(&resource);
  if (resource != output->native_depth) return false;
  if (rect_count != 0u) {
    resolution::Fail("unsupported partial output depth/stencil clear");
    return false;
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const UINT flags = (depth != nullptr ? D3D11_CLEAR_DEPTH : 0u) | (stencil != nullptr ? D3D11_CLEAR_STENCIL : 0u);
  if (output->output_depth_views[0] != nullptr) {
    context->ClearDepthStencilView(output->output_depth_views[0].Get(), flags, depth != nullptr ? *depth : 0.f, stencil != nullptr ? *stencil : 0u);
  }
  return false;
}

// The engine copies scene color into TEMPORARY_OUTPUT itself. When the scene is
// upscaled, the same copy is made at output size; the native copy always runs
// too. A scaled scene copy that cannot be made turns upscaling off.
inline bool OnCopyResource(reshade::api::command_list* command_list, reshade::api::resource from, reshade::api::resource to) {
  if (command_list == nullptr || from.handle == to.handle) return false;
  Recording route;
  const auto output = GetActive(command_list, &route);
  if (output == nullptr || !output->IsScaled()) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());                                           // NOLINT(performance-no-int-to-ptr)
  auto* source = reinterpret_cast<ID3D11Resource*>(from.handle);                                                                // NOLINT(performance-no-int-to-ptr)
  if (output->CopySurface(context, source, reinterpret_cast<ID3D11Resource*>(to.handle), route.frame, route.producer.get())) {  // NOLINT(performance-no-int-to-ptr)
    RetainOutput(command_list, output);
  } else if (output->IsSceneTarget(source)) {
    resolution::Fail("cannot forward a scaled scene copy");
  }
  return false;
}

// Called by the submission bridge whenever a deferred context finishes a list.
// Moves the context's output references onto the finished list.
inline void OnListFinished(reshade::api::command_list* recording, ID3D11CommandList* finished) {
  auto* route = recording->get_private_data<Recording>();
  if (route == nullptr) return;
  RetainOutput(recording, route->output);
  if (!route->retained_outputs.empty()) {
    auto retained = Microsoft::WRL::Make<RetainedOutputs>();
    retained->outputs = std::move(route->retained_outputs);
    if (FAILED(finished->SetPrivateDataInterface(OUTPUT_LEASE_GUID, retained.Get()))) {
      // Stop reusing these allocations. The native list still holds its own
      // D3D references, and the pool releases its references at reset.
      const std::unique_lock lock(state.mutex);
      for (const auto& output : retained->outputs) {
        output->reusable = false;
      }
      resolution::Fail("cannot retain recorded post-processing output");
    }
  }
  // The native list finished even if attachment failed, so its producer
  // records and pending insertions must still be completed.
  route->output.reset();
  route->producer.reset();
  route->owner = {};
}

// Called by the submission bridge when a finished list is executed into
// another deferred list, which then needs every output the first one uses.
inline void OnListExecutedInto(reshade::api::command_list* deferred, ID3D11CommandList* executed) {
  Microsoft::WRL::ComPtr<IUnknown> retained;
  UINT retained_size = sizeof(IUnknown*);
  if (FAILED(executed->GetPrivateData(OUTPUT_LEASE_GUID, &retained_size, retained.GetAddressOf())) || retained == nullptr) return;
  for (const auto& output : static_cast<RetainedOutputs*>(retained.Get())->outputs) {
    RetainOutput(deferred, output);
  }
}

// Existing native draw families that need output-size routing. This table
// describes interception rules; its order does not schedule GPU execution.
inline constexpr auto PASSES = std::to_array<Pass>({
    {.shader_hash = engine::shaders::COPY_REDUCTION_X4_PS, .observation_bit = 1u, .name = "bloom reduction", .resize_targets = true, .require_scene_input = true, .role = Surface::Role::BLOOM},
    {.shader_hash = engine::shaders::TONEMAP_BRIGHTPASS_PS, .observation_bit = 256u, .name = "bloom bright pass", .resize_targets = true, .require_scene_input = true, .role = Surface::Role::BLOOM},
    {.shader_hash = engine::shaders::SSLENS_FLARE_PASS1_PS, .observation_bit = 512u, .name = "lens flare first pass", .resize_targets = true, .require_scene_input = true, .role = Surface::Role::BLOOM},
    {.shader_hash = engine::shaders::SSLENS_FLARE_PASS2_PS, .observation_bit = 1024u, .name = "lens flare second pass", .resize_targets = true, .require_scene_input = true, .role = Surface::Role::BLOOM},
    {.shader_hash = engine::shaders::BLUR_KAWASE_PS, .observation_bit = 2048u, .name = "bloom blur", .resize_targets = true, .require_scene_input = true, .role = Surface::Role::BLOOM},
    {.shader_hash = engine::shaders::DOF_SCATTER_BAKE_FIRST_PS, .observation_bit = 2u, .name = "depth of field", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::DOF_SCATTER_BAKE_SECOND_PS, .observation_bit = 2u, .name = "depth of field", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::DOF_SCATTER_GATHER1_PS, .observation_bit = 2u, .name = "depth of field", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::DOF_SCATTER_SPRITE_PS, .observation_bit = 128u, .name = "depth of field sprites", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::DOF_SCATTER_COMPOSITE_NEAR_PS, .observation_bit = 2u, .name = "depth of field", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::DOF_SCATTER_COMPOSITE_FAR_PS, .observation_bit = 2u, .name = "depth of field", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::DOF_SCATTER_COMPOSITE_FINAL_PS, .observation_bit = 2u, .name = "depth of field", .resize_targets = true, .dof_pass = true},
    {.shader_hash = engine::shaders::COPY_RENDER_BUFFER_PS, .observation_bit = 4u, .name = "scene copy / motion blur", .resize_targets = true, .require_scene_input = true},
    {.shader_hash = engine::shaders::MOTION_BLUR_BAKE_VELOCITY_DEPTH_PS, .observation_bit = 4u, .name = "motion blur input", .resize_targets = true, .keep_scene_size = true},
    {.shader_hash = engine::shaders::MOTION_BLUR_MCGUIRE_PS, .observation_bit = 4u, .name = "motion blur", .resize_targets = true, .role = Surface::Role::SCENE_COLOR},
    {.shader_hash = engine::shaders::TONEMAP_PS, .observation_bit = 8u, .name = "tonemap"},
    {.shader_hash = engine::shaders::TONEMAP_1DLUT_PS, .observation_bit = 8u, .name = "tonemap"},
    {.shader_hash = engine::shaders::COLOR_CORRECTION_PS, .observation_bit = 8u, .name = "color correction"},
    {.shader_hash = engine::shaders::COLOR_CORRECTION_1DLUT_PS, .observation_bit = 8u, .name = "color correction"},
    {.shader_hash = engine::shaders::FXAA_PS, .observation_bit = 16u, .name = "FXAA / grain"},
    {.shader_hash = engine::shaders::GAMMA_CONTROL_PS, .observation_bit = 32u, .name = "display output", .display_output = true},
    {.shader_hash = engine::shaders::DRAW2D_TPP_LENS_FLARE_PS, .observation_bit = 4096u, .name = "depth-tested lens flares", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
    {.shader_hash = engine::shaders::DRAW2D_TPP_LENS_FLARE_ARC_ALPHA_PS, .observation_bit = 4096u, .name = "depth-tested lens flares", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
    {.shader_hash = engine::shaders::DRAW2D_TPP_LENS_FLARE_SHAPE_MSK_PS, .observation_bit = 4096u, .name = "depth-tested lens flares", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
    {.shader_hash = engine::shaders::DRAW2D_TPP_LENS_FLARE_FIELD_PS, .observation_bit = 4096u, .name = "lens flare wash", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
    {.shader_hash = engine::shaders::DRAW2D_TPP_LENS_FLARE_ASY_FIELD_PS, .observation_bit = 4096u, .name = "lens flare wash", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
    {.shader_hash = engine::shaders::PRIMITIVE_TPP_DROPLETS_PS, .observation_bit = 32768u, .name = "camera rain droplets", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
    {.shader_hash = engine::shaders::COLOR_DOWNSAMPLE_PS, .observation_bit = 65536u, .name = "droplet color downsample", .require_scene_input = true},
    {.shader_hash = engine::shaders::PRIMITIVE_TPP_RESIDUAL_WATER_PS, .observation_bit = 131072u, .name = "camera residual water", .resize_targets = true, .role = Surface::Role::FLARE_LAYER},
});

inline constexpr Pass DRAW_2D_PASS = {.shader_hash = 0u, .observation_bit = 64u, .name = "2D / UI"};

inline constexpr auto DRAW_CALLBACK = [](auto& command) {
  using Context = std::remove_reference_t<decltype(command)>;
  if (command.IsDispatch()) return renodx::utils::command_action::CallbackResult<Context>{};
  const auto& pass = command.template GetCallbackData<Pass>();
  auto* draw = command.cmd_list->template get_private_data<DrawState>();
  if (pass.shader_hash == 0u && (draw == nullptr || !draw->draw_2d || draw->flare_sprite)) return renodx::utils::command_action::CallbackResult<Context>{};
  if (pass.shader_hash == 0u && resolution::active_dof.IsScaled()) return renodx::utils::command_action::CallbackResult<Context>{};
  const rendering::cpu_timing::Scope output_size_cpu_scope(rendering::cpu_timing::Bucket::OUTPUT_SIZE_DRAW);
  if (pass.shader_hash == 0u && (IsInterfaceDraw(*draw) || draw->target_marker) && !ui_visible.load(std::memory_order_relaxed)) {
    // Hide the game's UI before any binding changes; DoF and flare sprites were excluded above. The rain cover
    // capture fills its image with the same 2D shaders in its own view, so only main-view or view-less draws are skipped.
    const auto owner = engine::views::GetScope().owner;
    if (owner.scene == 0u || owner.main_view) return renodx::utils::command_action::CallbackResult<Context>{.bypass = true};
  }
  Recording dof_route;
  bool has_dof_route = false;
  if (pass.dof_pass && draw != nullptr) {
    const auto output = GetActive(command.cmd_list, &dof_route);
    if (output != nullptr && output->IsScaled()) {
      if (!resolution::active_dof.Matches(dof_route.owner)) return renodx::utils::command_action::CallbackResult<Context>{};
      if (pass.shader_hash == engine::shaders::DOF_SCATTER_BAKE_FIRST_PS) {
        draw->dof_active = false;
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        context->PSGetShaderResources(0u, 1u, &input);
        if (input != nullptr) {
          input->GetResource(&resource);
        }
        if (resource == output->source) {
          draw->dof_token = resolution::active_dof.invocation;
          draw->dof_frame = dof_route.frame;
          draw->dof_active = true;
        }
      }
      if (!draw->dof_active || draw->dof_token != resolution::active_dof.invocation
          || draw->dof_frame != dof_route.frame) return renodx::utils::command_action::CallbackResult<Context>{};
      has_dof_route = true;
    } else if (output != nullptr) {
      has_dof_route = true;
    }
  }
  // Display conversion closes the open route. Parallel workers can still use
  // the pooled output and its clear records. Startup scenes with no output
  // release their pending clears here so they cannot accumulate across frames.
  static constexpr auto RETIRE_SCENE = [] {
    const auto owner = engine::views::GetScope().owner;
    const uint64_t scene = (owner.scene != 0u ? owner.scene : owner.presentation_scene);
    if (scene == 0u) return;
    // Release resource references after dropping the state lock. Other scenes
    // keep their clears, and recorded command lists retain their output textures.
    Recording retired;
    std::vector<RecordedClear> retired_clears;
    const std::unique_lock lock(state.mutex);
    // Clear records are unordered, so remove this scene's in one pass.
    const auto completed = std::ranges::partition(state.clears, [&](const RecordedClear& clear) {
      return clear.value.scene != scene || clear.value.generation != owner.generation;
    });
    retired_clears.assign(std::make_move_iterator(completed.begin()), std::make_move_iterator(completed.end()));
    state.clears.erase(completed.begin(), completed.end());
    const auto sequence = std::ranges::find_if(state.sequences, [&](const Recording& candidate) {
      return candidate.owner.scene == scene && candidate.owner.generation == owner.generation;
    });
    if (sequence != state.sequences.end()) {
      retired = std::move(*sequence);
      state.sequences.erase(sequence);
    }
    if (state.active_owner.scene == scene && state.active_owner.generation == owner.generation) {
      state.active.reset();
      state.producer.reset();
      state.active_owner = {};
    }
  };
  if (!Begin(command.cmd_list, &pass, (has_dof_route ? &dof_route : nullptr))) {
    if (!pass.display_output) return renodx::utils::command_action::CallbackResult<Context>{};
    // Startup can reach display conversion before reconstruction has valid
    // inputs. Finish its bookkeeping after the native draw even in that case.
    return renodx::utils::command_action::CallbackResult<Context>{
        .finalize_callback = [](Context&, const void*) {
          RETIRE_SCENE();
        },
    };
  }
  const auto* saved = &draw->bindings;
  if ((saved->output->observed_passes.fetch_or(pass.observation_bit, std::memory_order_relaxed) & pass.observation_bit) == 0u) {
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(command.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pixel_input;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> vertex_input;
    context->OMGetRenderTargets(1u, &target, nullptr);
    context->PSGetShaderResources(0u, 1u, &pixel_input);
    context->VSGetShaderResources(0u, 1u, &vertex_input);
    const auto describe = [](auto* view) {
      if (view == nullptr) return std::string("none");
      using Description = std::conditional_t<std::is_same_v<std::remove_pointer_t<decltype(view)>, ID3D11RenderTargetView>,
                                             D3D11_RENDER_TARGET_VIEW_DESC, D3D11_SHADER_RESOURCE_VIEW_DESC>;
      Description sample;
      view->GetDesc(&sample);
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      view->GetResource(&resource);
      if (FAILED(resource.As(&texture))) return std::string("non-texture");
      D3D11_TEXTURE2D_DESC storage;
      texture->GetDesc(&storage);
      std::ostringstream text;
      text << storage.Width << "x" << storage.Height << "/storage:" << static_cast<uint32_t>(storage.Format)
           << "/view:" << static_cast<uint32_t>(sample.Format);
      return text.str();
    };
    const auto original_input = describe(saved->srvs[0].Get());
    const auto mapped_input = describe(pixel_input.Get());
    const auto mapped_target = describe(target.Get());
    const auto mapped_vertex = describe(vertex_input.Get());
    logging::Info("recorded separate scene route pass=", pass.name, " shader=", logging::Hex{pass.shader_hash},
                  " ps0=", original_input, " -> ", mapped_input, " rtv0=", mapped_target, " vs0=", mapped_vertex);
  }
  return renodx::utils::command_action::CallbackResult<Context>{
      .post_data = &pass,
      .replay = true,
      .finalize_callback = [](Context& context, const void* data) {
        End(context.cmd_list);
        if (static_cast<const Pass*>(data)->display_output) {
          RETIRE_SCENE();
        }
      },
  };
};

// Register after shader replacements so their draw callbacks run first.
inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    rendering::submission::SetListObservers(OnListFinished, OnListExecutedInto);
    reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
    reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindTargets);
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTarget);
    reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepth);
    renodx::utils::command_action::Register(DRAW_CALLBACK,
                                            {.command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW | renodx::utils::command_action::COMMAND_TYPE_INDIRECT}, &DRAW_2D_PASS);
    for (const auto& pass : PASSES) {
      renodx::utils::command_action::Register(DRAW_CALLBACK, {.shader_hash = pass.shader_hash, .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW}, &pass);
    }
  } else if (reason == DLL_PROCESS_DETACH) {
    renodx::utils::command_action::Unregister(DRAW_CALLBACK);
    reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
    reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindTargets);
    reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::unregister_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTarget);
    reshade::unregister_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepth);
    rendering::submission::SetListObservers(nullptr, nullptr);
  }
}

}  // namespace mgsv::reconstruction::output_size

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_OUTPUT_SIZE_RUNTIME_HPP_
