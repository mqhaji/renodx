/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_MIP_BIAS_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_MIP_BIAS_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <type_traits>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include <include/reshade.hpp>
#include "../../../../external/reshade/deps/d3d12/include/directx/D3D12TokenizedProgramFormat.hpp"

#include "../../../utils/command_action.hpp"
#include "../../../utils/hash.hpp"
#include "../engine/draw_2d.hpp"
#include "../engine/shader_names.hpp"
#include "dxbc.hpp"
#include "logging.hpp"
#include "resolution.hpp"
#include "state.hpp"

// While FSR, DLSS or XeSS is active, the textures on the scene's surfaces are
// read with a negative mip bias (Plan::MipBias: -1 at native size, lower while
// upscaling) and 16x anisotropic filtering on linear/anisotropic samplers, so
// the result keeps output-resolution detail. Point, comparison and min/max
// samplers keep their native filter. Each pixel shader is scanned once, when it
// is created, for the samplers it uses only at automatic levels. Draws of
// surfaces get biased copies of the game's samplers in those slots. Every other
// draw keeps the game's: shadow maps, depth of field and reflection maps are
// not upscaled, and the UI is drawn at output size. Because D3D11 sampler
// states are immutable once recorded into a command list, cached surface lists
// replayed across a same-resolution mode switch retain their recorded mip bias
// and 16x anisotropic filter until the game re-records them.
namespace mgsv::reconstruction::mip_bias {

inline constexpr GUID AUTOMATIC_MIP_SAMPLERS_GUID = {
    .Data1 = 0x7325E037, .Data2 = 0x0645, .Data3 = 0x4A7A, .Data4 = {0xAA, 0x72, 0x34, 0x37, 0x83, 0xD2, 0x5C, 0xBF}};

// The terrain works out the automatic level from the screen derivatives itself
// and passes it to SampleLevel.
inline constexpr std::array TERRAIN_SHADERS = {
    engine::shaders::NEW_TERRAIN_PS,
    engine::shaders::NEW_TERRAIN_LN_PS,
    engine::shaders::NEW_TERRAIN_NEAR_PS,
    engine::shaders::NEW_TERRAIN_NEAR_LN_PS,
    engine::shaders::NEW_TERRAIN_PACKED_MATERIAL_PS,
    engine::shaders::NEW_TERRAIN_PACKED_MATERIAL_LN_PS,
    engine::shaders::NEW_TERRAIN_PACKED_MATERIAL_NEAR_PS,
    engine::shaders::NEW_TERRAIN_PACKED_MATERIAL_NEAR_LN_PS,
};

struct CachedSampler {
  D3D11_SAMPLER_DESC description;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
};

struct __declspec(uuid("F67CDEAE-A544-4A20-AD71-00DDA37694AB")) DeviceData {
  std::shared_mutex mutex;
  // Keyed by description, not pointer: the game can free a sampler and get a
  // new one at the same address.
  std::vector<CachedSampler> samplers;
  float bias = 0.f;
};

// Per command list: the game's pixel-shader samplers, their biased copies, the
// slots the bound pixel shader reads at automatic levels, the slots that hold a
// biased copy now, and whether the bound targets are those of surfaces.
struct __declspec(uuid("602A0ECA-31F0-4BD9-90DD-77CB84D3348D")) CommandListData {
  std::array<Microsoft::WRL::ComPtr<ID3D11SamplerState>, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> native;
  std::array<Microsoft::WRL::ComPtr<ID3D11SamplerState>, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> biased;
  float bias = 0.f;
  bool dirty = false;
  uint16_t automatic_mip_samplers = 0u;
  uint16_t biased_samplers = 0u;
  bool surface_targets = false;
};

inline void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout /*layout*/,
                           uint32_t count, const reshade::api::pipeline_subobject* objects,
                           reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d11 || pipeline.handle == 0u || count != 1u || objects == nullptr
      || objects[0].type != reshade::api::pipeline_subobject_type::pixel_shader || objects[0].data == nullptr) return;
  const auto& shader = *static_cast<const reshade::api::shader_desc*>(objects[0].data);
  uint16_t automatic_samplers = 0u;
  uint16_t chosen_samplers = 0u;
  // A sampler used with a level the shader chooses keeps its native bias,
  // because that level can encode roughness, blur width or another quantity.
  const bool parsed = dxbc::ForEachInstruction(shader.code, shader.code_size, [&](D3D10_SB_OPCODE_TYPE opcode, uint32_t token, size_t instruction, size_t end) {
    switch (opcode) {
      case D3D10_SB_OPCODE_SAMPLE:
      case D3D10_SB_OPCODE_SAMPLE_B:
      case D3D10_SB_OPCODE_SAMPLE_D:
      case D3D10_SB_OPCODE_SAMPLE_L:
      case D3D10_SB_OPCODE_SAMPLE_C: {
        size_t cursor = instruction + 1u;
        for (auto extension = token; DECODE_IS_D3D10_SB_OPCODE_EXTENDED(extension) != 0u;) {
          if (cursor >= end) return false;
          extension = dxbc::ReadWord(shader.code, cursor++);
        }
        // Destination, coordinates and texture precede the sampler in these
        // instructions. Decode their lengths rather than scanning literal data.
        for (uint32_t operand = 0u; operand < 3u; ++operand) {
          if (!dxbc::ReadOperand(shader.code, &cursor, end)) return false;
        }
        const auto sampler = dxbc::ReadOperand(shader.code, &cursor, end);
        if (!sampler || sampler->type != D3D10_SB_OPERAND_TYPE_SAMPLER || !sampler->direct || sampler->index >= 16u) return false;
        // A negative bias leaves level 0 where it is, so that level, l(0.0)
        // here or in SAMPLE_C_LZ, does not keep a slot from being biased.
        const bool level_zero = opcode == D3D10_SB_OPCODE_SAMPLE_L && end - cursor == 2u
                                && DECODE_D3D10_SB_OPERAND_TYPE(dxbc::ReadWord(shader.code, cursor)) == D3D10_SB_OPERAND_TYPE_IMMEDIATE32
                                && dxbc::ReadWord(shader.code, cursor + 1u) == 0u;
        size_t trailing_operands = 1u;
        switch (opcode) {
          case D3D10_SB_OPCODE_SAMPLE:
            trailing_operands = 0u;
            break;
          case D3D10_SB_OPCODE_SAMPLE_D:
            trailing_operands = 2u;
            break;
          default:
            break;
        }
        for (size_t operand = 0u; operand < trailing_operands; ++operand) {
          if (!dxbc::ReadOperand(shader.code, &cursor, end)) return false;
        }
        if (cursor != end) return false;
        const auto bit = static_cast<uint16_t>(1u << sampler->index);
        if (opcode == D3D10_SB_OPCODE_SAMPLE || opcode == D3D10_SB_OPCODE_SAMPLE_B || opcode == D3D10_SB_OPCODE_SAMPLE_D) {
          automatic_samplers |= bit;
        } else if (!level_zero) {
          chosen_samplers |= bit;
        }
        break;
      }
      default: break;
    }
    return true;
  });
  if (!parsed) return;
  if (chosen_samplers != 0u
      && std::ranges::find(TERRAIN_SHADERS, renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(shader.code), shader.code_size)) != TERRAIN_SHADERS.end()) {
    automatic_samplers |= chosen_samplers;
    chosen_samplers = 0u;
  }
  // A shared sampler cannot apply two different biases in the same shader.
  // Preserve chosen levels when both sampling styles use that sampler.
  const auto mask = static_cast<uint16_t>(automatic_samplers & ~chosen_samplers);
  auto* object = reinterpret_cast<ID3D11DeviceChild*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
  object->SetPrivateData(AUTOMATIC_MIP_SAMPLERS_GUID, sizeof(mask), &mask);
}

inline void OnBindPipeline(reshade::api::command_list* command_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if ((stages & reshade::api::pipeline_stage::pixel_shader) == reshade::api::pipeline_stage{}) return;
  auto* data = command_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  uint16_t mask = 0u;
  if (pipeline.handle != 0u) {
    auto* object = reinterpret_cast<ID3D11DeviceChild*>(pipeline.handle);  // NOLINT(performance-no-int-to-ptr)
    UINT bytes = sizeof(mask);
    if (FAILED(object->GetPrivateData(AUTOMATIC_MIP_SAMPLERS_GUID, &bytes, &mask)) || bytes != sizeof(mask)) {
      mask = 0u;
    }
  }
  data->automatic_mip_samplers = mask;
}

// Surfaces are drawn into color with a depth buffer of the render size. Shadow
// maps have no color target, and the post-processing and the maps the engine
// prepares for lighting have no depth buffer.
inline void OnBindTargets(reshade::api::command_list* command_list, uint32_t count,
                          const reshade::api::resource_view* targets, reshade::api::resource_view depth) {
  auto* data = command_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  data->surface_targets = false;
  if (depth.handle == 0u || std::none_of(targets, targets + count, [](const auto& target) { return target.handle != 0u; })) return;
  auto* device = command_list->get_device();
  const auto description = device->get_resource_desc(device->get_resource_from_view(depth));
  const auto render = resolution::ReadActual();
  data->surface_targets = description.texture.width == render.width && description.texture.height == render.height;
}

// Binds biased copies in the slots the current pixel shader reads at automatic
// levels, or the native samplers again when the draw takes no bias. The 2D
// renderer's draws, such as the UI, share the scene's targets.
inline void Apply(reshade::api::command_list* command_list, CommandListData* data) {
  float bias = 0.f;
  if (state::SupportsUpscaling(state::GetTemporalMode())
      && !resolution::failed.load(std::memory_order_acquire)) {
    bias = resolution::mip_bias.load(std::memory_order_acquire);
  }
  const bool takes_bias = bias != 0.f && data->surface_targets && engine::draw_2d::Current() == engine::draw_2d::Source::NONE;
  const uint16_t mask = (takes_bias ? data->automatic_mip_samplers : uint16_t{0u});
  // With no biased copy bound or wanted, the game's own binding stands.
  if ((mask == 0u && data->biased_samplers == 0u) || (!data->dirty && mask == data->biased_samplers && bias == data->bias)) {
    data->dirty = false;
    return;
  }
  auto* device = command_list->get_device();
  auto* cache = device->get_private_data<DeviceData>();
  if (cache == nullptr) return;
  std::vector<CachedSampler> retired;
  {
    const std::unique_lock lock(cache->mutex);
    if (cache->bias != bias) {
      retired.swap(cache->samplers);
      cache->bias = bias;
    }
  }
  // Contexts and recorded command lists hold their own references to samplers
  // they bound, so dropping old ones here does not affect that work. `retired`
  // releases the old cache entries after the lock is released.
  if (data->bias != bias) {
    for (auto& sampler : data->biased) {
      sampler.Reset();
    }
  }
  std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> samplers = {};
  for (size_t index = 0u; index < samplers.size(); ++index) {
    samplers[index] = data->native[index].Get();
    if (samplers[index] == nullptr || (mask & (1u << index)) == 0u) continue;
    if (data->biased[index] == nullptr) {
      D3D11_SAMPLER_DESC description = {};
      samplers[index]->GetDesc(&description);
      {
        const std::shared_lock lock(cache->mutex);
        for (const auto& entry : cache->samplers) {
          if (cache->bias == bias && std::memcmp(&entry.description, &description, sizeof(description)) == 0) {
            data->biased[index] = entry.sampler;
            break;
          }
        }
      }
      if (data->biased[index] == nullptr) {
        auto adjusted = description;
        adjusted.MipLODBias = std::clamp(description.MipLODBias + bias, D3D11_MIP_LOD_BIAS_MIN, D3D11_MIP_LOD_BIAS_MAX);
        switch (description.Filter) {
          case D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT:
          case D3D11_FILTER_MIN_MAG_MIP_LINEAR:
          case D3D11_FILTER_ANISOTROPIC:
            adjusted.Filter = D3D11_FILTER_ANISOTROPIC;
            adjusted.MaxAnisotropy = 16u;
            break;
          default:
            break;
        }
        auto* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
        if (SUCCEEDED(native_device->CreateSamplerState(&adjusted, &data->biased[index]))) {
          const std::unique_lock lock(cache->mutex);
          if (cache->bias == bias && std::ranges::none_of(cache->samplers, [&](const auto& entry) {
                return std::memcmp(&entry.description, &description, sizeof(description)) == 0;
              })) {
            cache->samplers.push_back({.description = description, .sampler = data->biased[index]});
          }
        } else {
          data->biased[index] = data->native[index];
          logging::Warn("could not create mip-biased sampler; retaining native sampler");
        }
      }
    }
    samplers[index] = data->biased[index].Get();
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(command_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  // Bind through the native context so ReShade does not report the
  // replacements back to OnPushDescriptors as game sampler bindings.
  context->PSSetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
  data->bias = bias;
  data->biased_samplers = mask;
  data->dirty = false;
}

inline void OnPushDescriptors(reshade::api::command_list* command_list, reshade::api::shader_stage stages,
                              reshade::api::pipeline_layout /*layout*/, uint32_t /*parameter*/,
                              const reshade::api::descriptor_table_update& update) {
  if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(reshade::api::shader_stage::pixel)) == 0u
      || update.type != reshade::api::descriptor_type::sampler) return;
  auto* data = command_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  const auto* samplers = static_cast<const reshade::api::sampler*>(update.descriptors);
  for (uint32_t index = 0u; index < update.count && update.binding + index < data->native.size(); ++index) {
    const auto slot = update.binding + index;
    auto* sampler = reinterpret_cast<ID3D11SamplerState*>(samplers[index].handle);  // NOLINT(performance-no-int-to-ptr)
    if (data->native[slot].Get() != sampler) {
      data->native[slot] = sampler;
      data->biased[slot].Reset();
    }
  }
  data->dirty = true;
}

// Applies any sampler, pixel shader, target or bias change before each draw.
inline constexpr auto DRAW_CALLBACK = [](auto& command) {
  if (!command.IsDispatch()) {
    if (auto* data = command.cmd_list->template get_private_data<CommandListData>(); data != nullptr) {
      Apply(command.cmd_list, data);
    }
  }
  return renodx::utils::command_action::CallbackResult<std::remove_reference_t<decltype(command)>>{};
};

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->create_private_data<DeviceData>();
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    device->destroy_private_data<DeviceData>();
  }
}

inline void OnInitCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->create_private_data<CommandListData>();
  }
}

inline void OnResetCommandList(reshade::api::command_list* command_list) {
  if (auto* data = command_list->get_private_data<CommandListData>(); data != nullptr) {
    *data = {};
  }
}

inline void OnDestroyCommandList(reshade::api::command_list* command_list) {
  if (command_list->get_device()->get_api() == reshade::api::device_api::d3d11) {
    command_list->destroy_private_data<CommandListData>();
  }
}

inline void Use(DWORD reason) {
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
    reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
    reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindTargets);
    reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
    reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
    renodx::utils::command_action::Register(DRAW_CALLBACK, {.command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW | renodx::utils::command_action::COMMAND_TYPE_INDIRECT});
  } else if (reason == DLL_PROCESS_DETACH) {
    renodx::utils::command_action::Unregister(DRAW_CALLBACK);
    reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
    reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
    reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindTargets);
    reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
    reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::unregister_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
  }
}

}  // namespace mgsv::reconstruction::mip_bias

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_MIP_BIAS_HPP_
