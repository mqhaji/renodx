/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_ENGINE_RENDER_TARGETS_HPP_
#define RENODX_GAMES_MGSV_ENGINE_RENDER_TARGETS_HPP_

#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <system_error>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"
#include "views.hpp"

// The engine creates every render target in RenderTargetDx11::Initialize, on
// first creation and on every resize, from a RenderTargetParameter that names
// the target and gives its format code. These hooks make the engine create
// selected 8-bit targets as RGBA16F itself, so the game binds the float texture
// directly and RenoDX keeps no clone of it. A plugin that keeps scene color in
// an 8-bit temporary other plugins share gets separate float images instead.
namespace mgsv::engine::render_targets {

// Besides the creation hooks: the motion blur and DoF constructors look up the
// temporaries those plugins draw into, and restoreTemporaryRenderTarget resizes
// the resident temporaries.
inline constexpr std::array REQUIRED_ENTRIES = {
    engine::Entry::RENDER_TARGET_INITIALIZE,
    engine::Entry::GET_BUFFER_FORMAT_FROM_PARAMETER,
    engine::Entry::RESIDENT_RESOURCE_GET_HANDLE,
    engine::Entry::MOTION_BLUR_WORK_BUFFER_CONSTRUCTOR,
    engine::Entry::DEPTH_OF_FIELD_RESOURCES_CONSTRUCTOR,
    engine::Entry::RESTORE_TEMPORARY_RENDER_TARGET,
    engine::Entry::RENDER_TARGET_CREATE_RESOURCE,
    engine::Entry::RENDER_TARGET_RESTORE_WITH_RESIZE,
    engine::Entry::RENDER_TARGET_MANAGER,
    engine::Entry::TEXTURE_2D_CREATE,
};
inline constexpr std::array REQUIRED_FIELDS = {
    Field::RENDER_TARGET_TEXTURE,
    Field::TEXTURE_RESOURCE,
    Field::RENDER_TARGET_SHADER_VIEW,
    Field::SHADER_VIEW_OBJECT,
    Field::HANDLE_TYPE_MASK,
    Field::HANDLE_TYPE_RENDER_TARGET,
    Field::HANDLE_INDEX_SHIFT,
    Field::RESOURCE_ENTRY_SIZE,
    Field::RESOURCE_MANAGER_ENTRIES,
    Field::RESOURCE_ENTRY_PARAMETER,
    Field::RESOURCE_MANAGER_USED,
    Field::PARAMETER_FORMAT_CODE,
};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Float render targets (HDR precision)", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// Private data on the D3D texture of each bloom image: NEW until the bloom
// chain has cleared it once, because the chain writes only a working region.
inline constexpr GUID BLOOM_IMAGE_GUID = {
    .Data1 = 0x8B1F0C62u, .Data2 = 0x4D37u, .Data3 = 0x45A9u, .Data4 = {0xA4, 0x0E, 0x52, 0x9B, 0x7C, 0x13, 0xE6, 0x08}};
inline constexpr uint8_t BLOOM_IMAGE_NEW = 1u;
inline constexpr uint8_t BLOOM_IMAGE_CLEARED = 2u;
// Scene roles ReadSceneRole reports: the engine's scene color and its
// TEMPORARY_OUTPUT copy, the image DoF and motion blur copy the scene into,
// the image the exposure meter copies its source into, or the half-resolution
// 2D shrink layer (camera droplets and lens flares).
inline constexpr uint8_t SCENE_IMAGE = 1u;
inline constexpr uint8_t SCENE_COPY = 2u;
inline constexpr uint8_t EXPOSURE_SOURCE = 3u;
inline constexpr uint8_t SHRINK_HALF_COLOR = 4u;

// The fog volume's cells per slice side to side. Created enlarged at startup
// so switching Fog or Lighting does not require a restart, unless disabled via
// RENODX_MGSV_ENLARGE_FOG_VOLUME=0 for comparisons.
inline constexpr uint32_t ENHANCED_FOG_CELLS = 240u;
inline std::atomic<bool> enlarge_fog_volume = true;
// The cells per slice side to side of the volume the engine created; 0 before it exists.
inline std::atomic<uint32_t> fog_volume_cells = 0u;
// Whether eligible engine render targets are created with shared NT handles so
// D3D12 can import them directly. Controlled at startup via RENODX_MGSV_SHAREABLE_TARGETS=0.
inline std::atomic<bool> shareable_targets_enabled = true;
// Number of engine targets created with shared NT handles (without keyed mutex).
inline std::atomic<uint32_t> shareable_targets_created = 0u;

// The engine targets temporal reconstruction and the sea read, in the order
// ReadFrameImages returns them.
enum class FrameTarget : uint8_t {
  SCENE_COLOR,
  DEPTH,
  VELOCITY,
  OBJECT_VELOCITY,
  TEMPORARY_OUTPUT,
  COUNT,
};

// A frame target's texture and the shader view the engine itself binds for it.
struct FrameImage {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shader_view;
};
using FrameImageArray = std::array<FrameImage, static_cast<size_t>(FrameTarget::COUNT)>;

namespace internal {

// fox::gr::dg::RenderTargetParameter. The low 48 bits of the name are
// StrCode64 of the target's name; the rest holds MSAA, kind, the two sRGB view
// flags, an alias handle and flags.
struct Parameter {
  uint64_t name = 0u;
  uint32_t unknown_08 = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t format_code = 0u;
  std::array<uint32_t, 10> rest = {};
};
static_assert(sizeof(Parameter) == 0x40u && offsetof(Parameter, format_code) == Value(Field::PARAMETER_FORMAT_CODE));

// Code 1 is a B8G8R8A8 typeless texture with UNORM or sRGB views. Code 6 is
// R16G16B16A16 with FLOAT views; it ignores the sRGB flags, so shaders convert
// where a game view was sRGB (FIX_UNORM_SRGB).
inline constexpr uint32_t BGRA8_CODE = 1u;
inline constexpr uint32_t FLOAT_CODE = 6u;
inline constexpr uint64_t NAME_MASK = 0xFFFFFFFFFFFFull;

// Targets the engine creates as float, by name hash. The engine copies scene
// color into TEMPORARY_OUTPUT, so those two change together, and each _SRGB
// entry shares its plain entry's texture.
struct FloatTarget {
  uint64_t name = 0u;
  uint8_t scene_role = 0u;
  bool is_bloom_image = false;
};
inline constexpr std::array<FloatTarget, 16> FLOAT_TARGETS = {{
    {.name = 0x90EBFD910903ull, .scene_role = SCENE_IMAGE},  // PRIMARY_COLOR_BUFFER: scene color.
    {.name = 0x93E5B5BF4BF3ull, .scene_role = SCENE_IMAGE},  // Its _SRGB entry.
    {.name = 0x7D7461002EB9ull, .scene_role = SCENE_IMAGE},  // TEMPORARY_OUTPUT: the engine's copy of scene color.
    {.name = 0x072BA1800391ull, .scene_role = SCENE_IMAGE},  // Its _SRGB entry.
    {.name = 0x49478BB4864Full},                             // Color-grading LUT the ColorCorrection plugin blends into, 256 x 16.
    {.name = 0x56D9DC1D8044ull},                             // Its second LUT, created from the same parameter.
    {.name = 0xFE772C3902FDull},                             // GBUFFER_MATERIAL: the G-buffer velocity shaders' target (object motion).
    {.name = 0x803A4617E25Dull},                             // MotionBlurCameraVelocity's target (combined camera and object motion).
    {.name = 0x291B12D22FD6ull, .is_bloom_image = true},     // BLOOM_TEXTURE_LINEAR: first bloom working image.
    {.name = 0xE72182C2F7FCull, .is_bloom_image = true},     // BLOOM_TEXTURE: its _SRGB entry.
    {.name = 0x95727B067FABull, .is_bloom_image = true},     // Second bloom working image; DoF reuses it for control data.
    {.name = 0x084C86FE904Eull, .is_bloom_image = true},     // Its _SRGB entry.
    {.name = 0x2B60105D25B4ull, .is_bloom_image = true},     // Bloom result the late Tonemap pass reads.
    {.name = 0x5DB5220066EDull},                             // RENODX_MOTION_BLUR_0: motion blur's half-size working image.
    {.name = 0x67B86CEA6100ull},                             // RENODX_MOTION_BLUR_1.
    {.name = 0x1DDB85A4EE59ull, .scene_role = SCENE_COPY},   // RENODX_SCENE_COPY: DoF's and motion blur's full-size scene copy.
}};
// The exposure meter's first image. It is float already and keeps its format.
inline constexpr uint64_t EXPOSURE_SOURCE_NAME = 0x80726D23BE27ull;
// Half-resolution 2D shrink layer (SHRINK_HALF_COLOR and its _SRGB alias).
// Keeps its native BGRA8 format; tagged so output-size routing recognizes it
// across clears, droplet/flare draws, and the Stage 13 composite.
inline constexpr std::array<uint64_t, 2> SHRINK_HALF_COLOR_NAMES = {
    0xE3841F80191Cull,
    0x9E1698F56665ull,
};
// The frame targets by name hash, in FrameTarget order.
inline constexpr std::array<uint64_t, std::tuple_size_v<FrameImageArray>> FRAME_TARGETS = {
    0x90EBFD910903ull,  // PRIMARY_COLOR_BUFFER: scene color. Post passes bind this entry's view.
    0x5DD84A404FCBull,  // DEPTH_BUFFER: the G-buffer depth. Its read-only alias has no shader view.
    0x803A4617E25Dull,  // MotionBlurCameraVelocity's target.
    0xFE772C3902FDull,  // GBUFFER_MATERIAL: object motion.
    0x7D7461002EB9ull,  // TEMPORARY_OUTPUT: the engine's copy of scene color.
};
// Engine color targets created with D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE
// so D3D12 can import them directly without per-frame D3D11 copies. Depth-stencil targets are excluded.
inline constexpr std::array<uint64_t, 9> SHAREABLE_TARGETS = {
    0x90EBFD910903ull,  // PRIMARY_COLOR_BUFFER.
    0x7D7461002EB9ull,  // TEMPORARY_OUTPUT.
    0x803A4617E25Dull,  // MotionBlurCameraVelocity's target.
    0xFE772C3902FDull,  // GBUFFER_MATERIAL (object motion).
    0x5C463FEFE090ull,  // GBUFFER_ALBEDO.
    0x93F28386EBF0ull,  // GBUFFER_NORMAL.
    0x1AF133D312A7ull,  // GBUFFER_SPECULAR.
    0x9C90786CCCFDull,  // LIGHTACC_DIFFUSE.
    0x40A26C3C74E5ull,  // LIGHTACC_SPECULAR.
};
// Each frame target's image, kept from the call that creates it until the
// engine creates it again or the device ends.
struct FrameImages {
  std::shared_mutex mutex;
  FrameImageArray images;
};
static FrameImages frame_images;
// The fog volume: 128 depth slices as a 32 x 4 grid of tiles in one image.
// The engine asks for 16 x 64 cells per slice (512 x 256). Every shader that
// reads it addresses a tile by fractions, and the vertex shader that fills it
// places cell centers by fractions too, so more cells per slice need no shader
// change; atmosphere/fog/volume.hpp widens the fixed viewport of the draw
// that fills it. Only Enhanced fog gets the larger size.
inline constexpr uint64_t FOG_VOLUME_NAME = 0xD65871AB6B08ull;
inline constexpr uint32_t FOG_VOLUME_NATIVE_WIDTH = 32u * 16u;
inline constexpr uint32_t FOG_VOLUME_NATIVE_HEIGHT = 4u * 64u;
inline constexpr uint32_t FOG_VOLUME_WIDTH = 32u * ENHANCED_FOG_CELLS;
inline constexpr uint32_t FOG_VOLUME_HEIGHT = 4u * (ENHANCED_FOG_CELLS * 9u / 16u);
// Private data on the D3D texture of an image with a scene role; it lives and dies with the texture.
inline constexpr GUID SCENE_ROLE_GUID = {
    .Data1 = 0x3E8C1D54u, .Data2 = 0x7A21u, .Data3 = 0x4F0Bu, .Data4 = {0x9C, 0x35, 0x6D, 0x1E, 0xB2, 0x40, 0x8A, 0x17}};

// Plugins whose constructors look up temporaries they keep scene color in.
inline constexpr uint8_t MOTION_BLUR = 1u;
inline constexpr uint8_t DEPTH_OF_FIELD = 2u;

// A float working image for those plugins alone. The engine lends its 8-bit
// temporaries to several plugins by name; a plugin that keeps scene color in
// one receives this image when its constructor looks that temporary up. The
// image copies the temporary's parameter and is resized with it.
struct PrivateTarget {
  uint64_t shared_name = 0u;
  uint64_t name = 0u;
  uint8_t plugins = 0u;
  uint32_t shared_handle = 0u;
  uint32_t handle = 0u;
};
// Motion blur keeps the scene in the two half-size temporaries where SSAO
// stores byte-packed depth and DoF its parameters. Its full-size mode and
// DoF's final composite keep it in the full-size temporary that rain's
// material layer fills with raw copies of the 8-bit G-buffer.
static std::array<PrivateTarget, 3> private_targets = {{
    {.shared_name = 0xB170EE7402F8ull, .name = 0x5DB5220066EDull, .plugins = MOTION_BLUR},                   // TEMPORARY_HALF_RGBA32_0.
    {.shared_name = 0x9609073845A4ull, .name = 0x67B86CEA6100ull, .plugins = MOTION_BLUR},                   // TEMPORARY_HALF_RGBA32_1.
    {.shared_name = 0x2E6254704542ull, .name = 0x1DDB85A4EE59ull, .plugins = MOTION_BLUR | DEPTH_OF_FIELD},  // TEMPORARY_FULL_RGBA32_0.
}};
// The plugin whose constructor is running on this thread.
static thread_local uint8_t constructing_plugin = 0u;
// True while HookInitialize is creating a target listed in SHAREABLE_TARGETS.
static thread_local bool creating_shareable_target = false;

using Initialize = void(__fastcall*)(void* target, const Parameter* parameter, uint32_t texture_handle);
using ReadTextureFormat = uint32_t(__fastcall*)(const Parameter* parameter);
using Lookup = uint32_t(__fastcall*)(const uint64_t* name);
using ConstructResources = void*(__fastcall*)(void* resources);
using RestoreTemporaries = void(__fastcall*)(void* dg);
using Create = uint32_t(__fastcall*)(const Parameter* parameter);
using Resize = void(__fastcall*)(uint32_t handle, int32_t width, int32_t height);
using CreateTexture2D = void*(__fastcall*)(const D3D11_TEXTURE2D_DESC* description, const D3D11_SUBRESOURCE_DATA* initial_data);

struct HookState {
  std::shared_mutex mutex;
  Initialize initialize = nullptr;
  ReadTextureFormat read_texture_format = nullptr;
  Lookup lookup = nullptr;
  ConstructResources construct_motion_blur = nullptr;
  ConstructResources construct_depth_of_field = nullptr;
  RestoreTemporaries restore_temporaries = nullptr;
  CreateTexture2D create_texture_2d = nullptr;
  // Engine functions and data these hooks use without replacing them.
  Create create = nullptr;
  Resize resize = nullptr;
  const uint8_t* const* manager = nullptr;
  size_t registrations = 0u;
  bool logged_failure = false;
};
static HookState hooks;
static std::atomic<uint32_t> calls_in_flight = 0u;
static std::atomic<bool> logged_format_mismatch = false;
static std::atomic<bool> logged_fog_volume = false;
static std::atomic<bool> logged_shareable_target = false;

struct __declspec(uuid("5C0B5B0E-6E0B-4E2B-9E0A-7C1D3B6C2F41")) DeviceState {
  bool hooks_installed = false;
};

// Detach waits for calls that entered a hook before removal.
struct CallScope {
  CallScope() { calls_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
  ~CallScope() { calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel); }
  CallScope(const CallScope&) = delete;
  CallScope& operator=(const CallScope&) = delete;
};

inline const FloatTarget* FindFloatTarget(uint64_t name) {
  const auto found = std::ranges::find(FLOAT_TARGETS, name & NAME_MASK, &FloatTarget::name);
  if (found == FLOAT_TARGETS.end()) return nullptr;
  return &*found;
}

inline void __fastcall HookInitialize(void* target, const Parameter* parameter, uint32_t texture_handle) {
  const CallScope scope;
  const uint64_t target_name = parameter->name & NAME_MASK;
  const auto* float_target = FindFloatTarget(target_name);
  const auto frame_target = std::ranges::find(FRAME_TARGETS, target_name);
  const bool is_exposure_source = target_name == EXPOSURE_SOURCE_NAME;
  const bool is_shrink_half_color = std::ranges::find(SHRINK_HALF_COLOR_NAMES, target_name) != SHRINK_HALF_COLOR_NAMES.end();
  const bool is_shareable = shareable_targets_enabled.load(std::memory_order_acquire)
                            && std::ranges::find(SHAREABLE_TARGETS, target_name) != SHAREABLE_TARGETS.end();
  // A private image already asks for the float code; it still gets its tags below.
  const bool is_float = float_target != nullptr && (parameter->format_code == BGRA8_CODE || parameter->format_code == FLOAT_CODE);
  const bool is_fog_volume = target_name == FOG_VOLUME_NAME;
  const bool native_fog_volume = is_fog_volume && parameter->width == FOG_VOLUME_NATIVE_WIDTH && parameter->height == FOG_VOLUME_NATIVE_HEIGHT;
  const bool enlarges_fog_volume = !is_float && native_fog_volume && enlarge_fog_volume.load(std::memory_order_acquire);
  const bool previous_shareable = creating_shareable_target;
  creating_shareable_target = is_shareable;
  if (is_float) {
    // Callers reuse one parameter for several targets, and the manager compares
    // its stored copy when a name is created twice. Only this call sees the
    // float code; an _SRGB alias entry is listed too, so both sides match.
    Parameter float_parameter = *parameter;
    float_parameter.format_code = FLOAT_CODE;
    hooks.initialize(target, &float_parameter, texture_handle);
  } else if (enlarges_fog_volume) {
    // Only this call sees the larger size, like the float code above.
    Parameter larger_parameter = *parameter;
    larger_parameter.width = FOG_VOLUME_WIDTH;
    larger_parameter.height = FOG_VOLUME_HEIGHT;
    hooks.initialize(target, &larger_parameter, texture_handle);
  } else {
    hooks.initialize(target, parameter, texture_handle);
  }
  creating_shareable_target = previous_shareable;
  if (is_fog_volume) {
    fog_volume_cells.store((enlarges_fog_volume ? FOG_VOLUME_WIDTH : parameter->width) / 32u, std::memory_order_release);
  }
  if (is_fog_volume && !logged_fog_volume.exchange(true, std::memory_order_acq_rel)) {
    if (enlarges_fog_volume) {
      reshade::log::message(reshade::log::level::info, "MgsvTargets: fog volume created with 240 x 135 cells per slice.");
    } else if (native_fog_volume) {
      reshade::log::message(reshade::log::level::info, "MgsvTargets: fog volume enlargement disabled; keeping 16 x 64 cells per slice.");
    } else {
      reshade::log::message(reshade::log::level::warning, "MgsvTargets: the engine's fog volume is not the expected 512 x 256 image; it keeps its size.");
    }
  }
  if (!is_float && frame_target == FRAME_TARGETS.end() && !is_exposure_source && !is_shrink_half_color && !is_shareable) return;

  // RenderTargetDx11 keeps engine ("gn") texture and shader view objects, which
  // hold the D3D11 resource and view.
  const auto* texture = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(target) + Value(Field::RENDER_TARGET_TEXTURE));
  if (texture == nullptr) return;
  auto* resource = *reinterpret_cast<ID3D11Resource* const*>(texture + Value(Field::TEXTURE_RESOURCE));
  Microsoft::WRL::ComPtr<ID3D11Texture2D> created;
  if (resource == nullptr || FAILED(resource->QueryInterface(IID_PPV_ARGS(&created)))) return;
  if (frame_target != FRAME_TARGETS.end()) {
    const auto* shader_view = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(target) + Value(Field::RENDER_TARGET_SHADER_VIEW));
    const std::unique_lock lock(frame_images.mutex);
    frame_images.images[static_cast<size_t>(frame_target - FRAME_TARGETS.begin())] = {
        .texture = created,
        .shader_view = (shader_view != nullptr ? *reinterpret_cast<ID3D11ShaderResourceView* const*>(shader_view + Value(Field::SHADER_VIEW_OBJECT)) : nullptr),
    };
  }
  if (is_exposure_source) {
    resource->SetPrivateData(SCENE_ROLE_GUID, sizeof(EXPOSURE_SOURCE), &EXPOSURE_SOURCE);
  }
  if (is_shrink_half_color) {
    resource->SetPrivateData(SCENE_ROLE_GUID, sizeof(SHRINK_HALF_COLOR), &SHRINK_HALF_COLOR);
  }
  if (is_shareable || is_float) {
    D3D11_TEXTURE2D_DESC description = {};
    created->GetDesc(&description);
    if (is_shareable
        && (description.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) != 0u
        && (description.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) == 0u) {
      shareable_targets_created.fetch_add(1u, std::memory_order_relaxed);
      if (!logged_shareable_target.exchange(true, std::memory_order_acq_rel)) {
        reshade::log::message(reshade::log::level::info, "MgsvTargets: engine color targets created shareable with NT handles.");
      }
    }
    if (!is_float) return;
    if (description.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
      if (!logged_format_mismatch.exchange(true, std::memory_order_acq_rel)) {
        reshade::log::message(reshade::log::level::error, "MgsvTargets: a float render target was created with another format.");
      }
      return;
    }
    if (float_target->scene_role != 0u) {
      resource->SetPrivateData(SCENE_ROLE_GUID, sizeof(float_target->scene_role), &float_target->scene_role);
    }
    if (float_target->is_bloom_image) {
      resource->SetPrivateData(BLOOM_IMAGE_GUID, sizeof(BLOOM_IMAGE_NEW), &BLOOM_IMAGE_NEW);
    }
  }
}

inline void* __fastcall HookCreateTexture2D(const D3D11_TEXTURE2D_DESC* description, const D3D11_SUBRESOURCE_DATA* initial_data) {
  const CallScope scope;
  if (creating_shareable_target && description != nullptr
      && description->Usage == D3D11_USAGE_DEFAULT
      && description->SampleDesc.Count == 1u
      && description->ArraySize == 1u
      && description->CPUAccessFlags == 0u
      && (description->BindFlags & D3D11_BIND_DEPTH_STENCIL) == 0u
      && (description->MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) == 0u) {
    bool supported_format = false;
    switch (description->Format) {
      case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      case DXGI_FORMAT_R10G10B10A2_TYPELESS:
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R16G16B16A16_TYPELESS:
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
        supported_format = true;
        break;
      default:
        break;
    }
    if (supported_format) {
      D3D11_TEXTURE2D_DESC shared = *description;
      shared.MiscFlags |= D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
      if (void* created = hooks.create_texture_2d(&shared, initial_data); created != nullptr) return created;
    }
  }
  return hooks.create_texture_2d(description, initial_data);
}

inline uint32_t __fastcall HookReadTextureFormat(const Parameter* parameter) {
  const CallScope scope;
  // Code 6 alone gives a typeless texture. Reconstruction, the D3D12 bridge
  // and post-processing identify scene images by the typed float format.
  if (parameter->format_code == FLOAT_CODE && FindFloatTarget(parameter->name) != nullptr) return DXGI_FORMAT_R16G16B16A16_FLOAT;
  return hooks.read_texture_format(parameter);
}

// The parameter the manager stores for a live render target handle. The
// manager keeps one entry per target; a handle holds its entry's index in the
// high bits and its type in the low bits.
inline const Parameter* ReadStoredParameter(uint32_t handle) {
  const auto* entries = *reinterpret_cast<const uint8_t* const*>(*hooks.manager + Value(Field::RESOURCE_MANAGER_ENTRIES));
  const size_t index = handle >> Value(Field::HANDLE_INDEX_SHIFT);
  return reinterpret_cast<const Parameter*>(entries + (index * Value(Field::RESOURCE_ENTRY_SIZE)) + Value(Field::RESOURCE_ENTRY_PARAMETER));
}

// The engine also calls this lookup on several threads while recording draws,
// so any call outside a hooked constructor passes straight through. The
// constructor's hook already holds the CallScope for the rest of this path.
inline uint32_t __fastcall HookLookup(const uint64_t* name) {
  if (constructing_plugin == 0u) return hooks.lookup(name);
  const uint32_t shared = hooks.lookup(name);
  if ((shared & Value(Field::HANDLE_TYPE_MASK)) != Value(Field::HANDLE_TYPE_RENDER_TARGET)) return shared;
  const auto target = std::ranges::find_if(private_targets, [shared_name = *name & NAME_MASK](const PrivateTarget& candidate) {
    return candidate.shared_name == shared_name && (candidate.plugins & constructing_plugin) != 0u;
  });
  if (target == private_targets.end()) return shared;
  if (target->handle == 0u) {
    Parameter parameter = *ReadStoredParameter(shared);
    parameter.name = target->name;
    parameter.format_code = FLOAT_CODE;
    target->shared_handle = shared;
    target->handle = hooks.create(&parameter);
    if (target->handle == 0u) {
      reshade::log::message(reshade::log::level::error, "MgsvTargets: could not create a private scene image; its plugin keeps the 8-bit temporary.");
      return shared;
    }
  }
  return target->handle;
}

// Gives one plugin's constructor its private images for the lookups it makes.
template <ConstructResources HookState::* original, uint8_t plugin>
void* __fastcall HookConstructResources(void* resources) {
  const CallScope scope;
  constructing_plugin = plugin;
  auto* constructed = (hooks.*original)(resources);
  constructing_plugin = 0u;
  return constructed;
}

inline void __fastcall HookRestoreTemporaries(void* dg) {
  const CallScope scope;
  hooks.restore_temporaries(dg);
  for (const auto& target : private_targets) {
    if (target.handle == 0u) continue;
    const auto* shared = ReadStoredParameter(target.shared_handle);
    hooks.resize(target.handle, static_cast<int32_t>(shared->width), static_cast<int32_t>(shared->height));
  }
}

// The replaced functions, for installing and removing them together.
inline auto HookedFunctions() {
  return std::array{
      renodx::utils::detour::Function(&hooks.initialize, HookInitialize),
      renodx::utils::detour::Function(&hooks.read_texture_format, HookReadTextureFormat),
      renodx::utils::detour::Function(&hooks.lookup, HookLookup),
      renodx::utils::detour::Function(&hooks.construct_motion_blur, HookConstructResources<&HookState::construct_motion_blur, MOTION_BLUR>),
      renodx::utils::detour::Function(&hooks.construct_depth_of_field, HookConstructResources<&HookState::construct_depth_of_field, DEPTH_OF_FIELD>),
      renodx::utils::detour::Function(&hooks.restore_temporaries, HookRestoreTemporaries),
      renodx::utils::detour::Function(&hooks.create_texture_2d, HookCreateTexture2D),
  };
}

}  // namespace internal

// The scene role of an engine texture that has one, otherwise 0.
inline uint8_t ReadSceneRole(ID3D11Resource* resource) {
  uint8_t role = 0u;
  UINT size = sizeof(role);
  if (resource == nullptr || FAILED(resource->GetPrivateData(internal::SCENE_ROLE_GUID, &size, &role)) || size != sizeof(role)) return 0u;
  return role;
}

// The engine's current frame images, indexed by FrameTarget. An image is empty
// until the engine has created it under these hooks.
inline FrameImageArray ReadFrameImages() {
  const std::shared_lock lock(internal::frame_images.mutex);
  return internal::frame_images.images;
}

// Call before the engine creates its render targets, and balance each
// successful call with Detach. Targets that already exist stay 8-bit until the
// engine recreates them.
inline bool Install() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.registrations != 0u) {
    ++internal::hooks.registrations;
    return true;
  }
  const auto fail = [](const char* message) {
    if (!internal::hooks.logged_failure) {
      reshade::log::message(reshade::log::level::error, message);
      internal::hooks.logged_failure = true;
    }
    return false;
  };
  if (!engine::Verified(REQUIREMENT)) {
    return fail("MgsvTargets: the render target creation entries or structure fields did not verify; render targets stay 8-bit and HDR output will be wrong.");
  }
  std::array<wchar_t, 8> env_value = {};
  if (GetEnvironmentVariableW(L"RENODX_MGSV_SHAREABLE_TARGETS", env_value.data(), static_cast<DWORD>(env_value.size())) != 0u && env_value[0] == L'0') {
    shareable_targets_enabled.store(false, std::memory_order_release);
    reshade::log::message(reshade::log::level::info, "MgsvTargets: shareable engine render targets disabled by RENODX_MGSV_SHAREABLE_TARGETS=0.");
  }
  if (GetEnvironmentVariableW(L"RENODX_MGSV_ENLARGE_FOG_VOLUME", env_value.data(), static_cast<DWORD>(env_value.size())) != 0u && env_value[0] == L'0') {
    enlarge_fog_volume.store(false, std::memory_order_release);
    reshade::log::message(reshade::log::level::info, "MgsvTargets: enlarged fog volume disabled by RENODX_MGSV_ENLARGE_FOG_VOLUME=0.");
  }
  internal::hooks.initialize = reinterpret_cast<internal::Initialize>(engine::Address(engine::Entry::RENDER_TARGET_INITIALIZE));
  internal::hooks.read_texture_format = reinterpret_cast<internal::ReadTextureFormat>(engine::Address(engine::Entry::GET_BUFFER_FORMAT_FROM_PARAMETER));
  internal::hooks.lookup = reinterpret_cast<internal::Lookup>(engine::Address(engine::Entry::RESIDENT_RESOURCE_GET_HANDLE));
  internal::hooks.construct_motion_blur = reinterpret_cast<internal::ConstructResources>(engine::Address(engine::Entry::MOTION_BLUR_WORK_BUFFER_CONSTRUCTOR));
  internal::hooks.construct_depth_of_field = reinterpret_cast<internal::ConstructResources>(engine::Address(engine::Entry::DEPTH_OF_FIELD_RESOURCES_CONSTRUCTOR));
  internal::hooks.restore_temporaries = reinterpret_cast<internal::RestoreTemporaries>(engine::Address(engine::Entry::RESTORE_TEMPORARY_RENDER_TARGET));
  internal::hooks.create_texture_2d = reinterpret_cast<internal::CreateTexture2D>(engine::Address(engine::Entry::TEXTURE_2D_CREATE));
  internal::hooks.create = reinterpret_cast<internal::Create>(engine::Address(engine::Entry::RENDER_TARGET_CREATE_RESOURCE));
  internal::hooks.resize = reinterpret_cast<internal::Resize>(engine::Address(engine::Entry::RENDER_TARGET_RESTORE_WITH_RESIZE));
  internal::hooks.manager = reinterpret_cast<const uint8_t* const*>(engine::Address(engine::Entry::RENDER_TARGET_MANAGER));
  try {
    renodx::utils::detour::Install(internal::HookedFunctions());
  } catch (const std::system_error&) {
    return fail("MgsvTargets: render target hook installation failed; render targets stay 8-bit and HDR output will be wrong.");
  }
  internal::hooks.registrations = 1u;
  internal::hooks.logged_failure = false;
  const auto* manager = *internal::hooks.manager;
  if (manager != nullptr && *reinterpret_cast<const uint32_t*>(manager + Value(Field::RESOURCE_MANAGER_USED)) != 0u) {
    reshade::log::message(reshade::log::level::warning, "MgsvTargets: installed after the engine created its render targets; restart the game to create them as float.");
  } else {
    reshade::log::message(reshade::log::level::info, "MgsvTargets: installed render target creation hooks.");
  }
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.registrations == 0u) return true;
  if (internal::hooks.registrations > 1u) {
    --internal::hooks.registrations;
    return true;
  }
  try {
    renodx::utils::detour::Uninstall(internal::HookedFunctions());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvTargets: render target hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  // The private images end with the engine's targets when the device does.
  for (auto& target : internal::private_targets) {
    target.shared_handle = 0u;
    target.handle = 0u;
  }
  {
    const std::unique_lock images_lock(internal::frame_images.mutex);
    internal::frame_images.images = {};
  }
  shareable_targets_created.store(0u, std::memory_order_release);
  internal::hooks.registrations = 0u;
  return true;
}

// The game's device is created before the engine's first render target, and
// this event runs inside that creation call.
inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  device->create_private_data<internal::DeviceState>()->hooks_installed = Install();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  if (const auto* state = device->get_private_data<internal::DeviceState>(); state != nullptr && state->hooks_installed) {
    Detach();
  }
  device->destroy_private_data<internal::DeviceState>();
}

}  // namespace mgsv::engine::render_targets

#endif  // RENODX_GAMES_MGSV_ENGINE_RENDER_TARGETS_HPP_
