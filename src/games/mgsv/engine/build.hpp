// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_BUILD_HPP_
#define RENODX_GAMES_MGSV_ENGINE_BUILD_HPP_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// Everything the mod relies on at a fixed place in the game's executable, and
// every engine structure layout it reads. No other file holds an address, a
// structure offset or the bytes expected in the game's code; features ask
// engine/image.hpp for an entry and engine::Value for a field by name. Game
// updates do not change the renderer, but a rebuilt executable moves its code,
// so every entry keeps the bytes that identify it, every reference between
// entries is checked, and every field is checked in an instruction that uses it.
namespace mgsv::engine {

// The executable the entries were read from, built 2026-07-07.
inline constexpr uint32_t IMAGE_TIMESTAMP = 0x6A4CB898u;
inline constexpr uint32_t IMAGE_SIZE = 0xA01D000u;

enum class Entry : uint8_t {
  // The startup check for hooked graphics functions (engine/module_check.hpp).
  DG_CHECK_MODULE_HOOK,

  // Renderer, view and command-list lifetimes (engine/views.hpp).
  RENDER_BUILD_RENDERING,
  DG_INIT_RENDER,
  DG_INIT_VIEWPORT,
  DG_END_VIEWPORT,
  DG_BRANCH,
  COMMAND_BUFFER_BRANCH,
  COMMAND_BUFFER_CONSTRUCTOR,
  COMMAND_BUFFER_DESTRUCTOR,
  ALLOCATE_COMMAND_LIST_NODE,
  COMMAND_LIST_NODE_BEGIN_RECORD,
  COMMAND_LIST_NODE_END_RECORD,
  VIEWPORT_DESTRUCTOR,
  RENDER_DESTRUCTOR,
  RENDER_UPDATE_VIEWPORT_LIST,
  DEPTH_OF_FIELD_MAIN_EXEC,
  GET_MAIN_VIEWPORT,

  // Render target creation (engine/render_targets.hpp).
  RENDER_TARGET_INITIALIZE,
  GET_BUFFER_FORMAT_FROM_PARAMETER,
  RESIDENT_RESOURCE_GET_HANDLE,
  MOTION_BLUR_WORK_BUFFER_CONSTRUCTOR,
  DEPTH_OF_FIELD_RESOURCES_CONSTRUCTOR,
  RESTORE_TEMPORARY_RENDER_TARGET,
  RENDER_TARGET_CREATE_RESOURCE,
  RENDER_TARGET_RESTORE_WITH_RESIZE,
  RENDER_TARGET_MANAGER,
  TEXTURE_2D_CREATE,

  // Motion vectors (engine/motion_vectors.hpp).
  DEFERRED_GEOMETRY_POST_EXEC,
  DG_END_SCREEN_SPACE_VELOCITY,

  // Start of post-processing (engine/post_filter.hpp).
  DG_START_POST_FILTER,

  // The FXAA pass (engine/fxaa.hpp).
  FXAA_MAIN_EXEC,

  // Local lights and their constants (engine/local_lights.hpp).
  LOCAL_LIGHT_MAIN_EXEC,
  COMMAND_BUFFER_SET_VECTOR,
  SHADOW_CONSTANT_REGISTER_SET_VECTOR,
  SHADOW_CONSTANT_REGISTER_FLUSH,

  // The light being drawn, for its clipping box (engine/local_lights.hpp).
  POINT_LIGHT_DRAW,
  SPOT_LIGHT_DRAW,

  // The sun's and moon's direction (engine/sun_steps.hpp).
  DIRECTIONAL_LIGHT_UPDATE_DIRECTION,

  // The reach of the sun's and moon's cascades (engine/shadow_range.hpp).
  DIRECTIONAL_LIGHT_SET_SHADOW_RANGE,
  WEATHER_CLIMATE_UPDATE,
  SHADOW_SET_RANGE_LIMIT,

  // Level of detail and the distances objects show at
  // (engine/level_of_detail.hpp).
  VIEWPORT_CALC_LOD_PARAMETER,
  VIEWPORT_GET_DRAW_LOD_PARAMETER,
  VIEWPORT_GET_MODEL_LOD_PARAMETER,
  VIEWPORT_GET_SHADOW_LOD_PARAMETER,
  VIEWPORT_GET_REJECT_WIDTH,
  LOD_REJECTION_WIDTH,
  MODEL_MAIN_EXEC,
  MODEL_REJECTION_BIAS,
  CLONE_MAIN_EXEC,
  CLONE_REJECTION_BIAS,
  TREE_GET_MAX_LOD_LENGTH,
  TREE_LOD_LENGTH_SCALE,
  REQUEST_SELECT_LOCAL_LIGHT_ON_JOB,
  LOCAL_LIGHT_GET_REJECTION_BIAS,
  LOCAL_LIGHT_REJECTION_BIAS,

  // Render size, and depth of field at output size
  // (reconstruction/resolution.hpp).
  DG_START,
  DEPTH_OF_FIELD_DRAW,
  DEPTH_OF_FIELD_SET_RENDER_AREA,
  DEPTH_OF_FIELD_DRAW_SPRITE_SUB,
  DEPTH_OF_FIELD_NEAR_RADIUS_CAP,
  DEPTH_OF_FIELD_SCATTER_SCALE,
  DEPTH_OF_FIELD_REFERENCE_WIDTH,
  DEPTH_OF_FIELD_SETTINGS_ENABLE_FILTER,
  DEPTH_OF_FIELD_SETTINGS_QUALITY_TYPE,

  // Projection jitter (reconstruction/projection_jitter.hpp).
  FORWARD_RENDERING_PRE_EXEC,
  REQUEST_DRAW_ALL_LOCAL_LIGHT_ON_JOB,
  LOCAL_LIGHT_REQUEST_SLOT,
  LOCAL_LIGHT_REQUEST_RETURN,
  LOCAL_LIGHT_VIEWPORT_COPY,
  CONSTANT_BUFFER_MAP_DATA,
  COMMAND_BUFFER_FLUSH_RENDER_RESOURCE,
  COMMAND_BUFFER_FLUSH_CONSTANT_REGISTER,
  MODEL_FLUSH_RENDER_RESOURCE_CALL,
  MODEL_CONSTANT_UPLOAD_RETURN,
  SCATTER_UPLOAD_RETURN,
  PROJECTION_COMMIT,
  RENDER_SET_VIEW_RETURN,
  SHADER_MANAGER_SET_VIEW_MATRIX,
  SHADER_MANAGER,
  DEFERRED_GEOMETRY_SET_VIEW_RETURN,
  MODEL_SET_VIEW_RETURN,
  ALPHA_MODEL_SET_VIEW_RETURN,
  OVERLAY_MODEL_SET_VIEW_RETURN,
  NEW_THERMOGRAPHY_SET_VIEW_RETURN,
  THERMOGRAPHY_SET_VIEW_RETURN,
  SUN_LIGHT_DRAW,
  DRAW_SHADOW_BOX,
  SUN_SHADOW_BOX_RETURN,
  SPHERICAL_HARMONICS_CALCULATE_LIGHT_VOLUME,
  SPHERICAL_HARMONICS_LIGHT_VOLUME_RETURN,
  SPHERICAL_HARMONICS_REGISTER_DRAW_ON_JOB,
  SPHERICAL_HARMONICS_SET_OUTPUT,
  SPHERICAL_HARMONICS_SET_OUTPUT_RETURN,
  SPHERICAL_HARMONICS_VOLUME_VERTEX_COUNTS,
  SKY_CALC_SHADER_PARAMETERS,
  SKY_PARAMETERS_RETURN,
  // The sky's state (engine/sky_state.hpp): the context hook, the getter whose
  // read of the context checks the cloudiness offset, the three setter hooks,
  // the hook that reads the sun's and moon's light color, the hook that gives
  // the light's deferred pass its share of that color, the two that give it to
  // models and particles drawn forward, the hook on the ambient light found
  // for those, and the hook that reads the fog's exposure. The last two weather
  // setters' bytes run to their stores, which tell them from their siblings;
  // the light color update's run to its store of the color at the controller's
  // start, which the hook reads.
  SKY_DRAW_CONTEXT_PARAMETERS,
  SKY_DRAW_CONTEXT_PARAMETERS_RETURN,
  SKY_RAYLEIGH_HEIGHT,
  SKY_COLOR_SUN_SCALE_SET,
  SKY_CLOUDINESS_SET,
  SKY_LIGHT_SUN_SCALE_SET,
  DIRECTIONAL_LIGHT_UPDATE_COLOR,
  DIRECTIONAL_LIGHT_DEFERRED_PARAMETERS,
  DIRECTIONAL_LIGHT_FORWARD_PARAMETERS,
  DIRECTIONAL_LIGHT_PRIMITIVE_PARAMETERS,
  APPROXIMATED_LIGHT_SET_SEARCH_RESULT,
  FOG_EXTERNAL_PARAMETERS,
  // The loaded location, for the sky's aerosols: the script variables'
  // getter, whose load leads to the variables.
  SCRIPT_VARS_GET,
  SCRIPT_VARS,
  TERRAIN_DECAL_DRAW_ON_JOB,
  TERRAIN_DECAL_SET_INPUT,
  TERRAIN_DECAL_SET_INPUT_RETURN,
  // The scroll of the river materials' textures, and the rain
  // (engine/river_scroll.hpp).
  RIVER_SCROLL_UPDATE,
  WEATHER_RAIN_STRENGTH,
  // The materials of particles (engine/particle_materials.hpp).
  FX_SELF_LIT_SETUP_MATERIAL,
  FX_CONSTANT_SETUP_MATERIAL,
  FX_LIQUID_SETUP_MATERIAL,
  FX_GET_SHADER_POOL,
  FX_CREATE_TEXTURE_OBJECT,
  FX_MATERIAL_BIND_SHADER,
  FX_MATERIAL_BIND_PARAMETER,
  // The 2D object being drawn and the screen fade's object (engine/draw_2d.hpp).
  DRAW_2D_RENDERER_DRAW_OBJECT,
  FADE_IO_GET_INSTANCE,
  FADE_IO_SINGLETON,
  // The main loop's frame stages, for NVIDIA Reflex (engine/game_frame.hpp).
  GAME_FRAME_ENTER_FRAME,
  RENDER_BUILD_RENDERING_ALL,
  DG_KICK,

  // Unified engine cut and frame state (engine/frame_state.hpp).
  VIEWPORT_COMPUTE_PERSPECTIVE_PROJECTION,
  CAMERA_SELECTOR_ACT,
  CAMERA_SELECTOR_GET_LATEST_ACTIVE_CAMERA,
  GAME_STATUS_CHECK,
  GAME_STATUS_TABLE,
  PAUSE_SYSTEM_GET,
  PAUSE_SYSTEM,
  PAUSE_SYSTEM_REBUILD,
  FADE_IO_UPDATE,

  // Post-scene exposure (engine/exposure.hpp).
  VIEWPORT_GET_EXPOSURE_PARAM,
  BUILD_RENDERING_EXPOSURE_RETURN,

  // Read only to verify structure fields; never hooked.
  SHADOW_CONSTANT_REGISTER_DUPLICATE,
  RENDER_INFO_RESIZE_SWAP_CHAIN,
  SWAP_CHAIN_PRESENT,
  SHADER_RESOURCE_VIEW_CREATE,
  LIGHT_HAS_CLIPPING_BOUND,
  LIGHT_SET_CLIPPING_BOUND,
  SEND_LOCATION_AND_MISSION_CODE,
  FADE_IO_DESTRUCTOR,
  FX_SET_NODE_DATA,

  COUNT,
};
inline constexpr size_t ENTRY_COUNT = static_cast<size_t>(Entry::COUNT);

struct EntryInfo {
  Entry entry = Entry::COUNT;
  // The engine's name where the community decompile has one, otherwise
  // the containing function and what the entry is inside it.
  std::string_view name;
  // Address in the known build, relative to the executable's base.
  uint32_t rva = 0u;
  // The expected bytes start this far before the address: a return address is
  // identified by the call that precedes it.
  uint32_t bytes_before = 0u;
  // Hexadecimal bytes; ?? marks a byte that moves with the code, such as a
  // call target. Empty when a reference from another entry identifies it.
  std::string_view bytes;
};

inline constexpr std::array<EntryInfo, ENTRY_COUNT> ENTRIES = {{
    // The startup check for hooked graphics functions (engine/module_check.hpp).
    {.entry = Entry::DG_CHECK_MODULE_HOOK, .name = "fox::gr::dg::CheckModuleHook", .rva = 0x2B9BA0u, .bytes = "40 53 48 81 EC 60 04 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 40 04 00 00"},

    // Renderer, view and command-list lifetimes (engine/views.hpp).
    {.entry = Entry::RENDER_BUILD_RENDERING, .name = "fox::gr::Render::buildRendering", .rva = 0x1BEEC0u, .bytes = "40 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24"},
    {.entry = Entry::DG_INIT_RENDER, .name = "fox::gr::dg::DgDx11::InitRender", .rva = 0x2496A0u, .bytes = "40 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24"},
    {.entry = Entry::DG_INIT_VIEWPORT, .name = "fox::gr::dg::DgDx11::InitViewport", .rva = 0x249BE0u, .bytes = "40 55 56 57 41 56 41 57 48 81 EC 80 00 00 00 48"},
    {.entry = Entry::DG_END_VIEWPORT, .name = "fox::gr::dg::DgDx11::EndViewport", .rva = 0x247EB0u, .bytes = "40 53 55 56 41 56 41 57 48 81 EC 80 00 00 00 48"},
    {.entry = Entry::DG_BRANCH, .name = "fox::gr::dg::DgDx11::Branch", .rva = 0x2C5220u, .bytes = "48 89 5C 24 10 57 48 83 EC 20 F6 81 58 01 00 00"},
    {.entry = Entry::COMMAND_BUFFER_BRANCH, .name = "fox::gr::dg::CommandBuffer::Branch", .rva = 0x2D6F50u, .bytes = "48 89 5C 24 10 57 48 83 EC 20 F6 41 10 01 48"},
    {.entry = Entry::COMMAND_BUFFER_CONSTRUCTOR, .name = "fox::gr::dg::CommandBuffer::CommandBuffer", .rva = 0x2D6B80u, .bytes = "48 8B C4 57 48 83 EC 60 48 C7 40 C0 FE FF FF FF"},
    {.entry = Entry::COMMAND_BUFFER_DESTRUCTOR, .name = "fox::gr::dg::CommandBuffer::~CommandBuffer", .rva = 0x2D6E80u, .bytes = "48 89 4C 24 08 53 48 83 EC 30 48 C7 44 24 20 FE"},
    {.entry = Entry::ALLOCATE_COMMAND_LIST_NODE, .name = "fox::gr::dg::allocateCommandListNode", .rva = 0x2C8130u, .bytes = "48 89 5C 24 20 57 48 83 EC 20 8B 41 20 48 89 74"},
    {.entry = Entry::COMMAND_LIST_NODE_BEGIN_RECORD, .name = "fox::gr::dg::CommandListNode::BeginRecord", .rva = 0x2C7C30u, .bytes = "83 61 18 FE 48 8B C2 48 8B 51 10 48 8B C8 E9 2D"},
    {.entry = Entry::COMMAND_LIST_NODE_END_RECORD, .name = "fox::gr::dg::CommandListNode::EndRecord", .rva = 0x2C7D70u, .bytes = "40 53 48 83 EC 20 48 8B D9 48 8B CA E8 FF CA 72"},
    {.entry = Entry::VIEWPORT_DESTRUCTOR, .name = "fox::gr::Viewport::~Viewport", .rva = 0x1B8600u, .bytes = "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE"},
    {.entry = Entry::RENDER_DESTRUCTOR, .name = "fox::gr::Render::~Render", .rva = 0x1BCA60u, .bytes = "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE"},
    {.entry = Entry::RENDER_UPDATE_VIEWPORT_LIST, .name = "fox::gr::Render::UpdateViewportList", .rva = 0x1BEA90u, .bytes = "48 8B C4 55 57 41 56 48 8B EC 48 83 EC 60 48 C7"},
    {.entry = Entry::DEPTH_OF_FIELD_MAIN_EXEC, .name = "fox::gr::PluginDepthOfField::MainExec", .rva = 0x1DD1F0u, .bytes = "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30"},
    {.entry = Entry::GET_MAIN_VIEWPORT, .name = "tpp::ef::Utility::GetMainViewport", .rva = 0x6AD870u, .bytes = "48 8B 05 09 3A 53 02 C3"},

    // Render target creation (engine/render_targets.hpp).
    {.entry = Entry::RENDER_TARGET_INITIALIZE, .name = "fox::gr::dg::RenderTargetDx11::Initialize", .rva = 0x2B2F90u, .bytes = "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC F0 00 00 00"},
    {.entry = Entry::GET_BUFFER_FORMAT_FROM_PARAMETER, .name = "fox::gr::dg::GetBufferFormatFromParameter", .rva = 0x2B29D0u, .bytes = "48 63 41 14 83 F8 0D 77 49"},
    {.entry = Entry::RESIDENT_RESOURCE_GET_HANDLE, .name = "fox::gr::dg::ResidentResourceManager::GetResourceHandle", .rva = 0x23BBE0u, .bytes = "48 8B D1 48 8B 0D"},
    {.entry = Entry::MOTION_BLUR_WORK_BUFFER_CONSTRUCTOR, .name = "fox::gr::WorkBuffer::WorkBuffer", .rva = 0x2C2E10u, .bytes = "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 74 24 20 55 48 8D 6C 24 A9 48 81 EC B0 00 00 00"},
    {.entry = Entry::DEPTH_OF_FIELD_RESOURCES_CONSTRUCTOR, .name = "fox::gr::dg::DgResources::DgResources", .rva = 0x2EFE50u, .bytes = "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 08 FE FF FF 48 81 EC D0 02 00 00"},
    {.entry = Entry::RESTORE_TEMPORARY_RENDER_TARGET, .name = "fox::gr::dg::restoreTemporaryRenderTarget", .rva = 0x27D330u, .bytes = "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 48 8B D9 FF 90 F8 04 00 00"},
    {.entry = Entry::RENDER_TARGET_CREATE_RESOURCE, .name = "fox::gr::dg::RenderTargetManager::CreateResource", .rva = 0x242620u, .bytes = "48 8B C4 55 56 57 41 56 41 57 48 83 EC 40 48 C7 40 B8 FE FF FF FF 48 89 58 18 4C 8B F1 48 8B 35"},
    {.entry = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .name = "fox::gr::dg::RenderTargetManager::RestoreHandleWithResize", .rva = 0x242AC0u, .bytes = "40 53 48 83 EC 60 4C 8B 0D"},
    {.entry = Entry::RENDER_TARGET_MANAGER, .name = "fox::gr::ResourceManagerBase<RenderTargetResource>::m_instance", .rva = 0x2B73428u},
    {.entry = Entry::TEXTURE_2D_CREATE, .name = "gn::texture2d::Create", .rva = 0x19F5200u, .bytes = "48 89 5C 24 10 56 48 83 EC 20 48 8B DA 48 8B F1 E8 ?? ?? ?? ?? 4C 8B 10 4C 8D 4C 24 40 4C 8B C3 48 8B D6 48 8B C8 41 FF 52 28"},

    // Motion vectors (engine/motion_vectors.hpp).
    {.entry = Entry::DEFERRED_GEOMETRY_POST_EXEC, .name = "fox::gr::PluginDeferredGeometry::PostExec", .rva = 0x1C54D0u, .bytes = "48 8B C4 53 55 56 57 41 56 48 81 EC 40 01 00 00 48 C7 44 24 40 FE FF FF FF"},
    {.entry = Entry::DG_END_SCREEN_SPACE_VELOCITY, .name = "fox::gr::dg::DgDx11::EndScreenSpaceVelocity", .rva = 0x2BF7A0u, .bytes = "40 53 48 83 EC 20 48 8B D9 48 8B 0D 10 49 8D 02"},

    // Start of post-processing (engine/post_filter.hpp).
    {.entry = Entry::DG_START_POST_FILTER, .name = "fox::gr::dg::DgDx11::StartPostFilter", .rva = 0x2C2D90u, .bytes = "48 89 5C 24 10 57 48 83 EC 40 48 8B 05"},

    // The FXAA pass (engine/fxaa.hpp).
    {.entry = Entry::FXAA_MAIN_EXEC, .name = "fox::gr::PluginFxaa::MainExec", .rva = 0x2155A0u, .bytes = "49 8B 80 70 05 00 00 8B 90 00 01 00 00 C1 EA 07 F6 C2 01 74 17 83 3D ?? ?? ?? ?? 00"},

    // Local lights and their constants (engine/local_lights.hpp).
    {.entry = Entry::LOCAL_LIGHT_MAIN_EXEC, .name = "fox::gr::PluginLocalLight::MainExec", .rva = 0x20AA00u, .bytes = "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 18 FF FF FF 48 81 EC B0 01 00 00"},
    {.entry = Entry::COMMAND_BUFFER_SET_VECTOR, .name = "fox::gr::dg::CommandBuffer::SetVector", .rva = 0x2D8B70u, .bytes = "48 83 EC 38 48 8B 49 28 4D 8B D0 8B C2 C1 F8 04"},
    {.entry = Entry::SHADOW_CONSTANT_REGISTER_SET_VECTOR, .name = "fox::gr::dg::ShadowConstantRegister::SetVector", .rva = 0x2C5F30u, .bytes = "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 BB 01 00 00 00"},
    {.entry = Entry::SHADOW_CONSTANT_REGISTER_FLUSH, .name = "fox::gr::dg::ShadowConstantRegister::Flush", .rva = 0x2C5A10u, .bytes = "48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 81 EC B0 00 00 00 8B 81 14 01 00 00"},

    // The light being drawn, for its clipping box (engine/local_lights.hpp).
    {.entry = Entry::POINT_LIGHT_DRAW, .name = "fox::gr::dg::plugins::PointLightRenderer::Draw", .rva = 0x2F9D00u, .bytes = "40 55 56 57 41 56 41 57 B8 B0 1A 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 8D 6C 24 40"},
    {.entry = Entry::SPOT_LIGHT_DRAW, .name = "fox::gr::dg::plugins::SpotLightRenderer::Draw", .rva = 0x2FA0B0u, .bytes = "40 55 56 57 41 56 41 57 B8 D0 1A 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 8D 6C 24 40"},

    // The sun's and moon's direction (engine/sun_steps.hpp).
    {.entry = Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION, .name = "tpp::ef::atmosphere::impl::DirectionalLightController::UpdateLightDirection", .rva = 0x79D330u, .bytes = "4C 8B DC 49 89 73 20 57 48 81 EC B0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4"},

    // The reach of the sun's and moon's cascades (engine/shadow_range.hpp).
    {.entry = Entry::DIRECTIONAL_LIGHT_SET_SHADOW_RANGE, .name = "fox::gr::DirectionalLightSource::SetShadowRange", .rva = 0x4454BF0u, .bytes = "48 83 EC 38 F3 0F 10 91 84 00 00 00 F3 0F 10 81 88 00 00 00 F3 0F 10 99 80 00 00 00 F3 0F 11 44 24 28 F3 0F 11 54 24 20 F3 0F 10 51 7C F3 0F 11 49 74"},
    {.entry = Entry::WEATHER_CLIMATE_UPDATE, .name = "tpp::ef::WeatherClimateUpdator::Update", .rva = 0x6B96E0u, .bytes = "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 F8 FE FF FF 48 81 EC E0 01 00 00"},
    {.entry = Entry::SHADOW_SET_RANGE_LIMIT, .name = "fox::gr::PluginShadow::SetForcalLengthShadowRangeLimit", .rva = 0x1F06B0u, .bytes = "F3 0F 11 0D ?? ?? ?? ?? C3"},

    // Level of detail and the distances objects show at
    // (engine/level_of_detail.hpp).
    {.entry = Entry::VIEWPORT_CALC_LOD_PARAMETER, .name = "fox::gr::Viewport::CalcLodParameter", .rva = 0x1B87B0u, .bytes = "F3 0F 10 05 ?? ?? ?? ?? 48 8B 91 70 05 00 00 8B 05 ?? ?? ?? ??"},
    {.entry = Entry::VIEWPORT_GET_DRAW_LOD_PARAMETER, .name = "fox::gr::Viewport::GetDrawLodCalculationParameter", .rva = 0x1BA370u, .bytes = "8B 05 ?? ?? ?? ?? 4C 8B 81 70 05 00 00 85 C0 75 06 8B 81 D8 05 00 00 F3 0F 10 05 ?? ?? ?? ?? F3 0F 10 99 08 06 00 00"},
    {.entry = Entry::VIEWPORT_GET_MODEL_LOD_PARAMETER, .name = "fox::gr::Viewport::GetDrawModelLodCalculationParameter", .rva = 0x1BA3E0u, .bytes = "8B 05 ?? ?? ?? ?? 4C 8B 81 70 05 00 00 85 C0 75 06 8B 81 D8 05 00 00 F3 0F 10 05 ?? ?? ?? ?? F3 0F 10 99 0C 06 00 00"},
    {.entry = Entry::VIEWPORT_GET_SHADOW_LOD_PARAMETER, .name = "fox::gr::Viewport::GetShadowLodCalculationParameter", .rva = 0x1BA740u, .bytes = "8B 05 ?? ?? ?? ?? 4C 8B 81 70 05 00 00 85 C0 75 06 8B 81 D8 05 00 00 F3 0F 10 05 ?? ?? ?? ?? F3 0F 10 99 10 06 00 00"},
    {.entry = Entry::VIEWPORT_GET_REJECT_WIDTH, .name = "fox::gr::Viewport::GetRejectCalculationScreenWidth", .rva = 0x1BA710u, .bytes = "8B 15 ?? ?? ?? ?? 48 8B 81 70 05 00 00 85 D2 75 06 8B 91 D8 05 00 00"},
    {.entry = Entry::LOD_REJECTION_WIDTH, .name = "fox::gr::g_LodRejectionVirtualWidthSize", .rva = 0x2B73434u},
    {.entry = Entry::MODEL_MAIN_EXEC, .name = "fox::gr::PluginModel::MainExec", .rva = 0x1CCD80u, .bytes = "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 D8 FE FF FF 48 81 EC F0 01 00 00 48 C7 44 24 78 FE FF FF FF"},
    {.entry = Entry::MODEL_REJECTION_BIAS, .name = "fox::gr::PluginModel: rejection length bias", .rva = 0x2B74394u},
    {.entry = Entry::CLONE_MAIN_EXEC, .name = "fox::gr::PluginClone::MainExec", .rva = 0x206630u, .bytes = "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 D8 FE FF FF 48 81 EC F0 01 00 00 48 C7 45 80 FE FF FF FF"},
    {.entry = Entry::CLONE_REJECTION_BIAS, .name = "fox::gr::PluginClone: rejection length bias", .rva = 0x2B78014u},
    {.entry = Entry::TREE_GET_MAX_LOD_LENGTH, .name = "tpp::gk::ObjectBrushPluginSkeletonModel::GetMaxLodLength", .rva = 0x652F10u, .bytes = "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 83 F8 0F 74 2D 48 8B CB E8"},
    {.entry = Entry::TREE_LOD_LENGTH_SCALE, .name = "tpp::gk::ObjectBrushPluginSkeletonModel::s_extraLodBias", .rva = 0x2A16B30u},
    {.entry = Entry::REQUEST_SELECT_LOCAL_LIGHT_ON_JOB, .name = "fox::gr::dg::plugins::LightRendering::RequestSelectDrawableLocalLightOnJob", .rva = 0x2A4C00u, .bytes = "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 F8 FE FF FF 48 81 EC D0 01 00 00 48 C7 44 24 70 FE FF FF FF"},
    {.entry = Entry::LOCAL_LIGHT_GET_REJECTION_BIAS, .name = "fox::gr::PluginLocalLight::GetRejectionLengthBias", .rva = 0x20A6A0u, .bytes = "F3 0F 10 05 ?? ?? ?? ?? C3"},
    {.entry = Entry::LOCAL_LIGHT_REJECTION_BIAS, .name = "fox::gr::PluginLocalLight: rejection length bias", .rva = 0x2B785E4u},

    // Render size, and depth of field at output size
    // (reconstruction/resolution.hpp).
    {.entry = Entry::DG_START, .name = "fox::gr::dg::DgDx11::Start", .rva = 0x24C220u, .bytes = "40 53 48 83 EC 20 48 8B D9 8B 89 98 01 00 00"},
    {.entry = Entry::DEPTH_OF_FIELD_DRAW, .name = "fox::gr::dg::plugins::DepthOfFieldDx11::Draw", .rva = 0x2F1780u, .bytes = "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48"},
    {.entry = Entry::DEPTH_OF_FIELD_SET_RENDER_AREA, .name = "fox::gr::dg::DgResources::SetRenderArea", .rva = 0x2F64A0u, .bytes = "48 89 5C 24 20 48 89 4C 24 08 55 56 57 41 54 41"},
    {.entry = Entry::DEPTH_OF_FIELD_DRAW_SPRITE_SUB, .name = "fox::gr::dg::plugins::DepthOfFieldDx11::DrawSpriteSub", .rva = 0x2F5D70u, .bytes = "48 8B C4 48 89 58 08 55 56 57 41 54 41 55 41 56"},
    {.entry = Entry::DEPTH_OF_FIELD_NEAR_RADIUS_CAP, .name = "depth of field scatter: near radius cap of 6", .rva = 0x20AAE50u, .bytes = "00 00 C0 40"},
    {.entry = Entry::DEPTH_OF_FIELD_SCATTER_SCALE, .name = "depth of field scatter: blur scale of 0.85", .rva = 0x211E04Cu, .bytes = "9A 99 59 3F"},
    {.entry = Entry::DEPTH_OF_FIELD_REFERENCE_WIDTH, .name = "depth of field scatter: reciprocal of its 1920-pixel reference width", .rva = 0x211E048u, .bytes = "89 88 08 3A"},
    {.entry = Entry::DEPTH_OF_FIELD_SETTINGS_ENABLE_FILTER, .name = "fox::gr::g_DOFSettings.EnableFilter", .rva = 0x2B74F6Cu},
    {.entry = Entry::DEPTH_OF_FIELD_SETTINGS_QUALITY_TYPE, .name = "fox::gr::g_DOFSettings.QualityType", .rva = 0x2B74F70u},

    // Projection jitter (reconstruction/projection_jitter.hpp).
    {.entry = Entry::FORWARD_RENDERING_PRE_EXEC, .name = "fox::gr::PluginForwardRendering::PreExec", .rva = 0x1CD460u, .bytes = "40 53 48 83 EC 20 8B 0D 4C 7D 81 02 49 8B D8 E8"},
    {.entry = Entry::REQUEST_DRAW_ALL_LOCAL_LIGHT_ON_JOB, .name = "fox::gr::dg::plugins::LightRendering::RequestDrawAllLocalLightOnJob", .rva = 0x2A43E0u, .bytes = "40 57 41 56 41 57 48 83 EC 40 48 C7 44 24 30 FE"},
    {.entry = Entry::LOCAL_LIGHT_REQUEST_SLOT, .name = "fox::gr::dg::plugins::LightRendering virtual table: RequestDrawAllLocalLightOnJob", .rva = 0x211E8D8u},
    {.entry = Entry::LOCAL_LIGHT_REQUEST_RETURN, .name = "fox::gr::PluginLocalLight::MainExec: return from RequestDrawAllLocalLightOnJob", .rva = 0x20B8A3u, .bytes_before = 38u, .bytes = "48 89 5C 24 38 4C 89 7C 24 30 48 89 44 24 28 48 89 54 24 20 4C 8B 4C 24 78 4C 8B 45 88 48 8B 54 24 58 41 FF 52 48"},
    {.entry = Entry::LOCAL_LIGHT_VIEWPORT_COPY, .name = "fox::gr::PluginLocalLight::MainExec: viewport projection copy", .rva = 0x20B48Cu, .bytes = "41 0F 28 87 80 02 00 00 41 0F 29 86 A0 01 00 00"},
    {.entry = Entry::CONSTANT_BUFFER_MAP_DATA, .name = "fox::gr::dg::ConstantBuffer::MapData", .rva = 0x311E40u, .bytes = "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57"},
    {.entry = Entry::COMMAND_BUFFER_FLUSH_RENDER_RESOURCE, .name = "fox::gr::dg::CommandBuffer::FlushRenderResource", .rva = 0x2D73D0u},
    {.entry = Entry::COMMAND_BUFFER_FLUSH_CONSTANT_REGISTER, .name = "fox::gr::dg::CommandBuffer::FlushConstantRegister", .rva = 0x2D7390u},
    {.entry = Entry::MODEL_FLUSH_RENDER_RESOURCE_CALL, .name = "fox::gr::dg::BuildCommandsDx11::DrawModelMacroPacket: call to FlushRenderResource", .rva = 0x2D6642u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::MODEL_CONSTANT_UPLOAD_RETURN, .name = "fox::gr::dg::BuildCommandsDx11::DrawModelMacroPacket: return from FlushConstantRegister", .rva = 0x2D664Fu, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SCATTER_UPLOAD_RETURN, .name = "fox::gr::dg::plugins::SubSurfaceScatterPluginDx11::Draw: return from MapData", .rva = 0x30E7EFu, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::PROJECTION_COMMIT, .name = "fox::gr::Render::buildRendering: projection commit", .rva = 0x1BF26Fu, .bytes_before = 63u, .bytes = "48 8B 05 ?? ?? ?? ?? 0F 28 87 80 02 00 00 0F 29 80 80 06 00 00 0F 28 8F 90 02 00 00 0F 29 88 90 06 00 00 0F 28 87 A0 02 00 00 0F 29 80 A0 06 00 00 0F 28 8F B0 02 00 00 0F 29 88 B0 06 00 00 83 88 90 08 00 00 09 83 88 94 08 00 00 08 48 8D 8F C0 02 00 00 E8 ?? ?? ?? ??"},
    {.entry = Entry::RENDER_SET_VIEW_RETURN, .name = "fox::gr::Render::buildRendering: return from SetViewMatrix after the projection commit", .rva = 0x1BF289u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SHADER_MANAGER_SET_VIEW_MATRIX, .name = "fox::gr::dg::ShaderManager::SetViewMatrix", .rva = 0x1BE640u},
    {.entry = Entry::SHADER_MANAGER, .name = "fox::gr::dg::ShaderManager instance", .rva = 0x2B73668u},
    {.entry = Entry::DEFERRED_GEOMETRY_SET_VIEW_RETURN, .name = "fox::gr::PluginDeferredGeometry::PostExec: return from SetViewMatrix", .rva = 0x1C57C8u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::MODEL_SET_VIEW_RETURN, .name = "fox::gr::PluginModel::PreExec: return from SetViewMatrix", .rva = 0x1CD63Au, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::ALPHA_MODEL_SET_VIEW_RETURN, .name = "fox::gr::PluginAlphaModel::PreExec: return from SetViewMatrix", .rva = 0x1CFA0Du, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::OVERLAY_MODEL_SET_VIEW_RETURN, .name = "fox::gr::PluginOverlayModel::PreExec: return from SetViewMatrix", .rva = 0x208D9Cu, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::NEW_THERMOGRAPHY_SET_VIEW_RETURN, .name = "fox::gr::PluginThermography::MainExec: mode-2 return from SetViewMatrix", .rva = 0x214531u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::THERMOGRAPHY_SET_VIEW_RETURN, .name = "fox::gr::PluginThermography::MainExec: return from SetViewMatrix", .rva = 0x214AC3u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SUN_LIGHT_DRAW, .name = "fox::gr::dg::plugins::SunLightRenderingDx11::Draw", .rva = 0x30AC50u, .bytes = "48 89 5C 24 08 44 89 4C 24 20 44 89 44 24 18 48"},
    {.entry = Entry::DRAW_SHADOW_BOX, .name = "DgPluginSunLightDx11 DrawShadowBox", .rva = 0x30B680u, .bytes = "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55"},
    {.entry = Entry::SUN_SHADOW_BOX_RETURN, .name = "fox::gr::dg::plugins::SunLightRenderingDx11::Draw: return from DrawShadowBox", .rva = 0x30B07Du, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SPHERICAL_HARMONICS_CALCULATE_LIGHT_VOLUME, .name = "fox::gr::dg::plugins::SphericalHarmonicsLighting::CalculateLightVolume", .rva = 0x27EF80u, .bytes = "48 89 5C 24 08 55 56 57 41 56 41 57 48 81 EC 80"},
    {.entry = Entry::SPHERICAL_HARMONICS_LIGHT_VOLUME_RETURN, .name = "fox::gr::PluginSphericalHarmonics::ExecSingles: return from CalculateLightVolume", .rva = 0x1F2529u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SPHERICAL_HARMONICS_REGISTER_DRAW_ON_JOB, .name = "fox::gr::dg::plugins::SphericalHarmonicsLighting::RegisterDrawOnJob", .rva = 0x281EF0u, .bytes = "48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57"},
    {.entry = Entry::SPHERICAL_HARMONICS_SET_OUTPUT, .name = "fox::gr::dg::BuildSphericalHarmonicsSphereMapsJob::SetOutputBuildSphericalHarmonicLightCommandsParameters", .rva = 0x283B90u, .bytes = "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48"},
    {.entry = Entry::SPHERICAL_HARMONICS_SET_OUTPUT_RETURN, .name = "fox::gr::dg::plugins::SphericalHarmonicsLighting::RegisterDrawOnJob: return from SetOutput", .rva = 0x282A8Bu, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SPHERICAL_HARMONICS_VOLUME_VERTEX_COUNTS, .name = "spherical-harmonic light volume vertex counts", .rva = 0x21102B8u, .bytes = "08 00 00 00 06 00 00 00 12 00 00 00 08 00 00 00"},
    {.entry = Entry::SKY_CALC_SHADER_PARAMETERS, .name = "fox::gr::PluginSky::CalcShaderParameters", .rva = 0x1F50D0u, .bytes = "48 8B C4 53 55 56 57 41 56 48 81 EC 30 01 00 00"},
    {.entry = Entry::SKY_PARAMETERS_RETURN, .name = "fox::gr::PluginSky::MainExec: return from CalcShaderParameters", .rva = 0x1F5990u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SKY_DRAW_CONTEXT_PARAMETERS, .name = "fox::gr::PluginSky::CalcShaderParameters (from the sky draw context)", .rva = 0x1F4D90u, .bytes = "40 55 53 56 57 41 56 48 8B EC 48 81 EC 80 00 00 00"},
    {.entry = Entry::SKY_DRAW_CONTEXT_PARAMETERS_RETURN, .name = "fox::gr::PluginSky::CalcShaderParameters: return from the sky draw context's CalcShaderParameters", .rva = 0x1F5666u, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::SKY_RAYLEIGH_HEIGHT, .name = "fox::gr::SkyDrawContext::GetInterpolatedRayleighHeightScale", .rva = 0x1E6A30u, .bytes = "F3 0F 10 89 D0 01 00 00 F3 0F 10 05 ?? ?? ?? ?? F3 0F 5C C1 F3 0F 59 49 30 F3 0F 59 41 10 F3 0F 58 C1 C3"},
    {.entry = Entry::SKY_COLOR_SUN_SCALE_SET, .name = "tpp::ef::atmosphere::TppAtmosphereJob::SetSkyColorSunScale", .rva = 0x6B4740u, .bytes = "48 8B C4 55 56 57 41 56 41 57 48 83 EC 50 48 C7 40 A8 FE FF FF FF"},
    {.entry = Entry::SKY_CLOUDINESS_SET, .name = "tpp::ef::atmosphere::TppAtmosphereJob::SetCloudiness", .rva = 0x6B29B0u, .bytes = "48 8B C4 56 57 41 56 48 83 EC 50 48 C7 40 B8 FE FF FF FF 48 89 58 10 48 89 68 18 0F 29 70 D8 49 8B D8 0F 28 F1 48 8B F9 48 81 C1 88 00 00 00 48 89 48 C0 48 8D 50 C8 E8 ?? ?? ?? ?? 90 48 8B D3 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 90 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 84 C0 74 1D E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 8B D0 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 33 DB 39 9F D8 00 00 00 76 75 49 BE FF FF FF FF FF FF 00 00 48 8B 87 E0 00 00 00 48 8B 34 D8 48 8D 54 24 70 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 48 8B 86 B0 01 00 00 48 33 44 24 70 49 85 C6 75 33 48 8B 86 98 01 00 00 48 85 C0 74 27 F3 0F 10 80 E0 01 00 00 0F 2E C6 74 1A F3 0F 11 B0 E0 01 00 00"},
    {.entry = Entry::SKY_LIGHT_SUN_SCALE_SET, .name = "tpp::ef::atmosphere::TppAtmosphereJob::SetSkyLightSunScale", .rva = 0x6B4990u, .bytes = "48 8B C4 56 57 41 56 48 83 EC 50 48 C7 40 B8 FE FF FF FF 48 89 58 10 48 89 68 18 0F 29 70 D8 49 8B D8 0F 28 F1 48 8B F9 48 81 C1 88 00 00 00 48 89 48 C0 48 8D 50 C8 E8 ?? ?? ?? ?? 90 48 8B D3 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 90 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 84 C0 74 1D E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 8B D0 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 33 DB 39 9F D8 00 00 00 76 69 49 BE FF FF FF FF FF FF 00 00 48 8B 87 E0 00 00 00 48 8B 34 D8 48 8D 54 24 70 48 8D 8C 24 88 00 00 00 E8 ?? ?? ?? ?? 48 8B 86 B0 01 00 00 48 33 44 24 70 49 85 C6 75 27 F3 0F 10 86 C0 01 00 00 0F 2E C6 74 1A F3 0F 11 B6 C0 01 00 00"},
    {.entry = Entry::DIRECTIONAL_LIGHT_UPDATE_COLOR, .name = "tpp::ef::atmosphere::impl::DirectionalLightController::UpdateGrDirectionalLightColor", .rva = 0x79CE70u, .bytes = "4C 8B DC 49 89 5B 20 57 48 81 EC E0 00 00 00 41 0F 29 73 E8 41 0F 29 7B D8 45 0F 29 43 C8 45 0F 29 5B 98 45 0F 29 63 88 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 0F 28 8A 80 00 00 00 F3 0F 10 3D ?? ?? ?? ?? F3 44 0F 10 A2 00 01 00 00 45 0F 29 4B B8 45 0F 29 53 A8 45 0F 57 C0 0F 59 0D ?? ?? ?? ?? 48 8B DA 48 8B F9 44 0F 28 D1 0F 28 C1 44 0F 29 44 24 30 0F C6 C1 55 44 0F C6 D1 AA 0F C6 C9 00 44 0F 58 D0 0F 28 C7 44 0F 58 D1 F3 0F 59 81 90 00 00 00 E8 ?? ?? ?? ?? F3 0F 10 B7 94 00 00 00 44 0F 28 D8 0F 28 C6 F3 0F 59 C7 E8 ?? ?? ?? ?? F3 0F 5C 35 ?? ?? ?? ?? 44 0F 28 C8 F3 0F 59 F7 0F 28 C6 E8 ?? ?? ?? ?? 45 0F 2F D3 F3 0F 10 3D ?? ?? ?? ?? 41 0F 28 CB 0F 57 D2 0F 28 F7 0F 28 E8 F3 0F 10 9B B0 00 00 00 F3 0F 10 25 ?? ?? ?? ?? F3 41 0F 5C C9 73 2D 0F 2F CC 76 28 41 0F 28 C3 F3 41 0F 5C C2 F3 0F 5E C1 F3 0F 5C F0 0F 2F F2 73 03 0F 28 F2 0F 28 C7 F3 0F 5C C6 0F 2F C2 73 03 0F 28 F7 45 0F 2F D1 41 0F 28 C1 0F 28 CF F3 0F 5C C5 73 2B 0F 2F C4 76 26 F3 45 0F 5C CA F3 44 0F 5E C8 F3 41 0F 5C C9 0F 2F CA 73 03 0F 28 CA 0F 28 C7 F3 0F 5C C1 0F 2F C2 73 03 0F 28 CF F3 0F 10 25 ?? ?? ?? ?? 44 0F 28 94 24 90 00 00 00 44 0F 28 8C 24 A0 00 00 00 0F 2F F4 0F 28 C7 F3 0F 5C C1 F3 0F 59 D8 77 22 0F 2F F3 77 1D 0F 2F DC 76 0C C7 87 C8 00 00 00 02 00 00 00 EB 16 C7 87 C8 00 00 00 00 00 00 00 EB 0A C7 87 C8 00 00 00 01 00 00 00 F7 83 2C 01 00 00 00 02 00 00 74 7A 4C 8B 93 F8 00 00 00 48 8B 83 D0 00 00 00 4C 8B 8B D8 00 00 00 48 8B 8B C0 00 00 00 48 8B 93 C8 00 00 00 48 89 44 24 50 4D 85 D2 0F 84 32 01 00 00 4D 85 C9 0F 84 29 01 00 00 F3 41 0F 10 99 E0 01 00 00 0F B7 C2 48 C1 E9 30 44 8B C1 48 C1 EA 10 49 8B CA 45 6B C0 3C 44 03 C0 0F B7 C2 48 8D 54 24 30 45 6B C0 3C 44 03 C0 E8 ?? ?? ?? ?? 44 0F 28 44 24 30 E9 ?? ?? ?? ?? 8B 87 C8 00 00 00 83 F8 02 75 13 44 0F 28 C3 45 0F C6 C0 00 44 0F 59 43 70 E9 ?? ?? ?? ?? 83 F8 01 0F 85 C2 00 00 00 48 89 B4 24 00 01 00 00 48 8B B3 D8 00 00 00 0F 57 C9 0F 28 86 10 01 00 00 0F C6 C0 55 0F 5C C8 41 0F 28 C3 F3 0F 5C C1 0F 2F C2 73 04 44 0F 28 D9 F3 0F 10 93 90 00 00 00 4C 8D 4B 50 48 8D 4C 24 40 41 0F 28 CB 48 89 74 24 20 E8 ?? ?? ?? ?? F3 0F 10 9E E0 01 00 00 48 8B B4 24 00 01 00 00 F3 0F 10 E6 F3 0F 5C FB 0F C6 E4 00 0F 59 64 24 40 0F 28 D4 0F 59 D4 0F 28 CA 0F 28 C2 0F C6 C2 55 0F C6 CA AA 0F C6 D2 00 0F 58 C8 0F 58 CA 0F 51 C1 F3 44 0F 10 C0 F3 0F 10 C3 0F C6 C0 00 45 0F C6 C0 00 44 0F 59 43 60 44 0F 59 C0 F3 0F 10 C7 0F C6 C0 00 0F 59 C4 44 0F 58 C0 44 0F 29 44 24 30 48 8B 8F 80 00 00 00 F3 41 0F 10 C4 48 8D 54 24 40 0F C6 C0 00 41 0F 59 C0 0F 29 44 24 40 E8 ?? ?? ?? ?? 0F 28 44 24 30 B0 01 0F 29 07"},
    {.entry = Entry::DIRECTIONAL_LIGHT_DEFERRED_PARAMETERS, .name = "fox::gr::dg::DirectionalLightSource::SetShaderParametersForDeferred", .rva = 0x26D6A0u, .bytes = "48 8B C4 48 89 58 10 48 89 78 20 55 48 8D 68 98 48 81 EC 60 01 00 00 0F 29 70 E8 0F 29 78 D8 44 0F 29 40 C8 44 0F 29 48 B8 44 0F 29 50 A8 44 0F 29 58 98 44 0F 29 60 88 44 0F 29 A8 78 FF FF FF 44 0F 29 B0 68 FF FF FF 44 0F 29 B8 58 FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 B0 0F 57 C9 C7 44 24 2C FF FF FF FF 33 C0 41 F7 40 54 00 04 00 00 48 89 44 24 20 89 44 24 28 41 0F 5C 48 60 49 8B D8 48 8B F9 0F 28 D1 0F 28 C1 0F C6 D1 55 0F C6 C1 00 0F C6 C9 AA 0F 59 92 D0 02 00 00 0F 59 8A E0 02 00 00 0F 59 82 C0 02 00 00 0F 58 D0 0F 58 D1 0F 28 4C 24 20 0F 55 CA 0F 57 C0 0F 54 44 24 20 48 89 44 24 20 89 44 24 28 C7 44 24 2C FF FF FF FF 0F 28 54 24 20 0F 56 C8 0F 28 05 ?? ?? ?? ?? 0F 29 4C 24 60 41 0F 59 40 30 F3 41 0F 10 88 C0 00 00 00 0F 55 D0 0F C6 C9 00 0F 57 C0 0F 54 4C 24 20 0F 56 D1 0F 57 C9 0F 29 54 24 20 F3 41 0F 10 90 C4 00 00 00 0F 14 D0 0F 14 D1 0F 29 54 24 40 74 0B F3 41 0F 10 90 D4 00 00 00 EB 03 0F 57 D2"},
    {.entry = Entry::DIRECTIONAL_LIGHT_FORWARD_PARAMETERS, .name = "fox::gr::dg::DirectionalLightSource::SetShaderParametersForForward", .rva = 0x26E7B0u, .bytes = "40 53 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 50 F3 0F 10 8A D0 00 00 00 33 C0 F7 42 54 00 04 00 00 C7 44 24 2C FF FF FF FF 48 89 44 24 20 89 44 24 28 0F C6 C9 00 0F 28 44 24 20 48 8B D9 0F 54 C8 0F 55 42 60 0F 56 C8 0F 29 4C 24 30 74 0A F3 0F 10 8A D4 00 00 00 EB 03 0F 57 C9 0F 28 05 ?? ?? ?? ?? 48 89 44 24 20 89 44 24 28 C7 44 24 2C FF FF FF FF 0F C6 C9 00 45 33 C9 0F 59 42 30"},
    {.entry = Entry::DIRECTIONAL_LIGHT_PRIMITIVE_PARAMETERS, .name = "fox::gr::dg::DirectionalLightSource::SetShaderParametersForPrimitive", .rva = 0x26E8E0u, .bytes = "40 53 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 50 F3 0F 10 8A D0 00 00 00 33 C0 F7 42 54 00 04 00 00 C7 44 24 2C FF FF FF FF 48 89 44 24 20 89 44 24 28 0F 57 C0 0F C6 C9 00 0F 5C 42 60 0F 28 54 24 20 0F 54 4C 24 20 48 8B D9 0F 55 D0 0F 56 D1 0F 29 54 24 30 74 0A F3 0F 10 8A D4 00 00 00 EB 03 0F 57 C9 0F 28 05 ?? ?? ?? ?? 48 89 44 24 20 89 44 24 28 C7 44 24 2C FF FF FF FF 0F C6 C9 00 45 33 C9 0F 59 42 30"},
    {.entry = Entry::APPROXIMATED_LIGHT_SET_SEARCH_RESULT, .name = "fox::gr::dg::ApproximatedLight::SetLightSearchResult", .rva = 0x2DF000u, .bytes = "4C 8B DC 49 89 73 20 55 48 8B EC 48 81 EC 80 00 00 00 0F 29 74 24 70 0F 29 7C 24 60 45 0F 29 43 C8 45 0F 29 4B B8 45 0F 29 53 A8 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 A0 0F 28 A2 C0 00 00 00 0F 28 AA D0 00 00 00"},
    {.entry = Entry::FOG_EXTERNAL_PARAMETERS, .name = "tpp::ef::impl::GetExternalParameters", .rva = 0x6BA860u, .bytes = "48 8B C4 55 57 41 56 48 8D A8 98 FE FF FF 48 81 EC 50 02 00 00"},
    {.entry = Entry::SCRIPT_VARS_GET, .name = "tpp::gm::GetScriptVars", .rva = 0x9AA930u, .bytes = "48 8B 05 ?? ?? ?? ?? C3"},
    {.entry = Entry::SCRIPT_VARS, .name = "tpp::gm::impl::g_scriptVars", .rva = 0x2C16920u},
    {.entry = Entry::TERRAIN_DECAL_DRAW_ON_JOB, .name = "fox::gr::dg::plugins::TerrainRendering::TerrainDecalDrawOnJob", .rva = 0x275280u, .bytes = "40 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC"},
    {.entry = Entry::TERRAIN_DECAL_SET_INPUT, .name = "fox::gr::dg::BuildTerrainDecalJob::SetInputBuildParameters", .rva = 0x2D18D0u, .bytes = "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48"},
    {.entry = Entry::TERRAIN_DECAL_SET_INPUT_RETURN, .name = "fox::gr::dg::plugins::TerrainRendering::TerrainDecalDrawOnJob: return from SetInputBuildParameters", .rva = 0x2755CAu, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},
    {.entry = Entry::RIVER_SCROLL_UPDATE, .name = "tpp::ef::PrimRiverModelUvScrollParam::Update", .rva = 0x6E9110u, .bytes = "40 53 48 83 EC 40 0F 28 C1 0F 29 74 24 30 F3 0F 10 35 ?? ?? ?? ?? 48 8B D9 F3 0F 59 41 10"},
    {.entry = Entry::WEATHER_RAIN_STRENGTH, .name = "tpp::ef::Utility::GetWeatherRainStrength", .rva = 0x6ADD80u, .bytes = "48 83 EC 28 48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 35 F3 0F 10 88 D8 0E 00 00 0F 57 D2 F3 0F 5C 0D"},
    // The materials of particles (engine/particle_materials.hpp).
    {.entry = Entry::FX_SELF_LIT_SETUP_MATERIAL, .name = "fox::fx::DynamicLuminanceMaterial: the material node's set-up", .rva = 0x1B519C0u, .bytes = "48 8B C4 55 57 41 54 41 56 41 57 48 8D 68 A1 48 81 EC 00 01 00 00 48 C7 45 B7 FE FF FF FF 48 89 58 18"},
    {.entry = Entry::FX_CONSTANT_SETUP_MATERIAL, .name = "fox::fx::ConstantMaterial: the material node's set-up", .rva = 0x1B4E1C0u, .bytes = "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 48 C7 45 B0 FE FF FF FF 48 89 58 18"},
    {.entry = Entry::FX_LIQUID_SETUP_MATERIAL, .name = "tpp::ef::TppLiquidMaterial2: the material node's set-up", .rva = 0x7927A0u, .bytes = "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 88 48 81 EC 40 01 00 00 48 C7 44 24 78 FE FF FF FF 48 89 58 18"},
    {.entry = Entry::FX_GET_SHADER_POOL, .name = "fox::fx::ShaderPoolManager::GetInstance", .rva = 0x1B1FA30u, .bytes = "48 8B 05 ?? ?? ?? ?? C3"},
    {.entry = Entry::FX_CREATE_TEXTURE_OBJECT, .name = "fox::fx::TextureManager::CreateTextureObject", .rva = 0x1B203B0u, .bytes = "40 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 70 4D 8B E8"},
    {.entry = Entry::FX_MATERIAL_BIND_SHADER, .name = "fox::fx::MaterialObjectBase::BindShader", .rva = 0x1B20A30u, .bytes = "0F B7 44 24 28 48 89 51 18 0F B6 51 3E 80 E2 01 4C 89 41 20 48 C7 41 28 00 00 00 00 66 44 89 49 3A 66 89 41 3C E9"},
    {.entry = Entry::FX_MATERIAL_BIND_PARAMETER, .name = "fox::fx::MaterialObjectBase::BindParameter", .rva = 0x1B209E0u, .bytes = "48 8B 41 10 48 85 C0 74 0F 48 83 79 30 00 74 08 48 8B C8 E9"},
    {.entry = Entry::DRAW_2D_RENDERER_DRAW_OBJECT, .name = "fox::gr::dg::plugins::Draw2DRenderer::DrawObject", .rva = 0x2E6BE0u, .bytes = "48 89 5C 24 10 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? 48 8B 5B 40 48 8B 5B 10"},
    {.entry = Entry::FADE_IO_GET_INSTANCE, .name = "fox::gk::FadeIo::GetInstance", .rva = 0x458570u, .bytes = "48 8B 05 ?? ?? ?? ?? C3"},
    {.entry = Entry::FADE_IO_SINGLETON, .name = "fox::gk::FadeIo::m_singleton", .rva = 0x2BA33A0u},
    // The main loop's frame stages, for NVIDIA Reflex (engine/game_frame.hpp).
    {.entry = Entry::GAME_FRAME_ENTER_FRAME, .name = "fox::GameFrame::EnterFrame", .rva = 0x7F840u, .bytes = "40 53 56 57 48 83 EC 60 48 C7 44 24 20 FE FF FF FF 0F 29 74 24 50 48 8B F9"},
    {.entry = Entry::RENDER_BUILD_RENDERING_ALL, .name = "fox::gr::Render::BuildRenderingALL", .rva = 0x1BD390u, .bytes = "40 57 41 56 41 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 60"},
    {.entry = Entry::DG_KICK, .name = "fox::gr::dg::DgDx11::Kick", .rva = 0x24A2C0u, .bytes = "40 53 56 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 8B F1 B2 01 48 8B 89 E0 00 00 00"},

    // Unified engine cut and frame state (engine/frame_state.hpp).
    {.entry = Entry::VIEWPORT_COMPUTE_PERSPECTIVE_PROJECTION, .name = "fox::gr::Viewport::ComputePerspectiveProjection", .rva = 0x1B9490u, .bytes = "40 57 48 81 EC A0 00 00 00 48 8B F9 84 D2 74 70"},
    {.entry = Entry::CAMERA_SELECTOR_ACT, .name = "fox::gk::CameraSelector::Act", .rva = 0x437B60u, .bytes = "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC B0 00 00 00"},
    {.entry = Entry::CAMERA_SELECTOR_GET_LATEST_ACTIVE_CAMERA, .name = "fox::gk::CameraSelector::GetLatestActiveCamera", .rva = 0x4389C0u, .bytes = "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B F9 48 8D 99 98 00 00 00"},
    {.entry = Entry::GAME_STATUS_CHECK, .name = "tpp::gm::GameStatus::Check", .rva = 0x53EAD0u, .bytes = "0F B6 D1 33 C0 48 8D 0D ?? ?? ?? ?? 48 6B D2 78 38 04 0A 0F 95 C0 C3"},
    {.entry = Entry::GAME_STATUS_TABLE, .name = "tpp::gm::GameStatus table", .rva = 0x2BD61E0u},
    {.entry = Entry::PAUSE_SYSTEM_GET, .name = "TppPause system getter", .rva = 0xF1D80u, .bytes = "48 8D 05 ?? ?? ?? ?? C3"},
    {.entry = Entry::PAUSE_SYSTEM, .name = "TppPause system", .rva = 0x2B65D40u},
    {.entry = Entry::PAUSE_SYSTEM_REBUILD, .name = "TppPause mask rebuild", .rva = 0xF1DF0u, .bytes = "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 8B F9 48 8D 59 10"},
    {.entry = Entry::FADE_IO_UPDATE, .name = "fox::gk::FadeIo::Update", .rva = 0x457B60u, .bytes = "40 53 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 48 8B D9"},

    // Post-scene exposure (engine/exposure.hpp).
    {.entry = Entry::VIEWPORT_GET_EXPOSURE_PARAM, .name = "fox::gr::Viewport::GetExposureParam", .rva = 0x1BA450u, .bytes = "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 60 0F 29 74 24 50"},
    {.entry = Entry::BUILD_RENDERING_EXPOSURE_RETURN, .name = "fox::gr::Render::buildRendering: return from GetExposureParam", .rva = 0x1BF32Eu, .bytes_before = 5u, .bytes = "E8 ?? ?? ?? ??"},

    // Read only to verify structure fields; never hooked.
    {.entry = Entry::SHADOW_CONSTANT_REGISTER_DUPLICATE, .name = "fox::gr::dg::ShadowConstantRegister::Duplicate", .rva = 0x2C5790u, .bytes = "40 55 56 57 48 81 EC A0 00 00 00 48 C7 44 24 28 FE FF FF FF"},
    {.entry = Entry::RENDER_INFO_RESIZE_SWAP_CHAIN, .name = "fox::gr::dg::RenderInfoDx11::ResizeSwapChain", .rva = 0x24AD80u, .bytes = "40 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC B0 00 00 00"},
    {.entry = Entry::SWAP_CHAIN_PRESENT, .name = "gn::swapchain::Present", .rva = 0x19F5990u, .bytes = "48 8B 49 18 45 33 C0 48 8B 01 48 FF 60 40"},
    {.entry = Entry::SHADER_RESOURCE_VIEW_CREATE, .name = "gn::shaderresourceview::Create", .rva = 0x19F5400u, .bytes = "48 89 5C 24 18 57 48 83 EC 40 48 8B 79 10 48 8B CF 48 8B 07 FF 50 08"},
    {.entry = Entry::LIGHT_HAS_CLIPPING_BOUND, .name = "fox::gr::LightSource::HasClippingBound", .rva = 0x2619B0u, .bytes = "48 8B 41 40 8B 40 54 C1 E8 02 83 E0 01 C3"},
    {.entry = Entry::LIGHT_SET_CLIPPING_BOUND, .name = "fox::gr::LightSource::SetClippingBound", .rva = 0x261D90u, .bytes = "0F 28 02 48 8B 41 40 0F 29 00 0F 28 4A 10 0F 29 48 10 0F 28 42 20 0F 29 40 20 C3"},
    {.entry = Entry::SEND_LOCATION_AND_MISSION_CODE, .name = "tpp::gm::GameSequenceSendLocationAndMissionCode", .rva = 0x993F60u, .bytes = "40 53 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 48 85 DB 74 19 E8 ?? ?? ?? ?? 0F B7 48 12 0F B7 40 10"},
    {.entry = Entry::FADE_IO_DESTRUCTOR, .name = "fox::gk::FadeIo::~FadeIo", .rva = 0x457A00u, .bytes = "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 50 48 89 74 24 58 48 8B F9 48 8D 05 ?? ?? ?? ?? 48 89 01 48 8D 71 38"},
    {.entry = Entry::FX_SET_NODE_DATA, .name = "fox::fx::NodeSetupInfoBase::SetNodeLocalPropertyData", .rva = 0x1B1D5A0u, .bytes = "48 89 6C 24 18 48 89 74 24 20 41 56 48 83 EC 20 41 8B F0 4C 8B F2 48 8B E9 48 85 D2 74 5B"},
}};

// An instruction in one entry's code that refers to another entry: a call
// (E8 and a 32-bit displacement) or a load relative to the instruction pointer.
// Both entries are verified only if the instruction leads exactly to the target.
struct Reference {
  Entry source = Entry::COUNT;
  // Start of the instruction, relative to the source entry's address.
  int32_t instruction = 0;
  // Offset of the 32-bit displacement within the instruction.
  uint32_t displacement = 0u;
  uint32_t length = 0u;
  Entry target = Entry::COUNT;
};

inline constexpr std::array REFERENCES = {
    Reference{.source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 6, .displacement = 3u, .length = 7u, .target = Entry::RENDER_TARGET_MANAGER},
    Reference{.source = Entry::VIEWPORT_CALC_LOD_PARAMETER, .instruction = 15, .displacement = 2u, .length = 6u, .target = Entry::LOD_REJECTION_WIDTH},
    Reference{.source = Entry::VIEWPORT_GET_DRAW_LOD_PARAMETER, .instruction = 0, .displacement = 2u, .length = 6u, .target = Entry::LOD_REJECTION_WIDTH},
    Reference{.source = Entry::VIEWPORT_GET_MODEL_LOD_PARAMETER, .instruction = 0, .displacement = 2u, .length = 6u, .target = Entry::LOD_REJECTION_WIDTH},
    Reference{.source = Entry::VIEWPORT_GET_SHADOW_LOD_PARAMETER, .instruction = 0, .displacement = 2u, .length = 6u, .target = Entry::LOD_REJECTION_WIDTH},
    Reference{.source = Entry::VIEWPORT_GET_REJECT_WIDTH, .instruction = 0, .displacement = 2u, .length = 6u, .target = Entry::LOD_REJECTION_WIDTH},
    Reference{.source = Entry::MODEL_MAIN_EXEC, .instruction = 0x530, .displacement = 4u, .length = 8u, .target = Entry::MODEL_REJECTION_BIAS},
    Reference{.source = Entry::CLONE_MAIN_EXEC, .instruction = 0x434, .displacement = 4u, .length = 8u, .target = Entry::CLONE_REJECTION_BIAS},
    Reference{.source = Entry::TREE_GET_MAX_LOD_LENGTH, .instruction = 0x27, .displacement = 4u, .length = 8u, .target = Entry::TREE_LOD_LENGTH_SCALE},
    Reference{.source = Entry::REQUEST_SELECT_LOCAL_LIGHT_ON_JOB, .instruction = 0x66B, .displacement = 1u, .length = 5u, .target = Entry::LOCAL_LIGHT_GET_REJECTION_BIAS},
    Reference{.source = Entry::LOCAL_LIGHT_GET_REJECTION_BIAS, .instruction = 0, .displacement = 4u, .length = 8u, .target = Entry::LOCAL_LIGHT_REJECTION_BIAS},
    Reference{.source = Entry::PROJECTION_COMMIT, .instruction = 21, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::PROJECTION_COMMIT, .instruction = -63, .displacement = 3u, .length = 7u, .target = Entry::SHADER_MANAGER},
    Reference{.source = Entry::RENDER_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::DEFERRED_GEOMETRY_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::MODEL_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::ALPHA_MODEL_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::OVERLAY_MODEL_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::NEW_THERMOGRAPHY_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::THERMOGRAPHY_SET_VIEW_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SHADER_MANAGER_SET_VIEW_MATRIX},
    Reference{.source = Entry::MODEL_FLUSH_RENDER_RESOURCE_CALL, .instruction = 0, .displacement = 1u, .length = 5u, .target = Entry::COMMAND_BUFFER_FLUSH_RENDER_RESOURCE},
    Reference{.source = Entry::MODEL_CONSTANT_UPLOAD_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::COMMAND_BUFFER_FLUSH_CONSTANT_REGISTER},
    Reference{.source = Entry::SCATTER_UPLOAD_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::CONSTANT_BUFFER_MAP_DATA},
    Reference{.source = Entry::SUN_SHADOW_BOX_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::DRAW_SHADOW_BOX},
    Reference{.source = Entry::SPHERICAL_HARMONICS_LIGHT_VOLUME_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SPHERICAL_HARMONICS_CALCULATE_LIGHT_VOLUME},
    Reference{.source = Entry::SPHERICAL_HARMONICS_SET_OUTPUT_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SPHERICAL_HARMONICS_SET_OUTPUT},
    Reference{.source = Entry::SKY_PARAMETERS_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SKY_CALC_SHADER_PARAMETERS},
    Reference{.source = Entry::SKY_DRAW_CONTEXT_PARAMETERS_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::SKY_DRAW_CONTEXT_PARAMETERS},
    Reference{.source = Entry::SCRIPT_VARS_GET, .instruction = 0, .displacement = 3u, .length = 7u, .target = Entry::SCRIPT_VARS},
    Reference{.source = Entry::SEND_LOCATION_AND_MISSION_CODE, .instruction = 0x12, .displacement = 1u, .length = 5u, .target = Entry::SCRIPT_VARS_GET},
    Reference{.source = Entry::TERRAIN_DECAL_SET_INPUT_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::TERRAIN_DECAL_SET_INPUT},
    Reference{.source = Entry::POINT_LIGHT_DRAW, .instruction = 0x93, .displacement = 1u, .length = 5u, .target = Entry::LIGHT_HAS_CLIPPING_BOUND},
    Reference{.source = Entry::SPOT_LIGHT_DRAW, .instruction = 0x93, .displacement = 1u, .length = 5u, .target = Entry::LIGHT_HAS_CLIPPING_BOUND},
    Reference{.source = Entry::WEATHER_CLIMATE_UPDATE, .instruction = 0x900, .displacement = 1u, .length = 5u, .target = Entry::SHADOW_SET_RANGE_LIMIT},
    Reference{.source = Entry::FADE_IO_GET_INSTANCE, .instruction = 0, .displacement = 3u, .length = 7u, .target = Entry::FADE_IO_SINGLETON},
    Reference{.source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x173, .displacement = 1u, .length = 5u, .target = Entry::FX_CREATE_TEXTURE_OBJECT},
    Reference{.source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x47C, .displacement = 1u, .length = 5u, .target = Entry::FX_MATERIAL_BIND_SHADER},
    Reference{.source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x54E, .displacement = 1u, .length = 5u, .target = Entry::FX_MATERIAL_BIND_PARAMETER},
    Reference{.source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x5A6, .displacement = 1u, .length = 5u, .target = Entry::FX_SET_NODE_DATA},
    Reference{.source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x363, .displacement = 1u, .length = 5u, .target = Entry::FX_GET_SHADER_POOL},
    Reference{.source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x342, .displacement = 1u, .length = 5u, .target = Entry::FX_CREATE_TEXTURE_OBJECT},
    Reference{.source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x4D3, .displacement = 1u, .length = 5u, .target = Entry::FX_GET_SHADER_POOL},
    Reference{.source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x625, .displacement = 1u, .length = 5u, .target = Entry::FX_MATERIAL_BIND_SHADER},
    Reference{.source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x70F, .displacement = 1u, .length = 5u, .target = Entry::FX_MATERIAL_BIND_PARAMETER},
    Reference{.source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x765, .displacement = 1u, .length = 5u, .target = Entry::FX_SET_NODE_DATA},
    Reference{.source = Entry::FX_LIQUID_SETUP_MATERIAL, .instruction = 0x5A3, .displacement = 1u, .length = 5u, .target = Entry::FX_CREATE_TEXTURE_OBJECT},
    Reference{.source = Entry::FX_LIQUID_SETUP_MATERIAL, .instruction = 0x88A, .displacement = 1u, .length = 5u, .target = Entry::FX_MATERIAL_BIND_PARAMETER},
    Reference{.source = Entry::GAME_STATUS_CHECK, .instruction = 5, .displacement = 3u, .length = 7u, .target = Entry::GAME_STATUS_TABLE},
    Reference{.source = Entry::PAUSE_SYSTEM_GET, .instruction = 0, .displacement = 3u, .length = 7u, .target = Entry::PAUSE_SYSTEM},
    Reference{.source = Entry::BUILD_RENDERING_EXPOSURE_RETURN, .instruction = -5, .displacement = 1u, .length = 5u, .target = Entry::VIEWPORT_GET_EXPOSURE_PARAM},
    Reference{.source = Entry::DEPTH_OF_FIELD_MAIN_EXEC, .instruction = 0x20D, .displacement = 2u, .length = 7u, .target = Entry::DEPTH_OF_FIELD_SETTINGS_ENABLE_FILTER},
    Reference{.source = Entry::DEPTH_OF_FIELD_MAIN_EXEC, .instruction = 0x21A, .displacement = 2u, .length = 6u, .target = Entry::DEPTH_OF_FIELD_SETTINGS_QUALITY_TYPE},
};

// A virtual table slot that must hold another entry's address. PluginLocalLight
// calls the hooked request function through LightRendering's virtual table.
struct Slot {
  Entry slot = Entry::COUNT;
  Entry target = Entry::COUNT;
};

inline constexpr std::array SLOTS = {
    Slot{.slot = Entry::LOCAL_LIGHT_REQUEST_SLOT, .target = Entry::REQUEST_DRAW_ALL_LOCAL_LIGHT_ON_JOB},
};

inline constexpr bool ENTRIES_IN_ORDER = [] {
  for (size_t index = 0u; index < ENTRY_COUNT; ++index) {
    if (ENTRIES[index].entry != static_cast<Entry>(index)) return false;
  }
  return true;
}();
static_assert(ENTRIES_IN_ORDER, "ENTRIES must list every entry in the order of Entry");

inline constexpr bool ENTRIES_WELL_FORMED = std::ranges::all_of(ENTRIES, [](const EntryInfo& info) {
  const size_t byte_count = (info.bytes.empty() ? 0u : (info.bytes.size() + 1u) / 3u);
  return (info.bytes.empty() || info.bytes.size() % 3u == 2u)
         && info.bytes_before <= info.rva
         && info.rva - info.bytes_before + byte_count <= IMAGE_SIZE;
});
static_assert(ENTRIES_WELL_FORMED, "every entry's bytes must be space-separated pairs inside the image");

// A value inside an engine structure that the mod reads or writes: a field
// offset, an array stride or shift, a mask or a flag. Each stays a compile-time
// constant. At startup one instruction in a verified entry must still encode
// it, so a changed structure turns off the features that use it instead of
// letting them read the wrong memory.
enum class Field : uint8_t {
  // fox::gr::Viewport.
  VIEWPORT_NEXT,
  VIEWPORT_PROJECTION,
  VIEWPORT_VIEW,
  VIEWPORT_PREVIOUS_VIEW,
  VIEWPORT_PREVIOUS_PROJECTION,
  VIEWPORT_CAMERA,
  VIEWPORT_RECTANGLE,
  VIEWPORT_WIDTH,
  VIEWPORT_HEIGHT,
  VIEWPORT_FLAGS,
  VIEWPORT_FLAG_BUILD,
  VIEWPORT_LOD_SCALE_1,
  VIEWPORT_LOD_SCALE_2,
  VIEWPORT_LOD_SCALE_3,

  // fox::gr::Render.
  RENDER_INFO,
  RENDER_VIEWPORTS,
  RENDER_FRAME_FLAGS,
  FRAME_FLAG_MOTION_VECTORS,

  // The backend (fox::gr::dg::DgDx11), its render info and swap chain.
  BACKEND_WANTED_SIZE,
  BACKEND_RENDER_SIZE,
  BACKEND_FLAGS,
  BACKEND_FLAG_RESIZE,
  BACKEND_FLAG_VIDEO_SETTINGS,
  RENDER_INFO_RENDER_SIZE,
  RENDER_INFO_SWAP_CHAIN,
  SWAP_CHAIN_NATIVE,

  // Command buffers, their render context and branch records.
  COMMAND_BUFFER_CONTEXT,
  COMMAND_BUFFER_CONSTANTS,
  CONTEXT_D3D_CONTEXT,
  BRANCH_NODE,
  BRANCH_TARGET,
  BRANCH_MATRICES,

  // Depth of field.
  DEPTH_OF_FIELD_EFFECT,

  // Render targets, their D3D11 objects and the manager that stores them.
  RENDER_TARGET_TEXTURE,
  RENDER_TARGET_SHADER_VIEW,
  TEXTURE_RESOURCE,
  SHADER_VIEW_OBJECT,
  HANDLE_TYPE_MASK,
  HANDLE_TYPE_RENDER_TARGET,
  HANDLE_INDEX_SHIFT,
  RESOURCE_ENTRY_SIZE,
  RESOURCE_MANAGER_ENTRIES,
  RESOURCE_ENTRY_PARAMETER,
  RESOURCE_MANAGER_USED,
  PARAMETER_FORMAT_CODE,

  // Constant banks (fox::gr::dg::ShadowConstantRegister).
  CONSTANT_BANK_SHIFT,
  CONSTANT_BANK_DATA,
  CONSTANT_BANK_VECTORS,
  CONSTANT_BANK_COUNT,
  CONSTANT_BANKS_DIRTY,
  CONSTANT_BANKS_ACTIVE,

  // Camera and shader manager.
  CAMERA_CENTER,
  SHADER_MANAGER_PROJECTION,
  SHADER_MANAGER_DIRTY,
  SHADER_MANAGER_DIRTY_PROJECTION,
  SHADER_MANAGER_DIRTY_SECOND,
  SHADER_MANAGER_DIRTY_SECOND_PROJECTION,

  // Draw packets and sky parameters.
  LIGHT_PACKET_PROJECTION,
  LIGHT_PACKET_RECTANGLE,
  DRAW_PACKET_VIEW,
  DRAW_PACKET_PROJECTION,
  SKY_PARAMETERS_INVERSE_PROJECTION,

  // Local lights (fox::gr::LightSource) and their parameter blocks.
  LIGHT_PARAMETERS,
  LIGHT_PARAMETER_FLAGS,
  LIGHT_FLAG_CLIPPING_SHIFT,
  LIGHT_BOX_SIZE,
  LIGHT_BOX_ROTATION,

  // The controller that sets the sun's and moon's direction.
  DIRECTIONAL_LIGHT_FLAGS,
  DIRECTIONAL_LIGHT_FLAG_STEPS_SHIFT,
  DIRECTIONAL_LIGHT_HELD_DIRECTIONS,
  DIRECTIONAL_LIGHT_SUN_HOLD_ANGLE,
  DIRECTIONAL_LIGHT_MOON_HOLD_ANGLE,
  DIRECTIONAL_LIGHT_SOURCE,

  // A directional light's parameter block as its passes read it.
  LIGHT_COLOR,
  LIGHT_DIRECTIONAL_LAST_READ,

  // The light found for an object drawn forward.
  APPROXIMATED_LIGHT_AMBIENT_MEAN,

  SKY_DRAW_CONTEXT_LIGHT_DIRECTION,
  SKY_DRAW_CONTEXT_CLOUDINESS,
  SKY_DRAW_CONTEXT_INTENSITY,

  FOG_EXTERNAL_PARAMETERS_EXPOSURE,

  SCRIPT_VARS_LOCATION,
  SCRIPT_VARS_MISSION,

  // Unified engine cut and frame state (engine/frame_state.hpp).
  CAMERA_FLAGS,
  CAMERA_FLAG_CUT,
  CAMERA_SELECTOR_ACTIVE_CAMERA,
  GAME_STATUS_STRIDE,
  PAUSE_SYSTEM_MASK,

  // fox::gk::FadeIo.
  FADE_IO_DRAW_OBJECT,
  FADE_IO_STATE,

  // The data of an effect node, in its fox::fx::NodeSetupInfoBase.
  FX_SETUP_INFO_NODE,
  FX_NODE_DATA,
  FX_NODE_FLAGS,
  FX_NODE_FLAG_STORES_DATA,
  FX_CONSTANT_BLEND_TYPE,

  // fox::fx::ShaderPoolManager.
  FX_SHADER_POOL_TABLE,
  FX_SHADER_FAST_DRAW,
  FX_SHADER_SOFTBLEND,
  FX_SHADER_TEXTURE_BLEND,
  FX_SHADER_TRAIL,
  FX_SHADER_FAST_DRAW_DL,
  FX_SHADER_SOFTBLEND_DL,
  FX_SHADER_TEXTURE_BLEND_DL,
  FX_SHADER_TRAIL_DL,
  FX_SHADER_FAST_DRAW_DL_VF,
  FX_SHADER_SOFTBLEND_DL_VF,
  FX_SHADER_TEXTURE_BLEND_DL_VF,
  FX_SHADER_TRAIL_DL_VF,

  COUNT,
};
inline constexpr size_t FIELD_COUNT = static_cast<size_t>(Field::COUNT);

struct FieldInfo {
  Field field = Field::COUNT;
  // The structure and what the value is in it.
  std::string_view name;
  uint32_t value = 0u;
  // The entry whose code encodes the value, the start of that instruction
  // relative to the entry, and where in the instruction the value sits.
  Entry source = Entry::COUNT;
  uint32_t instruction = 0u;
  uint8_t position = 0u;
  // 1 or 4 bytes, little-endian.
  uint8_t size = 0u;
};

inline constexpr std::array<FieldInfo, FIELD_COUNT> FIELDS = {{
    // fox::gr::Viewport.
    {.field = Field::VIEWPORT_NEXT, .name = "fox::gr::Viewport: next viewport in the renderer's list", .value = 0x30u, .source = Entry::RENDER_DESTRUCTOR, .instruction = 0xC8u, .position = 3u, .size = 1u},
    {.field = Field::VIEWPORT_PROJECTION, .name = "fox::gr::Viewport: projection matrix", .value = 0x280u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x22u, .position = 3u, .size = 4u},
    {.field = Field::VIEWPORT_VIEW, .name = "fox::gr::Viewport: view matrix", .value = 0x2C0u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x1Bu, .position = 3u, .size = 4u},
    {.field = Field::VIEWPORT_PREVIOUS_VIEW, .name = "fox::gr::Viewport: previous frame's view matrix", .value = 0x3C0u, .source = Entry::DEFERRED_GEOMETRY_POST_EXEC, .instruction = 0x1F1u, .position = 3u, .size = 4u},
    {.field = Field::VIEWPORT_PREVIOUS_PROJECTION, .name = "fox::gr::Viewport: previous frame's projection matrix", .value = 0x400u, .source = Entry::DEFERRED_GEOMETRY_POST_EXEC, .instruction = 0xDBu, .position = 4u, .size = 4u},
    {.field = Field::VIEWPORT_CAMERA, .name = "fox::gr::Viewport: camera", .value = 0x570u, .source = Entry::DG_INIT_VIEWPORT, .instruction = 0x4Au, .position = 3u, .size = 4u},
    {.field = Field::VIEWPORT_RECTANGLE, .name = "fox::gr::Viewport: rectangle (x, y, width, height)", .value = 0x5D0u, .source = Entry::DG_INIT_VIEWPORT, .instruction = 0x2E1u, .position = 2u, .size = 4u},
    {.field = Field::VIEWPORT_WIDTH, .name = "fox::gr::Viewport: width", .value = 0x5D8u, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0x118u, .position = 3u, .size = 4u},
    {.field = Field::VIEWPORT_HEIGHT, .name = "fox::gr::Viewport: height", .value = 0x5DCu, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0x121u, .position = 3u, .size = 4u},
    {.field = Field::VIEWPORT_FLAGS, .name = "fox::gr::Viewport: flags", .value = 0x6E2u, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0x10Fu, .position = 2u, .size = 4u},
    {.field = Field::VIEWPORT_FLAG_BUILD, .name = "fox::gr::Viewport flags: bit buildRendering requires before it uses the viewport", .value = 0x1u, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0x10Fu, .position = 6u, .size = 1u},
    {.field = Field::VIEWPORT_LOD_SCALE_1, .name = "fox::gr::Viewport: first level-of-detail scale in proportion to the width", .value = 0x608u, .source = Entry::VIEWPORT_CALC_LOD_PARAMETER, .instruction = 0x7Au, .position = 4u, .size = 4u},
    {.field = Field::VIEWPORT_LOD_SCALE_2, .name = "fox::gr::Viewport: second level-of-detail scale in proportion to the width", .value = 0x60Cu, .source = Entry::VIEWPORT_CALC_LOD_PARAMETER, .instruction = 0xF7u, .position = 4u, .size = 4u},
    {.field = Field::VIEWPORT_LOD_SCALE_3, .name = "fox::gr::Viewport: third level-of-detail scale in proportion to the width", .value = 0x610u, .source = Entry::VIEWPORT_CALC_LOD_PARAMETER, .instruction = 0xBDu, .position = 4u, .size = 4u},

    // fox::gr::Render.
    {.field = Field::RENDER_INFO, .name = "fox::gr::Render: render info", .value = 0x98u, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0x5Au, .position = 3u, .size = 4u},
    {.field = Field::RENDER_VIEWPORTS, .name = "fox::gr::Render: first active viewport", .value = 0xA0u, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0xEDu, .position = 3u, .size = 4u},
    {.field = Field::RENDER_FRAME_FLAGS, .name = "fox::gr::Render: frame flags of the build in progress", .value = 0xD0u, .source = Entry::RENDER_BUILD_RENDERING, .instruction = 0x80u, .position = 3u, .size = 4u},
    {.field = Field::FRAME_FLAG_MOTION_VECTORS, .name = "frame flags: bit that asks for motion vectors", .value = 0x1u, .source = Entry::DEFERRED_GEOMETRY_POST_EXEC, .instruction = 0xBFu, .position = 2u, .size = 1u},

    // The backend (fox::gr::dg::DgDx11), its render info and swap chain.
    {.field = Field::BACKEND_WANTED_SIZE, .name = "fox::gr::dg::DgDx11: requested render size", .value = 0x188u, .source = Entry::DG_START, .instruction = 0x42u, .position = 2u, .size = 4u},
    {.field = Field::BACKEND_RENDER_SIZE, .name = "fox::gr::dg::DgDx11: render size", .value = 0x190u, .source = Entry::DG_START, .instruction = 0x48u, .position = 2u, .size = 4u},
    {.field = Field::BACKEND_FLAGS, .name = "fox::gr::dg::DgDx11: flags", .value = 0x198u, .source = Entry::DG_START, .instruction = 0x9u, .position = 2u, .size = 4u},
    {.field = Field::BACKEND_FLAG_RESIZE, .name = "fox::gr::dg::DgDx11 flags: bit that requests a resize", .value = 0x2u, .source = Entry::DG_START, .instruction = 0x39u, .position = 6u, .size = 1u},
    {.field = Field::BACKEND_FLAG_VIDEO_SETTINGS, .name = "fox::gr::dg::DgDx11 flags: bit set while changed video settings wait for Start", .value = 0x4u, .source = Entry::DG_START, .instruction = 0xFu, .position = 2u, .size = 1u},
    {.field = Field::RENDER_INFO_RENDER_SIZE, .name = "fox::gr::dg::RenderInfoDx11: render size", .value = 0x14u, .source = Entry::DG_INIT_RENDER, .instruction = 0x36Cu, .position = 2u, .size = 1u},
    {.field = Field::RENDER_INFO_SWAP_CHAIN, .name = "fox::gr::dg::RenderInfoDx11: swap chain wrapper", .value = 0x20u, .source = Entry::RENDER_INFO_RESIZE_SWAP_CHAIN, .instruction = 0x32Au, .position = 3u, .size = 1u},
    {.field = Field::SWAP_CHAIN_NATIVE, .name = "gn swap chain wrapper: IDXGISwapChain", .value = 0x18u, .source = Entry::SWAP_CHAIN_PRESENT, .instruction = 0x0u, .position = 3u, .size = 1u},

    // Command buffers, their render context and branch records.
    {.field = Field::COMMAND_BUFFER_CONTEXT, .name = "fox::gr::dg::CommandBuffer: render context", .value = 0x8u, .source = Entry::COMMAND_BUFFER_FLUSH_CONSTANT_REGISTER, .instruction = 0x24u, .position = 3u, .size = 1u},
    {.field = Field::COMMAND_BUFFER_CONSTANTS, .name = "fox::gr::dg::CommandBuffer: constant registers", .value = 0x28u, .source = Entry::COMMAND_BUFFER_FLUSH_CONSTANT_REGISTER, .instruction = 0x28u, .position = 3u, .size = 1u},
    {.field = Field::CONTEXT_D3D_CONTEXT, .name = "render context: D3D11 device context", .value = 0x8u, .source = Entry::SHADOW_CONSTANT_REGISTER_FLUSH, .instruction = 0xA0u, .position = 3u, .size = 1u},
    {.field = Field::BRANCH_NODE, .name = "branch subcontext: command list node", .value = 0x10u, .source = Entry::COMMAND_BUFFER_BRANCH, .instruction = 0x52u, .position = 3u, .size = 1u},
    {.field = Field::BRANCH_TARGET, .name = "branch subcontext: target", .value = 0x18u, .source = Entry::COMMAND_BUFFER_BRANCH, .instruction = 0x11Au, .position = 3u, .size = 1u},
    {.field = Field::BRANCH_MATRICES, .name = "branch subcontext: two 4x4 matrices", .value = 0x40u, .source = Entry::COMMAND_BUFFER_BRANCH, .instruction = 0x5Du, .position = 3u, .size = 1u},

    // Depth of field.
    {.field = Field::DEPTH_OF_FIELD_EFFECT, .name = "fox::gr::PluginDepthOfField: effect", .value = 0x68u, .source = Entry::DEPTH_OF_FIELD_MAIN_EXEC, .instruction = 0x32Eu, .position = 3u, .size = 1u},

    // Render targets, their D3D11 objects and the manager that stores them.
    {.field = Field::RENDER_TARGET_TEXTURE, .name = "fox::gr::dg::RenderTargetDx11: texture wrapper", .value = 0x40u, .source = Entry::RENDER_TARGET_INITIALIZE, .instruction = 0x23Eu, .position = 3u, .size = 1u},
    {.field = Field::RENDER_TARGET_SHADER_VIEW, .name = "fox::gr::dg::RenderTargetDx11: shader view wrapper", .value = 0x50u, .source = Entry::RENDER_TARGET_INITIALIZE, .instruction = 0x3CEu, .position = 3u, .size = 1u},
    {.field = Field::TEXTURE_RESOURCE, .name = "gn texture wrapper: ID3D11Resource", .value = 0x10u, .source = Entry::RENDER_TARGET_INITIALIZE, .instruction = 0x242u, .position = 3u, .size = 1u},
    {.field = Field::SHADER_VIEW_OBJECT, .name = "gn shader view wrapper: ID3D11ShaderResourceView", .value = 0x8u, .source = Entry::SHADER_RESOURCE_VIEW_CREATE, .instruction = 0x68u, .position = 3u, .size = 1u},
    {.field = Field::HANDLE_TYPE_MASK, .name = "resource handle: type mask", .value = 0x7Fu, .source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 0x20u, .position = 2u, .size = 1u},
    {.field = Field::HANDLE_TYPE_RENDER_TARGET, .name = "resource handle: render target type", .value = 0xBu, .source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 0x23u, .position = 1u, .size = 1u},
    {.field = Field::HANDLE_INDEX_SHIFT, .name = "resource handle: shift of the entry index", .value = 0x11u, .source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 0x2Bu, .position = 2u, .size = 1u},
    {.field = Field::RESOURCE_ENTRY_SIZE, .name = "render target manager: entry size", .value = 0x70u, .source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 0x30u, .position = 3u, .size = 1u},
    {.field = Field::RESOURCE_MANAGER_ENTRIES, .name = "render target manager: entries", .value = 0x8u, .source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 0x34u, .position = 3u, .size = 1u},
    {.field = Field::RESOURCE_ENTRY_PARAMETER, .name = "render target manager entry: parameter", .value = 0x28u, .source = Entry::RENDER_TARGET_RESTORE_WITH_RESIZE, .instruction = 0x38u, .position = 3u, .size = 1u},
    {.field = Field::RESOURCE_MANAGER_USED, .name = "render target manager: number of entries in use", .value = 0x14u, .source = Entry::RENDER_TARGET_CREATE_RESOURCE, .instruction = 0x19Eu, .position = 2u, .size = 1u},
    {.field = Field::PARAMETER_FORMAT_CODE, .name = "fox::gr::dg::RenderTargetParameter: format code", .value = 0x14u, .source = Entry::GET_BUFFER_FORMAT_FROM_PARAMETER, .instruction = 0x0u, .position = 3u, .size = 1u},

    // Constant banks (fox::gr::dg::ShadowConstantRegister).
    {.field = Field::CONSTANT_BANK_SHIFT, .name = "fox::gr::dg::ShadowConstantRegister: bank record size as a power of two", .value = 0x5u, .source = Entry::SHADOW_CONSTANT_REGISTER_SET_VECTOR, .instruction = 0x2Cu, .position = 3u, .size = 1u},
    {.field = Field::CONSTANT_BANK_DATA, .name = "fox::gr::dg::ShadowConstantRegister bank: CPU data", .value = 0x8u, .source = Entry::SHADOW_CONSTANT_REGISTER_SET_VECTOR, .instruction = 0x38u, .position = 4u, .size = 1u},
    {.field = Field::CONSTANT_BANK_VECTORS, .name = "fox::gr::dg::ShadowConstantRegister bank: number of float4 vectors", .value = 0x18u, .source = Entry::SHADOW_CONSTANT_REGISTER_FLUSH, .instruction = 0xFAu, .position = 3u, .size = 1u},
    {.field = Field::CONSTANT_BANK_COUNT, .name = "fox::gr::dg::ShadowConstantRegister: bank count", .value = 0x108u, .source = Entry::SHADOW_CONSTANT_REGISTER_DUPLICATE, .instruction = 0x74u, .position = 3u, .size = 4u},
    {.field = Field::CONSTANT_BANKS_DIRTY, .name = "fox::gr::dg::ShadowConstantRegister: dirty banks", .value = 0x110u, .source = Entry::SHADOW_CONSTANT_REGISTER_SET_VECTOR, .instruction = 0x45u, .position = 2u, .size = 4u},
    {.field = Field::CONSTANT_BANKS_ACTIVE, .name = "fox::gr::dg::ShadowConstantRegister: active banks", .value = 0x114u, .source = Entry::SHADOW_CONSTANT_REGISTER_SET_VECTOR, .instruction = 0x19u, .position = 2u, .size = 4u},

    // Camera and shader manager.
    {.field = Field::CAMERA_CENTER, .name = "fox::gr::Camera: center", .value = 0x118u, .source = Entry::DG_INIT_VIEWPORT, .instruction = 0x2B2u, .position = 4u, .size = 4u},
    {.field = Field::SHADER_MANAGER_PROJECTION, .name = "fox::gr::dg::ShaderManager: active projection", .value = 0x680u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x29u, .position = 3u, .size = 4u},
    {.field = Field::SHADER_MANAGER_DIRTY, .name = "fox::gr::dg::ShaderManager: first dirty mask", .value = 0x890u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x5Au, .position = 2u, .size = 4u},
    {.field = Field::SHADER_MANAGER_DIRTY_PROJECTION, .name = "fox::gr::dg::ShaderManager: first dirty mask bits a projection commit sets", .value = 0x9u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x5Au, .position = 6u, .size = 1u},
    {.field = Field::SHADER_MANAGER_DIRTY_SECOND, .name = "fox::gr::dg::ShaderManager: second dirty mask", .value = 0x894u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x61u, .position = 2u, .size = 4u},
    {.field = Field::SHADER_MANAGER_DIRTY_SECOND_PROJECTION, .name = "fox::gr::dg::ShaderManager: second dirty mask bits a projection commit sets", .value = 0x8u, .source = Entry::FORWARD_RENDERING_PRE_EXEC, .instruction = 0x61u, .position = 6u, .size = 1u},

    // Draw packets and sky parameters.
    {.field = Field::LIGHT_PACKET_PROJECTION, .name = "local-light draw packet: projection and view", .value = 0x1A0u, .source = Entry::LOCAL_LIGHT_MAIN_EXEC, .instruction = 0xA94u, .position = 4u, .size = 4u},
    {.field = Field::LIGHT_PACKET_RECTANGLE, .name = "local-light draw packet: viewport rectangle", .value = 0x370u, .source = Entry::LOCAL_LIGHT_MAIN_EXEC, .instruction = 0x7D1u, .position = 3u, .size = 4u},
    {.field = Field::DRAW_PACKET_VIEW, .name = "spherical-harmonic lighting and terrain decal draw packet: view", .value = 0x120u, .source = Entry::TERRAIN_DECAL_DRAW_ON_JOB, .instruction = 0xC1u, .position = 3u, .size = 4u},
    {.field = Field::DRAW_PACKET_PROJECTION, .name = "spherical-harmonic lighting and terrain decal draw packet: projection", .value = 0x160u, .source = Entry::TERRAIN_DECAL_DRAW_ON_JOB, .instruction = 0xFDu, .position = 3u, .size = 4u},
    {.field = Field::SKY_PARAMETERS_INVERSE_PROJECTION, .name = "sky shader parameters: inverse projection rows", .value = 0x40u, .source = Entry::SKY_CALC_SHADER_PARAMETERS, .instruction = 0x30Eu, .position = 3u, .size = 1u},

    // Local lights (fox::gr::LightSource) and their parameter blocks.
    {.field = Field::LIGHT_PARAMETERS, .name = "fox::gr::LightSource: parameter block", .value = 0x40u, .source = Entry::LIGHT_HAS_CLIPPING_BOUND, .instruction = 0x0u, .position = 3u, .size = 1u},
    {.field = Field::LIGHT_PARAMETER_FLAGS, .name = "light parameter block: flags", .value = 0x54u, .source = Entry::LIGHT_HAS_CLIPPING_BOUND, .instruction = 0x4u, .position = 2u, .size = 1u},
    {.field = Field::LIGHT_FLAG_CLIPPING_SHIFT, .name = "light parameter flags: position of the bit that turns the clipping box on", .value = 0x2u, .source = Entry::LIGHT_HAS_CLIPPING_BOUND, .instruction = 0x7u, .position = 2u, .size = 1u},
    {.field = Field::LIGHT_BOX_SIZE, .name = "light parameter block: clipping box size, after its center at the block's start", .value = 0x10u, .source = Entry::LIGHT_SET_CLIPPING_BOUND, .instruction = 0xEu, .position = 3u, .size = 1u},
    {.field = Field::LIGHT_BOX_ROTATION, .name = "light parameter block: clipping box rotation", .value = 0x20u, .source = Entry::LIGHT_SET_CLIPPING_BOUND, .instruction = 0x16u, .position = 3u, .size = 1u},

    // The controller that sets the sun's and moon's direction.
    {.field = Field::DIRECTIONAL_LIGHT_FLAGS, .name = "tpp::ef::atmosphere::impl::DirectionalLightController: flags", .value = 0xCCu, .source = Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION, .instruction = 0x1EDu, .position = 2u, .size = 4u},
    {.field = Field::DIRECTIONAL_LIGHT_FLAG_STEPS_SHIFT, .name = "directional light controller flags: position of the bit that moves the light in steps", .value = 0x3u, .source = Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION, .instruction = 0x1F6u, .position = 2u, .size = 1u},
    {.field = Field::DIRECTIONAL_LIGHT_HELD_DIRECTIONS, .name = "tpp::ef::atmosphere::impl::DirectionalLightController: held directions (sun rise, sun set, moon rise, moon set)", .value = 0x10u, .source = Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION, .instruction = 0x95u, .position = 3u, .size = 1u},
    {.field = Field::DIRECTIONAL_LIGHT_SUN_HOLD_ANGLE, .name = "tpp::ef::atmosphere::impl::DirectionalLightController: sun hold angle in degrees", .value = 0x88u, .source = Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION, .instruction = 0x8Cu, .position = 5u, .size = 4u},
    {.field = Field::DIRECTIONAL_LIGHT_MOON_HOLD_ANGLE, .name = "tpp::ef::atmosphere::impl::DirectionalLightController: moon hold angle in degrees", .value = 0x8Cu, .source = Entry::DIRECTIONAL_LIGHT_UPDATE_DIRECTION, .instruction = 0xADu, .position = 5u, .size = 4u},
    {.field = Field::DIRECTIONAL_LIGHT_SOURCE, .name = "tpp::ef::atmosphere::impl::DirectionalLightController: the sun's and moon's light (fox::gr::LightSource)", .value = 0x80u, .source = Entry::DIRECTIONAL_LIGHT_UPDATE_COLOR, .instruction = 0x32Au, .position = 3u, .size = 4u},

    // A directional light's parameter block (fox::gr::dg::DirectionalLightSource).
    {.field = Field::LIGHT_COLOR, .name = "light parameter block: color", .value = 0x30u, .source = Entry::DIRECTIONAL_LIGHT_DEFERRED_PARAMETERS, .instruction = 0xE9u, .position = 4u, .size = 1u},
    {.field = Field::LIGHT_DIRECTIONAL_LAST_READ, .name = "light parameter block: last value a directional light's passes read", .value = 0xD4u, .source = Entry::DIRECTIONAL_LIGHT_DEFERRED_PARAMETERS, .instruction = 0x127u, .position = 5u, .size = 4u},

    // The light found for an object drawn forward (fox::gr::dg::ApproximatedLight).
    {.field = Field::APPROXIMATED_LIGHT_AMBIENT_MEAN, .name = "approximated light: mean of the ambient light from above and below, after half their difference at its start", .value = 0x10u, .source = Entry::APPROXIMATED_LIGHT_SET_SEARCH_RESULT, .instruction = 0xBDu, .position = 3u, .size = 1u},

    // fox::gr::SkyDrawContext.
    {.field = Field::SKY_DRAW_CONTEXT_LIGHT_DIRECTION, .name = "sky draw context: direction the sun's light travels, or the moon's while the sun is down", .value = 0x100u, .source = Entry::SKY_DRAW_CONTEXT_PARAMETERS, .instruction = 0x2Fu, .position = 4u, .size = 4u},
    {.field = Field::SKY_DRAW_CONTEXT_CLOUDINESS, .name = "sky draw context: weight of the cloudy medium in its clear and cloudy blend", .value = 0x1D0u, .source = Entry::SKY_RAYLEIGH_HEIGHT, .instruction = 0x0u, .position = 4u, .size = 4u},
    {.field = Field::SKY_DRAW_CONTEXT_INTENSITY, .name = "sky draw context: pi x the faded lux of the body that lights the sky x the sky color sun scale", .value = 0x1B4u, .source = Entry::SKY_DRAW_CONTEXT_PARAMETERS, .instruction = 0xE2u, .position = 5u, .size = 4u},

    // The values tpp::ef::impl::GetExternalParameters fills for the volumetric fog.
    {.field = Field::FOG_EXTERNAL_PARAMETERS_EXPOSURE, .name = "volumetric fog external parameters: the exposure of the fog's light", .value = 0x50u, .source = Entry::FOG_EXTERNAL_PARAMETERS, .instruction = 0x137u, .position = 4u, .size = 1u},

    // tpp::gm::ScriptVars.
    {.field = Field::SCRIPT_VARS_LOCATION, .name = "tpp::gm::ScriptVars: 16-bit location code (TppDefine.LOCATION_ID)", .value = 0x10u, .source = Entry::SEND_LOCATION_AND_MISSION_CODE, .instruction = 0x1Bu, .position = 3u, .size = 1u},
    {.field = Field::SCRIPT_VARS_MISSION, .name = "tpp::gm::ScriptVars: 16-bit mission code", .value = 0x12u, .source = Entry::SEND_LOCATION_AND_MISSION_CODE, .instruction = 0x17u, .position = 3u, .size = 1u},

    // Unified engine cut and frame state (engine/frame_state.hpp).
    {.field = Field::CAMERA_FLAGS, .name = "fox::gr::Camera: flags", .value = 0x100u, .source = Entry::VIEWPORT_COMPUTE_PERSPECTIVE_PROJECTION, .instruction = 0x685u, .position = 2u, .size = 4u},
    {.field = Field::CAMERA_FLAG_CUT, .name = "fox::gr::Camera flags: one-frame cutscene cut bit", .value = 0x2u, .source = Entry::VIEWPORT_COMPUTE_PERSPECTIVE_PROJECTION, .instruction = 0x68Bu, .position = 2u, .size = 1u},
    {.field = Field::CAMERA_SELECTOR_ACTIVE_CAMERA, .name = "fox::gk::CameraSelector: latest active camera", .value = 0x78u, .source = Entry::CAMERA_SELECTOR_GET_LATEST_ACTIVE_CAMERA, .instruction = 0x2Cu, .position = 3u, .size = 1u},
    {.field = Field::GAME_STATUS_STRIDE, .name = "tpp::gm::GameStatus table: entry stride", .value = 0x78u, .source = Entry::GAME_STATUS_CHECK, .instruction = 0xCu, .position = 3u, .size = 1u},
    {.field = Field::PAUSE_SYSTEM_MASK, .name = "TppPause system: active pause bitmask", .value = 0x8u, .source = Entry::PAUSE_SYSTEM_REBUILD, .instruction = 0x6Fu, .position = 2u, .size = 1u},

    // fox::gk::FadeIo.
    {.field = Field::FADE_IO_DRAW_OBJECT, .name = "fox::gk::FadeIo: the Draw2D object that draws the fade", .value = 0x38u, .source = Entry::FADE_IO_DESTRUCTOR, .instruction = 0x2Au, .position = 3u, .size = 1u},
    {.field = Field::FADE_IO_STATE, .name = "fox::gk::FadeIo: screen fade state", .value = 0xB8u, .source = Entry::FADE_IO_UPDATE, .instruction = 0x1D0u, .position = 2u, .size = 4u},

    // fox::fx::NodeSetupInfoBase, the part of a node's set-up that holds its data.
    {.field = Field::FX_SETUP_INFO_NODE, .name = "effect node set-up: its fox::fx::NodeSetupInfoBase", .value = 0x20u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x5A2u, .position = 3u, .size = 1u},
    {.field = Field::FX_NODE_DATA, .name = "fox::fx::NodeSetupInfoBase: the stored copy of the node's data", .value = 0x8u, .source = Entry::FX_SET_NODE_DATA, .instruction = 0x5Bu, .position = 3u, .size = 1u},
    {.field = Field::FX_NODE_FLAGS, .name = "fox::fx::NodeSetupInfoBase: flags", .value = 0x19u, .source = Entry::FX_SET_NODE_DATA, .instruction = 0x23u, .position = 2u, .size = 1u},
    {.field = Field::FX_NODE_FLAG_STORES_DATA, .name = "fox::fx::NodeSetupInfoBase flags: this set-up stores the node's data", .value = 0x4u, .source = Entry::FX_SET_NODE_DATA, .instruction = 0x23u, .position = 3u, .size = 1u},
    {.field = Field::FX_CONSTANT_BLEND_TYPE, .name = "the data of an FxConstantMaterialNode: its blend type", .value = 0xCu, .source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0xA9u, .position = 4u, .size = 1u},

    // fox::fx::ShaderPoolManager, and where its table has the shaders the particles that give off light use.
    {.field = Field::FX_SHADER_POOL_TABLE, .name = "fox::fx::ShaderPoolManager: table of shaders", .value = 0x28u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x374u, .position = 3u, .size = 1u},
    {.field = Field::FX_SHADER_FAST_DRAW, .name = "effect shader table: Prim_Poly_FastDraw", .value = 0x28u, .source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x611u, .position = 3u, .size = 1u},
    {.field = Field::FX_SHADER_SOFTBLEND, .name = "effect shader table: Prim_Poly_Softblend", .value = 0x48u, .source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x5DAu, .position = 3u, .size = 1u},
    {.field = Field::FX_SHADER_TEXTURE_BLEND, .name = "effect shader table: Prim_Poly_TexAnmSoftBlend", .value = 0x58u, .source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x5A0u, .position = 3u, .size = 1u},
    {.field = Field::FX_SHADER_TRAIL, .name = "effect shader table: Prim_Trail_Softblend", .value = 0x118u, .source = Entry::FX_CONSTANT_SETUP_MATERIAL, .instruction = 0x507u, .position = 3u, .size = 4u},
    {.field = Field::FX_SHADER_FAST_DRAW_DL, .name = "effect shader table: Prim_Poly_FastDraw_DL", .value = 0x70u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x462u, .position = 3u, .size = 1u},
    {.field = Field::FX_SHADER_SOFTBLEND_DL, .name = "effect shader table: Prim_Poly_Softblend_DL", .value = 0x78u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x42Bu, .position = 3u, .size = 1u},
    {.field = Field::FX_SHADER_TEXTURE_BLEND_DL, .name = "effect shader table: Prim_Poly_TexAnmSoftBlend_DL", .value = 0x80u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x3EBu, .position = 3u, .size = 4u},
    {.field = Field::FX_SHADER_TRAIL_DL, .name = "effect shader table: Prim_Trail_Softblend_DL", .value = 0x120u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x397u, .position = 3u, .size = 4u},
    {.field = Field::FX_SHADER_FAST_DRAW_DL_VF, .name = "effect shader table: Prim_Poly_FastDraw_DL_VF", .value = 0x1A8u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x446u, .position = 3u, .size = 4u},
    {.field = Field::FX_SHADER_SOFTBLEND_DL_VF, .name = "effect shader table: Prim_Poly_Softblend_DL_VF", .value = 0x1B0u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x40Fu, .position = 3u, .size = 4u},
    {.field = Field::FX_SHADER_TEXTURE_BLEND_DL_VF, .name = "effect shader table: Prim_Poly_TexAnmSoftBlend_DL_VF", .value = 0x1B8u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x3CFu, .position = 3u, .size = 4u},
    {.field = Field::FX_SHADER_TRAIL_DL_VF, .name = "effect shader table: Prim_Trail_Softblend_DL_VF", .value = 0x258u, .source = Entry::FX_SELF_LIT_SETUP_MATERIAL, .instruction = 0x378u, .position = 3u, .size = 4u},
}};

inline constexpr bool FIELDS_WELL_FORMED = [] {
  for (size_t index = 0u; index < FIELD_COUNT; ++index) {
    if (FIELDS[index].field != static_cast<Field>(index)) return false;
    if (FIELDS[index].size != 1u && FIELDS[index].size != 4u) return false;
  }
  return true;
}();
static_assert(FIELDS_WELL_FORMED, "FIELDS must list every field in the order of Field, each 1 or 4 bytes");

constexpr uint32_t Value(Field field) {
  return FIELDS[static_cast<size_t>(field)].value;
}

// The entries and fields one feature needs. A feature whose entries and fields
// do not all verify stays off, and the menu names it.
struct Requirement {
  std::string_view feature;
  std::span<const Entry> entries;
  std::span<const Field> fields;
};

}  // namespace mgsv::engine

#endif  // RENODX_GAMES_MGSV_ENGINE_BUILD_HPP_
