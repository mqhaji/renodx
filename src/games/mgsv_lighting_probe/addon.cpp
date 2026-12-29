// SPDX-License-Identifier: MIT
// Local diagnostic addon; keep this directory out of commits.

#define ImTextureID ImU64

#include <basetsd.h>
#include <combaseapi.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <d3d11shader.h>
#include <d3dcommon.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgiformat.h>
#include <guiddef.h>
#include <handleapi.h>
#include <libloaderapi.h>
#include <minwindef.h>
#include <processthreadsapi.h>
#include <synchapi.h>
#include <sysinfoapi.h>
#include <winbase.h>
#include <winerror.h>
#include <winnt.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>
#include <include/reshade_api.hpp>
#include <include/reshade_api_device.hpp>
#include <include/reshade_api_pipeline.hpp>
#include <include/reshade_events.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/resource.hpp"
#include "../mgsv/lighting/reflections/probe_api.hpp"
#include "../mgsv/reconstruction/frame_inputs.hpp"
#include "../mgsv/reconstruction/probe_api.hpp"
#include "../mgsv/engine/views.hpp"
#include "../mgsv/shared.h"
#include "command_lists.hpp"
#include "command_tree.hpp"
#include "frame_timeline.hpp"
#include "game_lua.hpp"
#include "gamepad.hpp"
#include "lighting_controls.hpp"
#include "ownership.hpp"
#include "present_watch.hpp"
#include "profiling.hpp"
#include "reflection_reload.hpp"
#include "scene_census.hpp"
#include "screenshot.hpp"
#include "shared_gbuffer.hpp"
#include "stability.hpp"

// The unfinished reflection module can be parked outside the workspace while
// testing the committed shadow addon. Follow the host's actual settings layout.
#if __has_include("../mgsv/reflections/reflections.hpp")
#define MGSV_PROBE_HAS_REFLECTIONS 1
#else
#define MGSV_PROBE_HAS_REFLECTIONS 0
#endif

namespace {

using Microsoft::WRL::ComPtr;
using Json = nlohmann::json;

enum class Stage : uint8_t { UNKNOWN,
                             TRACE,
                             TEMPORAL,
                             FILTER,
                             APPLY,
                             REFLECTION_TRACE,
                             REFLECTION_TEMPORAL,
                             REFLECTION_FILTER,
                             REFLECTION_RESOLVE,
                             BEND_SETUP,
                             BEND_CLEAR,
                             BEND_TRACE,
                             DEPTH_MIPS };
constexpr std::array STAGE_NAMES = {"unknown", "trace", "temporal", "filter", "apply", "reflection_trace", "reflection_temporal", "reflection_filter", "reflection_resolve", "bend_setup", "bend_clear", "bend_trace", "depth_mips"};
constexpr std::array REFLECTION_NAMES = {"reflection_trace", "reflection_temporal", "reflection_filter", "reflection_resolve"};
constexpr std::array SHADOW_PIXEL_HASHES = {0x0636037Au, 0x08292A5Eu, 0x0C708B4Bu, 0x1B5FA666u, 0x1D4DB9C5u, 0x22A2A1C6u, 0x246ED82Cu, 0x3AA3593Bu, 0x3AF9D807u, 0x4671E064u, 0x541068FCu, 0x5AFD2E17u, 0x699E8CD0u, 0x6C006674u, 0x712F7222u, 0x73783915u, 0x77FA7216u, 0x80F0A0BCu, 0x81D871E3u, 0x8E139033u, 0xA54AA716u, 0xB067B01Du, 0xB08273FDu, 0xCF3011AAu, 0xD3CF7256u, 0xD7F4F7B2u, 0xDB15C6F6u, 0xE82F8D58u, 0xFB8F891Fu};
constexpr std::array MATERIAL_COMPOSITE_HASHES = {0x410AE8C5u, 0xC973024Du, 0xBDE1F4CDu, 0x6E29F0ABu, 0x2EA8F13Fu, 0x59B44963u};
constexpr uint32_t AMBIENT_PIXEL_HASH = 0x844CE327u;
constexpr std::array RAIN_MATERIAL_HASHES = {0x2C230875u, 0xC3538951u};
constexpr std::array BEND_NAMES = {"bend_setup", "bend_clear", "bend_trace"};
constexpr std::array SETTING_OFFSETS = {
    std::pair{"diffuse_resolution_divisor", offsetof(ShaderInjectData, diffuse_resolution_divisor)},
    std::pair{"indirect_lighting_debug_view", offsetof(ShaderInjectData, indirect_lighting_debug_view)},
#if MGSV_PROBE_HAS_REFLECTIONS
    std::pair{"reflections_type", offsetof(ShaderInjectData, reflections_type)},
    std::pair{"reflections_debug_view", offsetof(ShaderInjectData, reflections_debug_view)},
#endif
    std::pair{"indirect_lighting_mode", offsetof(ShaderInjectData, indirect_lighting_mode)},
#if MGSV_PROBE_HAS_REFLECTIONS
    std::pair{"reflections_trace_steps", offsetof(ShaderInjectData, reflections_trace_steps)},
    std::pair{"reflections_spatial_enabled", offsetof(ShaderInjectData, reflections_spatial_enabled)},
    std::pair{"reflections_temporal_enabled", offsetof(ShaderInjectData, reflections_temporal_enabled)},
    std::pair{"reflections_history_weight", offsetof(ShaderInjectData, reflections_history_weight)},
    std::pair{"reflections_frame", offsetof(ShaderInjectData, reflections_frame)},
    std::pair{"reflections_temporal_active", offsetof(ShaderInjectData, reflections_temporal_active)},
    std::pair{"reflections_source_encoded", offsetof(ShaderInjectData, reflections_source_encoded)},
#endif
    std::pair{"reconstruction_mode", offsetof(ShaderInjectData, reconstruction_mode)},
    std::pair{"ambient_occlusion_strength", offsetof(ShaderInjectData, ambient_occlusion_strength)},
    std::pair{"diffuse_bounce_strength", offsetof(ShaderInjectData, diffuse_bounce_strength)},
    std::pair{"reflection_strength", offsetof(ShaderInjectData, reflection_strength)},
    std::pair{"specular_occlusion_strength", offsetof(ShaderInjectData, specular_occlusion_strength)},
};
constexpr size_t PIXEL_SHADER_COUNT = 48u;
constexpr std::array<UINT, 5> SPECULAR_OUTPUT_SLOTS = {0u, 3u, 4u, 3u, 1u};
constexpr GUID SHADER_TAG = {.Data1 = 0x47542da3, .Data2 = 0x2aed, .Data3 = 0x4e70, .Data4 = {0xa4, 0x9c, 0x14, 0x0d, 0x6b, 0x7e, 0x22, 0x91}};

struct ShaderTag {
  Stage stage = Stage::UNKNOWN;
  uint32_t byte_count = 0u;
  uint64_t bytecode_fnv1a64 = 14695981039346656037ULL;
  uint32_t generation = 0u;
};

struct ReflectionShaders {
  uint32_t generation = 0u;
  std::array<ComPtr<ID3D11ComputeShader>, 4> shaders;
  Json manifest;
};

struct ReflectionChain {
  ID3D11DeviceContext* context = nullptr;
  std::shared_ptr<const ReflectionShaders> shaders;
};

struct BendShaders {
  uint32_t generation = 0u;
  std::array<ComPtr<ID3D11ComputeShader>, 3> shaders;
};

struct BendChain {
  ID3D11DeviceContext* context = nullptr;
  std::shared_ptr<const BendShaders> shaders;
};

struct ComputeShaderRestore {
  ID3D11DeviceContext* context = nullptr;
  ComPtr<ID3D11ComputeShader> shader;
  ~ComputeShaderRestore() {
    if (context != nullptr) {
      context->CSSetShader(shader.Get(), nullptr, 0u);
    }
  }
};

struct ShaderIdentity {
  Stage stage = Stage::UNKNOWN;
  std::vector<uint8_t> bytecode;
};

struct PixelIdentity {
  uint32_t hash;
  std::string name;
  const char* label;
  std::vector<uint8_t> bytecode;
};
struct PixelReplacement {
  uint32_t hash = 0u;
  ComPtr<ID3D11PixelShader> shader;
};
constexpr GUID VELOCITY_SHADER_TAG = {.Data1 = 0x527f274f, .Data2 = 0x88b5, .Data3 = 0x42d8, .Data4 = {0x9a, 0x41, 0x45, 0xab, 0x09, 0x2a, 0xa3, 0x74}};
constexpr GUID PIXEL_SHADER_TAG = {.Data1 = 0xd8a04468, .Data2 = 0xf5c4, .Data3 = 0x441b, .Data4 = {0xa2, 0x23, 0x49, 0x35, 0x3e, 0xcc, 0x60, 0x59}};

struct Readback {
  ComPtr<ID3D11Resource> staging;
  ComPtr<ID3D11Resource> recorded;
  uint32_t row_bytes = 0u;
  uint32_t rows = 0u;
  Json metadata;
};

struct Capture {
  ComPtr<ID3D11Query> completion;
  ComPtr<ID3D11Query> timing_start;
  ComPtr<ID3D11Query> timing_end;
  ComPtr<ID3D11Query> timing_disjoint;
  ComPtr<ID3D11Resource> current_diffuse;
  ComPtr<ID3D11Resource> current_specular;
  std::vector<Readback> readbacks;
  Json stages = Json::array();
  uint64_t started = GetTickCount64();
  // Set only after End was issued on the actual immediate context.
  bool query_issued = false;
  bool pixel = false;
  bool reflection = false;
  ComPtr<ID3D11DeviceContext> recording_context;
  uint64_t finished_list_id = 0u;
  ComPtr<ID3D11RenderTargetView> pixel_target;
  std::array<ComPtr<ID3D11RenderTargetView>, 2> pixel_aux_targets;

  // Read once after the first execution. Cached lists can overwrite query
  // objects on replay, so export a CPU copy before allowing another execution.
  void ReadPixelTiming(ID3D11DeviceContext* context) {
    if (timing_disjoint == nullptr || stages.empty() || stages[0].contains("gpu_draw_timing")) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock = {};
    context->Flush();
    const uint64_t deadline = GetTickCount64() + 5000u;
    HRESULT ready;
    do {
      ready = context->GetData(timing_disjoint.Get(), &clock, sizeof(clock), 0u);
      if (ready != S_FALSE) break;
      SwitchToThread();
    } while (GetTickCount64() < deadline);
    UINT64 start = 0u;
    UINT64 end = 0u;
    const bool valid = ready == S_OK && clock.Disjoint == 0 && clock.Frequency != 0u
                       && context->GetData(timing_start.Get(), &start, sizeof(start), 0u) == S_OK
                       && context->GetData(timing_end.Get(), &end, sizeof(end), 0u) == S_OK && end >= start;
    stages[0]["gpu_draw_timing"] = {{"valid", valid}, {"frequency", clock.Frequency}};
    if (valid) {
      stages[0]["gpu_draw_timing"]["milliseconds"] = 1000.0 * static_cast<double>(end - start) / static_cast<double>(clock.Frequency);
    }
  }
};

struct State {
  std::shared_mutex mutex;
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* immediate = nullptr;
  bool hooks_installed = false;
  std::array<ShaderIdentity, STAGE_NAMES.size() - 1u> shaders;
  std::array<PixelIdentity, PIXEL_SHADER_COUNT> pixel_shaders = {{{.hash = 0x1FF96E86u, .name = "0x1FF96E86", .label = "Display output"},
                                                                  {.hash = 0xE04D1471u, .name = "0xE04D1471", .label = "Tonemap"},
                                                                  {.hash = 0xC0C26E46u, .name = "0xC0C26E46", .label = "1D LUT tonemap"},
                                                                  {.hash = 0x93A0C8D8u, .name = "0x93A0C8D8", .label = "Depth-tested lens flares"},
                                                                  {.hash = 0x72C1D157u, .name = "0x72C1D157", .label = "Bloom reduction"},
                                                                  {.hash = 0x463195C2u, .name = "0x463195C2", .label = "Bloom bright pass"},
                                                                  {.hash = 0x83272BCBu, .name = "0x83272BCB", .label = "Scene copy"},
                                                                  {.hash = 0xBDE1F4CDu, .name = "0xBDE1F4CD", .label = "Deferred rain"},
                                                                  {.hash = 0x6E29F0ABu, .name = "0x6E29F0AB", .label = "Deferred rain without IR"},
                                                                  {.hash = 0x2EA8F13Fu, .name = "0x2EA8F13F", .label = "Deferred fog"},
                                                                  {.hash = 0x59B44963u, .name = "0x59B44963", .label = "Deferred fog MD"},
                                                                  {.hash = 0x410AE8C5u, .name = "0x410AE8C5", .label = "Deferred filmic"},
                                                                  {.hash = 0xC973024Du, .name = "0xC973024D", .label = "Deferred filmic fog"},
                                                                  {.hash = 0x77E6EA19u, .name = "0x77E6EA19", .label = "Native reflection mask"},
                                                                  {.hash = 0xD6714838u, .name = "0xD6714838", .label = "Native reflection trace"},
                                                                  {.hash = 0xDC3A84C3u, .name = "0xDC3A84C3", .label = "Native reflection composition"},
                                                                  {.hash = 0x93B69040u, .name = "0x93B69040", .label = "Native additive reflection composition"},
                                                                  {.hash = 0xFB8F891Fu, .name = "0xFB8F891F", .label = "Direct sun with cascade shadows"},
                                                                  {.hash = 0xB067B01Du, .name = "0xB067B01D", .label = "Direct sun without cascade shadows"},
                                                                  {.hash = 0x5AFD2E17u, .name = "sun_environment_capture", .label = "Sun and environment with cascade shadows"},
                                                                  {.hash = 0x0C708B4Bu, .name = "0x0C708B4B", .label = "Largest-cascade sun and environment"},
                                                                  {.hash = 0x699E8CD0u, .name = "0x699E8CD0", .label = "Lighting_Point_NA"},
                                                                  {.hash = 0x246ED82Cu, .name = "0x246ED82C", .label = "Lighting_Point_NA_NoSpec"},
                                                                  {.hash = 0xCF3011AAu, .name = "0xCF3011AA", .label = "Lighting_Point_NA_NoSpec_NShdw"},
                                                                  {.hash = 0xA54AA716u, .name = "0xA54AA716", .label = "Lighting_Point_NA_NShdw"},
                                                                  {.hash = 0x6C006674u, .name = "0x6C006674", .label = "Lighting_Spot_NA_Mask"},
                                                                  {.hash = 0x77FA7216u, .name = "0x77FA7216", .label = "Lighting_Spot_NA_Mask_NShdw"},
                                                                  {.hash = 0x3AF9D807u, .name = "0x3AF9D807", .label = "Lighting_Spot_NA_Mask_NSpec"},
                                                                  {.hash = 0xD7F4F7B2u, .name = "0xD7F4F7B2", .label = "Lighting_Spot_NA_Mask_NSpec_NShdw"},
                                                                  {.hash = 0xDB15C6F6u, .name = "0xDB15C6F6", .label = "Lighting_Spot_NA_NoSpec"},
                                                                  {.hash = 0xE82F8D58u, .name = "0xE82F8D58", .label = "Lighting_Spot_NA_NoSpec_NShdw"},
                                                                  {.hash = 0x8E139033u, .name = "0x8E139033", .label = "Lighting_Spot_NA_NShdw"},
                                                                  {.hash = 0x80F0A0BCu, .name = "0x80F0A0BC", .label = "SSLighting2_Point"},
                                                                  {.hash = 0x3AA3593Bu, .name = "0x3AA3593B", .label = "SSLighting2_Point_NoShadow"},
                                                                  {.hash = 0x0636037Au, .name = "0x0636037A", .label = "SSLighting2_Point_NoSpec"},
                                                                  {.hash = 0x541068FCu, .name = "0x541068FC", .label = "SSLighting2_Point_NoSpec_NoShadow"},
                                                                  {.hash = 0x08292A5Eu, .name = "0x08292A5E", .label = "SSLighting2_Spot"},
                                                                  {.hash = 0x1D4DB9C5u, .name = "0x1D4DB9C5", .label = "SSLighting2_Spot"},
                                                                  {.hash = 0x22A2A1C6u, .name = "0x22A2A1C6", .label = "SSLighting2_Spot_Mask"},
                                                                  {.hash = 0x4671E064u, .name = "0x4671E064", .label = "SSLighting2_Spot_Mask_NShdw"},
                                                                  {.hash = 0x1B5FA666u, .name = "0x1B5FA666", .label = "SSLighting2_Spot_Mask_NSpec"},
                                                                  {.hash = 0xB08273FDu, .name = "0xB08273FD", .label = "SSLighting2_Spot_Mask_NSpec_NShdw"},
                                                                  {.hash = 0x73783915u, .name = "0x73783915", .label = "SSLighting2_Spot_NoShadow"},
                                                                  {.hash = 0xD3CF7256u, .name = "0xD3CF7256", .label = "SSLighting2_Spot_NoSpec"},
                                                                  {.hash = 0x81D871E3u, .name = "0x81D871E3", .label = "SSLighting2_Spot_NoSpec_NoShadow"},
                                                                  {.hash = 0x712F7222u, .name = "0x712F7222", .label = "SunLight_DL_ES"},
                                                                  {.hash = 0x2C230875u, .name = "0x2C230875", .label = "Rain material update"},
                                                                  {.hash = 0xC3538951u, .name = "0xC3538951", .label = "Rain material update without IR"}}};
  std::vector<PixelIdentity> material_producers;
  // Every other shader the mod embeds for one of the game's hashes.
  std::vector<PixelIdentity> embedded_shaders;
  bool armed = false;
  uint64_t armed_at = 0u;
  std::shared_ptr<void> capture_event;
  std::shared_ptr<void> reflection_event;
  std::array<std::shared_ptr<void>, PIXEL_SHADER_COUNT> pixel_events;
  std::shared_ptr<void> smaller_display_event;
  bool smaller_display_only = false;
  int pixel_selection = 0;
  std::shared_ptr<Capture> capture;
  std::string status = "Waiting for a D3D11 device";
  std::filesystem::path last_capture;
  std::vector<renodx::utils::detour::Function> installed_hooks;
  std::shared_ptr<void> control_event;
  std::shared_ptr<void> control_ack;
  std::filesystem::path control_directory;
  uint64_t present_count = 0u;
  uint32_t revision = 0u;
  std::shared_ptr<const ReflectionShaders> live_reflections;
  std::shared_ptr<const BendShaders> live_bend;
  std::vector<BendChain> bend_chains;
  uint32_t bend_revision = 0u;
  uint32_t last_recorded_bend_generation = 0u;
  uint64_t recorded_bend_traces = 0u;
  std::vector<PixelReplacement> live_pixels;
  ComPtr<ID3D11VertexShader> velocity_vertex;
  uint32_t velocity_vertex_revision = 0u;
  uint32_t pixel_revision = 0u;
  // Only a handful of recording contexts participate. A short linear list
  // keeps each chain's shader set alive until its resolve has been recorded.
  std::vector<ReflectionChain> reflection_chains;
  uint32_t last_recorded_generation = 0u;
  uint64_t recorded_resolves = 0u;
  std::string capture_request;
  uint64_t capture_ready_present = 0u;
  uint32_t capture_generation = 0u;
  uint32_t last_capture_generation = 0u;
  bool last_capture_generation_verified = false;
};

State state;
std::atomic<bool> observing = false;
std::atomic<uint32_t> pixel_requested = 0u;
std::atomic<bool> reflection_requested = false;
// Once live editing is used, finish any leased chains even after Restore.
std::atomic<bool> reflection_editing = false;
std::atomic<bool> bend_editing = false;
std::atomic<bool> velocity_vertex_editing = false;
std::atomic<uint64_t> velocity_vertex_draws = 0u;
std::atomic<bool> pixel_editing = false;
constexpr uint32_t PIXEL_CAPTURE_PENDING = 0xFFFFFFFFu;
std::atomic<uint32_t> hook_calls = 0u;
using CreateComputeShader = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader**);
using Dispatch = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT);
using DispatchIndirect = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
std::array<DispatchIndirect, 2> original_dispatch_indirect;
CreateComputeShader original_create = nullptr;
Dispatch original_dispatch = nullptr;
Dispatch original_deferred_dispatch = nullptr;
using CreatePixelShader = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
using CreateVertexShader = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
CreateVertexShader original_create_vertex = nullptr;
using Draw = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexed = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawInstanced = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using DrawIndexedInstanced = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using FinishCommandList = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, BOOL, ID3D11CommandList**);
using ExecuteCommandList = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
CreatePixelShader original_create_pixel = nullptr;
std::array<Draw, 2> original_draw;
std::array<DrawIndexed, 2> original_draw_indexed;
std::array<DrawInstanced, 2> original_draw_instanced;
std::array<DrawIndexedInstanced, 2> original_draw_indexed_instanced;
FinishCommandList original_finish = nullptr;
ExecuteCommandList original_execute = nullptr;
ExecuteCommandList original_deferred_execute = nullptr;
using DrawAuto = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*);
std::array<DrawAuto, 2> original_draw_auto;
std::array<std::array<DispatchIndirect, 2>, 2> original_draw_indirect;
using Map = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
using UpdateSubresource = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
using CopyResource = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
using CopySubresourceRegion = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*);
std::array<Map, 2> original_map;
std::array<UpdateSubresource, 2> original_update;
std::array<CopyResource, 2> original_copy;
std::array<CopySubresourceRegion, 2> original_copy_region;
using Unmap = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);
using ClearRenderTarget = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT*);
using ClearDepth = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
std::array<Unmap, 2> original_unmap;
std::array<ClearRenderTarget, 2> original_clear_target;
std::array<ClearDepth, 2> original_clear_depth;
using CopyRegion1 = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*, UINT);
using ClearView = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11View*, const FLOAT*, const D3D11_RECT*, UINT);
std::array<CopyRegion1, 2> original_copy_region1;
std::array<ClearView, 2> original_clear_view;

struct HookCall {
  HookCall() { hook_calls.fetch_add(1u, std::memory_order_acq_rel); }
  ~HookCall() { hook_calls.fetch_sub(1u, std::memory_order_acq_rel); }
  HookCall(const HookCall&) = delete;
  HookCall& operator=(const HookCall&) = delete;
};

void STDMETHODCALLTYPE HookUnmap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource) {
  const HookCall call;
  original_unmap[0](context, resource, subresource);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, resource, nullptr, "Unmap", {{"subresource", subresource}});
  }
}
void STDMETHODCALLTYPE HookDeferredUnmap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource) {
  const HookCall call;
  original_unmap[1](context, resource, subresource);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, resource, nullptr, "Unmap", {{"subresource", subresource}});
  }
}
void STDMETHODCALLTYPE HookClearTarget(ID3D11DeviceContext* context, ID3D11RenderTargetView* view, const FLOAT* color) {
  const HookCall call;
  original_clear_target[0](context, view, color);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    mgsv_probe::stability::Mutation(context, resource.Get(), nullptr, "ClearRenderTargetView", {{"view", reinterpret_cast<uintptr_t>(view)}, {"color", {color[0], color[1], color[2], color[3]}}});
  }
}
void STDMETHODCALLTYPE HookDeferredClearTarget(ID3D11DeviceContext* context, ID3D11RenderTargetView* view, const FLOAT* color) {
  const HookCall call;
  original_clear_target[1](context, view, color);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    mgsv_probe::stability::Mutation(context, resource.Get(), nullptr, "ClearRenderTargetView", {{"view", reinterpret_cast<uintptr_t>(view)}, {"color", {color[0], color[1], color[2], color[3]}}});
  }
}
void STDMETHODCALLTYPE HookClearDepth(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, UINT flags, FLOAT depth, UINT8 stencil) {
  const HookCall call;
  original_clear_depth[0](context, view, flags, depth, stencil);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    mgsv_probe::stability::Mutation(context, resource.Get(), nullptr, "ClearDepthStencilView", {{"view", reinterpret_cast<uintptr_t>(view)}, {"flags", flags}, {"depth", depth}, {"stencil", stencil}});
  }
}
void STDMETHODCALLTYPE HookDeferredClearDepth(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, UINT flags, FLOAT depth, UINT8 stencil) {
  const HookCall call;
  original_clear_depth[1](context, view, flags, depth, stencil);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    mgsv_probe::stability::Mutation(context, resource.Get(), nullptr, "ClearDepthStencilView", {{"view", reinterpret_cast<uintptr_t>(view)}, {"flags", flags}, {"depth", depth}, {"stencil", stencil}});
  }
}

void STDMETHODCALLTYPE HookCopyRegion1(ID3D11DeviceContext1* context, ID3D11Resource* destination, UINT destination_subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT source_subresource, const D3D11_BOX* box, UINT flags) {
  const HookCall call;
  original_copy_region1[0](context, destination, destination_subresource, x, y, z, source, source_subresource, box, flags);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, destination, source, "CopySubresourceRegion1", {{"destination_subresource", destination_subresource}, {"source_subresource", source_subresource}, {"offset", {x, y, z}}, {"flags", flags}, {"box", box != nullptr ? Json{box->left, box->top, box->front, box->right, box->bottom, box->back} : Json()}});
  }
}
void STDMETHODCALLTYPE HookDeferredCopyRegion1(ID3D11DeviceContext1* context, ID3D11Resource* destination, UINT destination_subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT source_subresource, const D3D11_BOX* box, UINT flags) {
  const HookCall call;
  original_copy_region1[1](context, destination, destination_subresource, x, y, z, source, source_subresource, box, flags);
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, destination, source, "CopySubresourceRegion1", {{"destination_subresource", destination_subresource}, {"source_subresource", source_subresource}, {"offset", {x, y, z}}, {"flags", flags}, {"box", box != nullptr ? Json{box->left, box->top, box->front, box->right, box->bottom, box->back} : Json()}});
  }
}
void STDMETHODCALLTYPE HookClearView(ID3D11DeviceContext1* context, ID3D11View* view, const FLOAT* color, const D3D11_RECT* rects, UINT count) {
  const HookCall call;
  original_clear_view[0](context, view, color, rects, count);
  if (!mgsv_probe::stability::active.load(std::memory_order_acquire)) return;
  Json rectangles = Json::array();
  for (UINT index = 0u; index < count; ++index) rectangles.push_back({rects[index].left, rects[index].top, rects[index].right, rects[index].bottom});
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  mgsv_probe::stability::Mutation(context, resource.Get(), nullptr, "ClearView", {{"view", reinterpret_cast<uintptr_t>(view)}, {"color", {color[0], color[1], color[2], color[3]}}, {"rectangles", rectangles}});
}
void STDMETHODCALLTYPE HookDeferredClearView(ID3D11DeviceContext1* context, ID3D11View* view, const FLOAT* color, const D3D11_RECT* rects, UINT count) {
  const HookCall call;
  original_clear_view[1](context, view, color, rects, count);
  if (!mgsv_probe::stability::active.load(std::memory_order_acquire)) return;
  Json rectangles = Json::array();
  for (UINT index = 0u; index < count; ++index) rectangles.push_back({rects[index].left, rects[index].top, rects[index].right, rects[index].bottom});
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  mgsv_probe::stability::Mutation(context, resource.Get(), nullptr, "ClearView", {{"view", reinterpret_cast<uintptr_t>(view)}, {"color", {color[0], color[1], color[2], color[3]}}, {"rectangles", rectangles}});
}

HRESULT STDMETHODCALLTYPE HookMap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource, D3D11_MAP access, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped) {
  const HookCall call;
  const HRESULT result = original_map[0](context, resource, subresource, access, flags, mapped);
  if (SUCCEEDED(result) && access != D3D11_MAP_READ) {
    mgsv_probe::profiling::RecordBufferWrite(context, resource, "Map");
    if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
      mgsv_probe::stability::Mutation(context, resource, nullptr, "MapBegin", {{"subresource", subresource}, {"access", access}, {"flags", flags}});
    }
  }
  return result;
}

HRESULT STDMETHODCALLTYPE HookDeferredMap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource, D3D11_MAP access, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped) {
  const HookCall call;
  const HRESULT result = original_map[1](context, resource, subresource, access, flags, mapped);
  if (SUCCEEDED(result) && access != D3D11_MAP_READ) {
    mgsv_probe::profiling::RecordBufferWrite(context, resource, "Map");
    if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
      mgsv_probe::stability::Mutation(context, resource, nullptr, "MapBegin", {{"subresource", subresource}, {"access", access}, {"flags", flags}});
    }
  }
  return result;
}

void STDMETHODCALLTYPE HookUpdateSubresource(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource, const D3D11_BOX* box, const void* data, UINT row_pitch, UINT depth_pitch) {
  const HookCall call;
  original_update[0](context, resource, subresource, box, data, row_pitch, depth_pitch);
  mgsv_probe::profiling::RecordBufferWrite(context, resource, "UpdateSubresource");
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, resource, nullptr, "UpdateSubresource", {{"subresource", subresource}, {"row_pitch", row_pitch}, {"depth_pitch", depth_pitch}, {"box", box != nullptr ? Json{box->left, box->top, box->front, box->right, box->bottom, box->back} : Json()}});
  }
}

void STDMETHODCALLTYPE HookDeferredUpdateSubresource(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource, const D3D11_BOX* box, const void* data, UINT row_pitch, UINT depth_pitch) {
  const HookCall call;
  original_update[1](context, resource, subresource, box, data, row_pitch, depth_pitch);
  mgsv_probe::profiling::RecordBufferWrite(context, resource, "UpdateSubresource");
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, resource, nullptr, "UpdateSubresource", {{"subresource", subresource}, {"row_pitch", row_pitch}, {"depth_pitch", depth_pitch}, {"box", box != nullptr ? Json{box->left, box->top, box->front, box->right, box->bottom, box->back} : Json()}});
  }
}

void STDMETHODCALLTYPE HookCopyResource(ID3D11DeviceContext* context, ID3D11Resource* destination, ID3D11Resource* source) {
  const HookCall call;
  original_copy[0](context, destination, source);
  mgsv_probe::profiling::RecordBufferWrite(context, destination, "CopyResource");
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, destination, source, "CopyResource");
  }
}

void STDMETHODCALLTYPE HookDeferredCopyResource(ID3D11DeviceContext* context, ID3D11Resource* destination, ID3D11Resource* source) {
  const HookCall call;
  original_copy[1](context, destination, source);
  mgsv_probe::profiling::RecordBufferWrite(context, destination, "CopyResource");
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, destination, source, "CopyResource");
  }
}

void STDMETHODCALLTYPE HookCopySubresourceRegion(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT destination_subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT source_subresource, const D3D11_BOX* source_box) {
  const HookCall call;
  original_copy_region[0](context, destination, destination_subresource, x, y, z, source, source_subresource, source_box);
  mgsv_probe::profiling::RecordBufferWrite(context, destination, "CopySubresourceRegion");
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, destination, source, "CopySubresourceRegion", {{"destination_subresource", destination_subresource}, {"source_subresource", source_subresource}, {"offset", {x, y, z}}, {"box", source_box != nullptr ? Json{source_box->left, source_box->top, source_box->front, source_box->right, source_box->bottom, source_box->back} : Json()}});
  }
}

void STDMETHODCALLTYPE HookDeferredCopySubresourceRegion(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT destination_subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT source_subresource, const D3D11_BOX* source_box) {
  const HookCall call;
  original_copy_region[1](context, destination, destination_subresource, x, y, z, source, source_subresource, source_box);
  mgsv_probe::profiling::RecordBufferWrite(context, destination, "CopySubresourceRegion");
  if (mgsv_probe::stability::active.load(std::memory_order_acquire)) {
    mgsv_probe::stability::Mutation(context, destination, source, "CopySubresourceRegion", {{"destination_subresource", destination_subresource}, {"source_subresource", source_subresource}, {"offset", {x, y, z}}, {"box", source_box != nullptr ? Json{source_box->left, source_box->top, source_box->front, source_box->right, source_box->bottom, source_box->back} : Json()}});
  }
}

// A reply acknowledges a control request. Only a completed capture proves
// GPU execution; dispatch counters below describe CPU recording activity.
void FinishControl(const std::string& request, bool ok, const std::string& message,
                   const std::filesystem::path& capture = {}) {
  Json reply;
  std::filesystem::path directory;
  std::shared_ptr<void> ack;
  {
    const std::unique_lock lock(state.mutex);
    reply = {{"request", request}, {"ok", ok}, {"message", message}, {"process", GetCurrentProcessId()}, {"revision", state.revision}, {"active_generation", state.live_reflections != nullptr ? state.live_reflections->generation : 0u}, {"present_count", state.present_count}, {"last_recorded_generation", state.last_recorded_generation}, {"recorded_resolves", state.recorded_resolves}, {"capture_path", capture.string()}, {"gpu_complete", !capture.empty()}, {"last_capture_path", state.last_capture.string()}, {"last_capture_generation", state.last_capture_generation}, {"gpu_generation_verified", state.last_capture_generation_verified && !capture.empty()}, {"profile", mgsv_probe::profiling::GetStatus()}};
    if (state.live_reflections != nullptr) {
      reply["shaders"] = state.live_reflections->manifest;
    }
    reply["bend_revision"] = state.bend_revision;
    reply["active_bend_generation"] = state.live_bend != nullptr ? state.live_bend->generation : 0u;
    reply["last_recorded_bend_generation"] = state.last_recorded_bend_generation;
    reply["recorded_bend_traces"] = state.recorded_bend_traces;
    reply["pixel_revision"] = state.pixel_revision;
    reply["active_pixel_shaders"] = state.live_pixels.size();
    reply["velocity_vertices"] = {{"live", state.velocity_vertex != nullptr}, {"revision", state.velocity_vertex_revision}, {"draws", velocity_vertex_draws.load(std::memory_order_relaxed)}};
    reply["reflection_pixel_reload_supported"] = true;
    reply["material_pixel_reload_supported"] = true;
    reply["material_producer_reload_count"] = state.material_producers.size();
    reply["embedded_shader_reload_count"] = state.embedded_shaders.size();
    reply["stability"] = mgsv_probe::stability::Status();
    reply["present_watch"] = mgsv_probe::present_watch::Status();
    reply["ownership"] = mgsv_probe::ownership::Status();
    if (state.capture_request == request) {
      state.capture_request.clear();
    }
    directory = state.control_directory;
    ack = state.control_ack;
  }
  if (directory.empty()) return;
  reply["dx12_reflections"] = mgsv_probe::reflection_reload::Status();
  reply["lua"] = mgsv_probe::game_lua::Status();
  reply["gamepad"] = mgsv_probe::gamepad::Status();
  reply["screenshot"] = mgsv_probe::screenshot::Status();
  reply["frame_timeline"] = mgsv_probe::frame_timeline::Status();
  reply["scene_census"] = mgsv_probe::scene_census::Status();
  reply["lighting"] = {{"settings", mgsv_probe::lighting_controls::Settings()}, {"d3d12_timing", mgsv_probe::lighting_controls::Timing()}};
  reply["reconstruction"] = {{"available", false}};
  if (auto* provider = mgsv::reconstruction::probe::shared.data; provider != nullptr) {
    const std::shared_lock lock(provider->mutex);
    if (provider->read != nullptr) {
      mgsv::reconstruction::probe::Status status;
      provider->read(&status);
      reply["reconstruction"] = {{"available", true}, {"revision", status.revision}, {"active_revision", status.active_revision}, {"submitted_revision", status.submitted_revision}, {"pending", status.pending}, {"live", status.live}, {"error", status.error.data()}, {"post_filter", {{"starts", status.post_filter.starts}, {"cuts", status.post_filter.cuts}, {"lists_open_at_start", status.post_filter.lists_open_at_start}, {"unused_starts", status.post_filter.unused_starts}, {"repeated_starts", status.post_filter.repeated_starts}}}};
    }
  }
  if (request.empty() || request.size() > 80u || request.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) {
    throw std::runtime_error("invalid probe request identifier");
  }
  std::filesystem::create_directories(directory / "replies");
  const auto temporary = directory / "replies" / (request + ".tmp");
  const auto published = directory / "replies" / (request + ".json");
  {
    std::ofstream output(temporary, std::ios::binary);
    output << reply.dump(2);
    if (!output) throw std::runtime_error("cannot write probe control reply");
  }
  if (MoveFileExW(temporary.c_str(), published.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
    throw std::runtime_error("cannot publish probe control reply");
  }
  std::filesystem::copy_file(published, temporary, std::filesystem::copy_options::overwrite_existing);
  if (MoveFileExW(temporary.c_str(), (directory / "reply.json").c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
    throw std::runtime_error("cannot publish last probe reply");
  }
  if (ack != nullptr) {
    SetEvent(ack.get());
  }
}

void Fail(const std::string& message) {
  std::shared_ptr<Capture> retired;
  std::string request;
  {
    const std::unique_lock lock(state.mutex);
    state.armed = false;
    retired = std::move(state.capture);
    state.status = message;
    request = state.capture_request;
  }
  observing.store(false, std::memory_order_release);
  pixel_requested.store(0u, std::memory_order_release);
  reflection_requested.store(false, std::memory_order_release);
  reshade::log::message(reshade::log::level::warning, ("MgsvLightingProbe: " + message).c_str());
  if (!request.empty()) {
    try {
      FinishControl(request, false, message);
    } catch (const std::exception& error) {
      reshade::log::message(reshade::log::level::warning, error.what());
    }
  }
}

// Both the file controller and the isolated ReShade fixture use this boundary.
// Compilation happens in the controller process, never on the render thread.
bool ProcessControl(const Json& command) {
  const auto request = command.at("request").get<std::string>();
  try {
    ComPtr<ID3D11Device> device;
    uint32_t revision;
    bool cancel_capture = false;
    {
      const std::shared_lock lock(state.mutex);
      if (!state.hooks_installed || state.device == nullptr) throw std::runtime_error("probe device is not ready");
      device = state.device;
      revision = state.revision;
      const bool busy = state.capture != nullptr || !state.capture_request.empty() || state.armed
                        || pixel_requested.load(std::memory_order_relaxed) != 0u || reflection_requested.load(std::memory_order_relaxed);
      cancel_capture = command.at("action") == "restore" && busy;
      if (command.at("action") != "status" && command.at("action") != "restore" && busy) {
        throw std::runtime_error("another capture is still active");
      }
    }
    const auto action = command.at("action").get<std::string>();
    if (action == "set-setting") {
      const auto error = mgsv_probe::lighting_controls::Set(command.at("key").get<std::string>(), command.at("value").get<float>());
      FinishControl(request, error.empty(), error.empty() ? "Setting changed for this session; the preset is not saved" : error);
      return error.empty();
    }
    if (action == "d3d12-timing") {
      const auto submissions = command.value("frames", 120u);
      if (submissions == 0u || submissions > 6000u) throw std::runtime_error("D3D12 timing supports 1 to 6000 submissions");
      const auto error = mgsv_probe::lighting_controls::RequestTiming(submissions);
      FinishControl(request, error.empty(), error.empty() ? "D3D12 timing requested; query Status for lighting.d3d12_timing" : error);
      return error.empty();
    }
    // Every capture records the settings it ran under.
    Json annotated = command;
    if (action == "ownership" || action == "stability" || action == "present-watch") {
      annotated["provenance"]["settings"] = mgsv_probe::lighting_controls::Settings();
    }
    if (action == "ownership" || action == "cancel-ownership") {
      if (action == "ownership") {
        if (mgsv_probe::profiling::GetStatus().value("active", false) || mgsv_probe::stability::Status().value("active", false)
            || mgsv_probe::present_watch::Status().value("active", false)) throw std::runtime_error("Finish the current capture before observing ownership");
        const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-native-ownership";
        if (!mgsv_probe::ownership::Request(annotated, root)) throw std::runtime_error("Ownership capture is already active");
        try {
          Json inventory = annotated;
          inventory["pixels"] = false;
          inventory["patches"] = false;
          // GPU timestamps around every draw, dispatch and executed list of the
          // same interval, so each node and pass of the tree gets its GPU time.
          inventory["gpu_timing"] = command.value("timing", false);
          if (!mgsv_probe::stability::Request(inventory, root, device.Get())) throw std::runtime_error("Resource inventory is already active");
        } catch (...) {
          mgsv_probe::ownership::Complete("Resource inventory could not start");
          mgsv_probe::stability::Cancel();
          throw;
        }
      } else {
        mgsv_probe::ownership::Complete("Capture canceled");
        mgsv_probe::stability::Cancel();
      }
      FinishControl(request, true, "Ownership request accepted. Status reports both ownership and resource inventory paths");
      return true;
    }
    if (action != "status" && mgsv_probe::ownership::Status().value("active", false)) {
      throw std::runtime_error("Finish or cancel ownership capture before other probe operations");
    }
    if (action == "plugin-timing") {
      const auto frames = command.value("frames", 60u);
      if (frames == 0u || frames > 600u) throw std::runtime_error("Plugin timing supports 1 to 600 frames");
      const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-plugin-timing";
      if (!mgsv_probe::plugin_scope::RequestTiming(frames, root)) throw std::runtime_error("Plugin timing is already active");
      FinishControl(request, true, "Plugin timing request accepted; query Status for ownership.plugin_timing");
      return true;
    }
    if (action == "frame-timeline") {
      const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-frame-timeline";
      mgsv_probe::frame_timeline::Request(device.Get(), command.value("frames", 60u), root);
      FinishControl(request, true, "Frame timeline accepted; query Status for frame_timeline");
      return true;
    }
    if (action == "scene-census") {
      const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-scene-census";
      mgsv_probe::scene_census::Request(command.value("frames", 1u), command.value("palettes", false), root);
      FinishControl(request, true, "Scene census accepted; query Status for scene_census");
      return true;
    }
    if (action == "present-watch" || action == "cancel-present-watch") {
      if (action == "present-watch") {
        if (mgsv_probe::profiling::GetStatus().value("active", false) || mgsv_probe::stability::Status().value("active", false)) {
          throw std::runtime_error("finish other observation before Present watch");
        }
        const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-present-watch";
        if (!mgsv_probe::present_watch::Request(annotated, root)) throw std::runtime_error("a Present watch is already active");
      } else {
        mgsv_probe::present_watch::Cancel();
      }
      FinishControl(request, true, "Present watch request accepted; query Status for completion");
      return true;
    }
    if (action != "status" && mgsv_probe::present_watch::Status().value("active", false)) {
      throw std::runtime_error("finish or cancel Present watch before other probe operations");
    }
    if (action == "stability" || action == "mark-stability" || action == "cancel-stability") {
      if (action == "stability") {
        if (mgsv_probe::profiling::GetStatus().value("active", false)) throw std::runtime_error("finish profiling before stability capture");
        const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-stability-probe";
        if (!mgsv_probe::stability::Request(annotated, root)) throw std::runtime_error("a stability capture is already active");
      } else if (action == "mark-stability") {
        mgsv_probe::stability::Mark(command.value("label", std::string("visible flash")));
      } else {
        mgsv_probe::stability::Cancel();
      }
      FinishControl(request, true, "Stability request accepted; query Status for completion and omissions");
      return true;
    }
    if (action != "status" && mgsv_probe::stability::Status().value("active", false)) {
      throw std::runtime_error("finish or cancel stability observation before other probe operations");
    }
    if (cancel_capture) {
      Fail("Capture canceled by Restore; native work is retained");
    }
    if (action == "status") {
      FinishControl(request, true, "Ready");
      return true;
    }
    if (action == "profile-shadows") {
      const bool accepted = mgsv_probe::profiling::Request();
      FinishControl(request, accepted, accepted ? "One timing interval requested" : "A timing interval is already active");
      return accepted;
    }
    if (action == "reload-reconstruction" || action == "restore-reconstruction") {
      if (mgsv_probe::profiling::GetStatus().value("active", false)) throw std::runtime_error("Finish profiling before reloading reconstruction");
      {
        mgsv::reconstruction::probe::Request reload = {.expected_revision = command.at("expected_revision").get<uint64_t>(),
                                                       .restore = command.at("action") == "restore-reconstruction"};
        std::vector<uint8_t> bytes;
        if (!reload.restore) {
          const auto path = command.at("bundle").get<std::filesystem::path>();
          nlohmann::json bundle;
          std::ifstream manifest(path);
          manifest >> bundle;
          if (!manifest || bundle.at("generation").get<uint64_t>() != reload.expected_revision + 1u
              || bundle.at("shaders").size() != 1u) throw std::runtime_error("Invalid reconstruction shader set");
          const auto& entry = bundle.at("shaders").at(0u);
          std::ifstream file(path.parent_path() / entry.at("file").get<std::filesystem::path>(), std::ios::binary | std::ios::ate);
          const auto size = (file ? static_cast<size_t>(file.tellg()) : 0u);
          if (size == 0u || size > 16u * 1024u * 1024u || size != entry.at("bytes").get<size_t>()) throw std::runtime_error("Invalid reconstruction bytecode size");
          bytes.resize(size);
          file.seekg(0);
          file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
          if (!file || renodx::utils::hash::ComputeCRC32(bytes.data(), bytes.size()) != entry.at("crc32").get<uint32_t>()) throw std::runtime_error("Reconstruction bytecode identity mismatch");

          // The host keeps its existing bindings and textures. Reject a shader that
          // would require a new CPU layout before it can reach the rendering thread.
          const std::shared_ptr<void> compiler(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* module) {
            if (module != nullptr) {
              FreeLibrary(static_cast<HMODULE>(module));
            }
          });
          using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
          const auto reflect = reinterpret_cast<Reflect>(compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DReflect") : nullptr);
          if (reflect == nullptr) throw std::runtime_error("D3DReflect is unavailable");
          Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
          if (FAILED(reflect(bytes.data(), bytes.size(), IID_PPV_ARGS(&reflection)))) throw std::runtime_error("Cannot inspect reconstruction shader");
          D3D11_SHADER_DESC description = {};
          UINT x = 0u;
          UINT y = 0u;
          UINT z = 0u;
          if (FAILED(reflection->GetDesc(&description)) || D3D11_SHVER_GET_TYPE(description.Version) != D3D11_SHVER_COMPUTE_SHADER
              || reflection->GetThreadGroupSize(&x, &y, &z) != 64u || x != 8u || y != 8u || z != 1u) throw std::runtime_error("Reconstruction requires an 8 by 8 compute shader");
          for (UINT index = 0u; index < description.BoundResources; ++index) {
            D3D11_SHADER_INPUT_BIND_DESC binding = {};
            if (FAILED(reflection->GetResourceBindingDesc(index, &binding)) || binding.BindCount != 1u) throw std::runtime_error("Invalid reconstruction binding");
            switch (binding.Type) {
              case D3D_SIT_CBUFFER: {
                D3D11_SHADER_BUFFER_DESC buffer = {};
                if (binding.BindPoint != 0u || FAILED(reflection->GetConstantBufferByName(binding.Name)->GetDesc(&buffer)) || buffer.Size != sizeof(mgsv::reconstruction::PrepareConstants)) throw std::runtime_error("Reconstruction constants changed");
                break;
              }
              case D3D_SIT_TEXTURE:
              case D3D_SIT_UAV_RWTYPED:
                if (binding.BindPoint >= 4u || binding.Dimension != D3D_SRV_DIMENSION_TEXTURE2D) throw std::runtime_error("Reconstruction texture layout changed");
                break;
              default:
                throw std::runtime_error("Unsupported reconstruction binding");
            }
          }
          reload.code = bytes.data();
          reload.size = bytes.size();
          // Register edited bytes before creation so subsequent captures retain the
          // same preparation selector instead of losing the stage after each edit.
          const std::unique_lock lock(mgsv_probe::stability::state.mutex);
          if (std::ranges::none_of(mgsv_probe::stability::state.references, [&](const auto& reference) { return reference.bytes == bytes; })) {
            mgsv_probe::stability::state.references.push_back({.name = "prepare_reconstruction", .bytes = bytes, .fingerprint = mgsv_probe::stability::Fingerprint(bytes.data(), bytes.size())});
          }
        }
        if (mgsv::reconstruction::probe::shared.data == nullptr) throw std::runtime_error("Reconstruction provider is unavailable");
        const std::shared_lock lock(mgsv::reconstruction::probe::shared.data->mutex);
        mgsv::reconstruction::probe::Status status;
        if (mgsv::reconstruction::probe::shared.data->request == nullptr || !mgsv::reconstruction::probe::shared.data->request(&reload, &status)) throw std::runtime_error("Reconstruction update rejected; query status and retry");
      }
      FinishControl(request, true, "Reconstruction update queued; query reconstruction for installation and submission");
      return true;
    }
    if (action == "capture-reflection-camera") {
      if (mgsv_probe::profiling::GetStatus().value("active", false)) throw std::runtime_error("Finish profiling before capturing reflection cameras");
      const bool pixels = command.value("pixels", false);
      if (pixels) {
        const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-stability-probe";
        if (!mgsv_probe::stability::Request(command, root)) throw std::runtime_error("A stability capture is already active");
      }
      try {
        mgsv_probe::reflection_reload::Process(command);
      } catch (...) {
        if (pixels) {
          mgsv_probe::stability::Cancel();
        }
        throw;
      }
      FinishControl(request, true, "Reflection camera capture requested; query dx12_reflections and stability for completion");
      return true;
    }
    if (action == "screenshot") {
      mgsv_probe::screenshot::Request(std::filesystem::path(command.at("path").get<std::string>()));
      FinishControl(request, true, "Screenshot requested; screenshot.taken advances once the next frame is saved");
      return true;
    }
    if (action == "lua") {
      mgsv_probe::game_lua::Queue(command.at("code").get<std::string>());
      FinishControl(request, true, "Lua chunk queued; lua.completed reaches lua.queued once the game has run it");
      return true;
    }
    if (action == "gamepad") {
      mgsv_probe::gamepad::Play(command.at("steps"));
      FinishControl(request, true, "Controller script started; gamepad.reads counts the game's reads");
      return true;
    }
    if (action == "live-shaders") {
      // The lighting shaders as the last shader build compiled them; the game
      // addon recreates the passes whose bytes changed at its next frame.
      if (mgsv::rendering::probe::shared.data == nullptr) throw std::runtime_error("Lighting controls are unavailable");
      const auto embed = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/mgsv.include/embed";
      std::vector<std::pair<std::string, std::vector<uint8_t>>> shaders;
      for (const auto& name : command.at("shaders")) {
        std::ifstream file(embed / (name.get<std::string>() + ".cso"), std::ios::binary);
        if (!file) throw std::runtime_error("No compiled shader " + name.get<std::string>() + " in " + embed.string());
        shaders.emplace_back(name.get<std::string>(), std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {}));
      }
      const std::shared_lock lock(mgsv::rendering::probe::shared.data->mutex);
      if (mgsv::rendering::probe::shared.data->replace_shader == nullptr) throw std::runtime_error("The installed addon cannot replace shaders; install a newer build");
      for (const auto& [name, bytes] : shaders) {
        mgsv::rendering::probe::shared.data->replace_shader(name.c_str(), bytes.data(), bytes.size());
      }
      FinishControl(request, true, std::format("Sent {} shaders; changed passes are recreated at the next frame", shaders.size()));
      return true;
    }
    if (action == "reload-dx12-reflections" || action == "restore-dx12-reflections" || action == "configure-reflection-denoiser") {
      if (mgsv_probe::profiling::GetStatus().value("active", false)) throw std::runtime_error("Finish profiling before reloading reflections");
      mgsv_probe::reflection_reload::Process(command);
      FinishControl(request, true, "Reflection update queued; query dx12_reflections for installation and submission");
      return true;
    }
    if (action == "reload-velocity-vertices" || action == "restore-velocity-vertices") {
      ComPtr<ID3D11VertexShader> replacement;
      if (action == "reload-velocity-vertices") {
        std::ifstream file(command.at("file").get<std::filesystem::path>(), std::ios::binary | std::ios::ate);
        const auto size = file ? static_cast<size_t>(file.tellg()) : 0u;
        if (size == 0u || size > 1024u * 1024u) throw std::runtime_error("invalid velocity vertex bytecode size");
        std::vector<uint8_t> code(size);
        file.seekg(0);
        file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(size));
        if (!file || renodx::utils::hash::ComputeCRC32(code.data(), code.size()) != command.at("crc32").get<uint32_t>()) throw std::runtime_error("velocity vertex bytecode does not match request");
        // The GPU fixture checks motion arithmetic and unchanged raster output.
        // Restrict this diagnostic to a VS with the native velocity interface.
        ComPtr<ID3D11ShaderReflection> reflection;
        const std::shared_ptr<void> compiler(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* module) {
          if (module != nullptr) {
            FreeLibrary(static_cast<HMODULE>(module));
          }
        });
        using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
        const auto reflect = reinterpret_cast<Reflect>(compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DReflect") : nullptr);
        if (reflect == nullptr) throw std::runtime_error("D3DReflect is unavailable");
        if (FAILED(reflect(code.data(), code.size(), IID_PPV_ARGS(&reflection)))) throw std::runtime_error("velocity vertex reflection unavailable");
        D3D11_SHADER_DESC description = {};
        reflection->GetDesc(&description);
        if (D3D11_SHVER_GET_TYPE(description.Version) != D3D11_SHVER_VERTEX_SHADER || description.OutputParameters != 8u) throw std::runtime_error("velocity vertex interface changed");
        constexpr std::array masks = {15u, 15u, 3u, 12u, 7u, 7u, 7u, 15u};
        constexpr std::array registers = {0u, 1u, 2u, 2u, 3u, 4u, 5u, 6u};
        constexpr std::array semantics = {"SV_Position", "COLOR", "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD"};
        constexpr std::array indices = {0u, 0u, 0u, 9u, 5u, 6u, 7u, 8u};
        for (UINT index = 0u; index < masks.size(); ++index) {
          D3D11_SIGNATURE_PARAMETER_DESC parameter = {};
          reflection->GetOutputParameterDesc(index, &parameter);
          if (parameter.Register != registers[index] || parameter.Mask != masks[index] || parameter.SemanticIndex != indices[index]
              || std::strcmp(parameter.SemanticName, semantics[index]) != 0 || parameter.ComponentType != D3D_REGISTER_COMPONENT_FLOAT32) throw std::runtime_error("velocity vertex output signature changed");
        }
        if (FAILED(device->CreateVertexShader(code.data(), code.size(), nullptr, &replacement))) throw std::runtime_error("cannot create velocity vertex diagnostic");
      }
      {
        const std::unique_lock lock(state.mutex);
        if (command.at("expected_revision").get<uint32_t>() != state.velocity_vertex_revision) throw std::runtime_error("stale velocity vertex request");
        state.velocity_vertex = std::move(replacement);
        ++state.velocity_vertex_revision;
        velocity_vertex_editing.store(state.velocity_vertex != nullptr, std::memory_order_release);
      }
      FinishControl(request, true, "Velocity vertex diagnostic updated");
      return true;
    }
    if (action == "reload-pixels" || action == "restore-pixels") {
      uint32_t pixel_revision;
      std::vector<PixelReplacement> replacement;
      {
        const std::shared_lock lock(state.mutex);
        pixel_revision = state.pixel_revision;
        if (action == "reload-pixels") {
          replacement = state.live_pixels;
        }
      }
      if (command.at("expected_revision").get<uint32_t>() != pixel_revision) throw std::runtime_error("stale pixel reload or restore request");
      if (action == "reload-pixels") {
        std::vector<uint32_t> requested_hashes;
        const auto path = command.at("bundle").get<std::filesystem::path>();
        Json manifest;
        std::ifstream input(path);
        input >> manifest;
        if (!input || manifest.at("generation").get<uint32_t>() != pixel_revision + 1u
            || manifest.at("settings_bytes").get<size_t>() != sizeof(ShaderInjectData)
            || manifest.at("shaders").empty()) throw std::runtime_error("incompatible pixel shader bundle");
        const std::shared_ptr<void> compiler(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* module) {
          if (module != nullptr) {
            FreeLibrary(static_cast<HMODULE>(module));
          }
        });
        using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
        const auto reflect = reinterpret_cast<Reflect>(compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DReflect") : nullptr);
        if (reflect == nullptr) throw std::runtime_error("D3DReflect is unavailable");
        using Disassemble = HRESULT(WINAPI*)(LPCVOID, SIZE_T, UINT, LPCSTR, ID3DBlob**);
        const auto disassemble = reinterpret_cast<Disassemble>(GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DDisassemble"));
        if (disassemble == nullptr) throw std::runtime_error("D3DDisassemble is unavailable");
        for (const auto& record : manifest.at("shaders")) {
          const auto hash = record.at("hash").get<uint32_t>();
          bool material_producer = false;
          std::string identity_name;
          std::vector<uint8_t> reference_code;
          {
            const std::shared_lock lock(state.mutex);
            if (const auto identity = std::ranges::find(state.material_producers, hash, &PixelIdentity::hash); identity != state.material_producers.end()) {
              material_producer = true;
              identity_name = identity->name;
              reference_code = identity->bytecode;
            } else if (const auto identity = std::ranges::find(state.pixel_shaders, hash, &PixelIdentity::hash); identity != state.pixel_shaders.end()) {
              identity_name = identity->name;
              reference_code = identity->bytecode;
            } else if (const auto identity = std::ranges::find(state.embedded_shaders, hash, &PixelIdentity::hash); identity != state.embedded_shaders.end()) {
              identity_name = identity->name;
              reference_code = identity->bytecode;
            }
          }
          if (identity_name.empty()) throw std::runtime_error("Pixel reload is limited to shaders the mod embeds");
          const bool rain_material = std::ranges::find(RAIN_MATERIAL_HASHES, hash) != RAIN_MATERIAL_HASHES.end();
          if (std::ranges::find(requested_hashes, hash) != requested_hashes.end()) {
            throw std::runtime_error("Pixel shader bundle contains a duplicate identity");
          }
          requested_hashes.push_back(hash);
          const auto filename = record.at("file").get<std::string>();
          if (filename.find_first_of("/\\:") != std::string::npos) throw std::runtime_error("pixel bytecode must be in its bundle directory");
          std::ifstream file(path.parent_path() / filename, std::ios::binary | std::ios::ate);
          const auto size = file ? static_cast<size_t>(file.tellg()) : 0u;
          if (size == 0u || size > 16u * 1024u * 1024u) throw std::runtime_error("invalid pixel bytecode size");
          std::vector<uint8_t> code(size);
          file.seekg(0);
          file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(size));
          if (!file || code.size() != record.at("bytes").get<size_t>()
              || renodx::utils::hash::ComputeCRC32(code.data(), code.size()) != record.at("crc32").get<uint32_t>()) throw std::runtime_error("pixel bytecode does not match bundle");
          ComPtr<ID3D11ShaderReflection> reflection;
          if (FAILED(reflect(code.data(), code.size(), __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(reflection.GetAddressOf())))) throw std::runtime_error("pixel shader has no reflection");
          D3D11_SHADER_DESC description = {};
          ComPtr<ID3D11ShaderReflection> reference_reflection;
          D3D11_SHADER_DESC reference_description = {};
          if (reference_code.empty()
              || FAILED(reflection->GetDesc(&description))
              || FAILED(reflect(reference_code.data(), reference_code.size(), __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(reference_reflection.GetAddressOf())))
              || FAILED(reference_reflection->GetDesc(&reference_description))) throw std::runtime_error("canonical pixel reference is unavailable");
          if (D3D11_SHVER_GET_TYPE(description.Version) != D3D11_SHVER_PIXEL_SHADER
              || description.InputParameters != reference_description.InputParameters
              || description.OutputParameters != reference_description.OutputParameters) throw std::runtime_error("pixel shader signature changed");
          // Compare actual layout, not which components the optimizer reads.
          // A source edit may use a previously unused component of the same
          // declared input; it must never require another vertex-output layout.
          const auto match_signature = [&](bool inputs, UINT count) {
            for (UINT index = 0u; index < count; ++index) {
              D3D11_SIGNATURE_PARAMETER_DESC candidate = {};
              D3D11_SIGNATURE_PARAMETER_DESC canonical = {};
              const HRESULT candidate_result = (inputs ? reflection->GetInputParameterDesc(index, &candidate) : reflection->GetOutputParameterDesc(index, &candidate));
              const HRESULT canonical_result = (inputs ? reference_reflection->GetInputParameterDesc(index, &canonical) : reference_reflection->GetOutputParameterDesc(index, &canonical));
              if (FAILED(candidate_result) || FAILED(canonical_result)
                  || std::strcmp(candidate.SemanticName, canonical.SemanticName) != 0
                  || candidate.SemanticIndex != canonical.SemanticIndex || candidate.Register != canonical.Register
                  || candidate.SystemValueType != canonical.SystemValueType || candidate.ComponentType != canonical.ComponentType
                  || candidate.Mask != canonical.Mask || candidate.Stream != canonical.Stream || candidate.MinPrecision != canonical.MinPrecision) {
                throw std::runtime_error(inputs ? "pixel input differs from its canonical signature" : "pixel output differs from its canonical signature");
              }
              if (!inputs && (material_producer || rain_material)) {
                const UINT owner = (rain_material ? 3u : 4u);
                if (candidate.SystemValueType != D3D_NAME_TARGET || candidate.SemanticIndex != index || candidate.Mask != 15u
                    || candidate.ComponentType != (index == owner ? D3D_REGISTER_COMPONENT_UINT32 : D3D_REGISTER_COMPONENT_FLOAT32)) {
                  throw std::runtime_error("material output roles changed");
                }
              }
            }
          };
          match_signature(true, description.InputParameters);
          match_signature(false, description.OutputParameters);
          if ((material_producer && description.OutputParameters != 5u)
              || (rain_material && description.OutputParameters != 4u)) throw std::runtime_error("material output count changed");
          // Release bytecode intentionally strips RDEF. D3DReflect still reads
          // its signatures, but zero reflected resources does not mean it has
          // no bindings. Check the executable declarations for every candidate,
          // including a stripped candidate, before using optional metadata.
          const auto get_declarations = [disassemble](const std::vector<uint8_t>& bytecode) {
            ComPtr<ID3DBlob> assembly;
            if (FAILED(disassemble(bytecode.data(), bytecode.size(), 0u, nullptr, &assembly))) throw std::runtime_error("cannot inspect pixel resource declarations");
            std::istringstream lines(std::string(static_cast<const char*>(assembly->GetBufferPointer()), assembly->GetBufferSize()));
            std::vector<std::string> declarations;
            for (std::string line; std::getline(lines, line);) {
              const auto first = line.find_first_not_of(" \t");
              if (first == std::string::npos) continue;
              line.erase(0u, first);
              if (!line.starts_with("dcl_") || line.starts_with("dcl_input") || line.starts_with("dcl_output")
                  || line.starts_with("dcl_temps") || line.starts_with("dcl_indexableTemp") || line.starts_with("dcl_globalFlags")) continue;
              line.erase(line.find_last_not_of(" \t\r") + 1u);
              declarations.push_back(std::move(line));
            }
            return declarations;
          };
          const auto canonical_declarations = get_declarations(reference_code);
          for (const auto& declaration : get_declarations(code)) {
            if (std::ranges::find(canonical_declarations, declaration) != canonical_declarations.end()) continue;
            // The stripped CB declaration records its accessed row count, not
            // the full source struct. A smaller accessed range is safe; a larger
            // one needs a new canonical build that proves the host supplies it.
            bool bounded = false;
            if (declaration.starts_with("dcl_constantbuffer ")) {
              const auto first = declaration.find('[');
              const auto last = declaration.find(']', first);
              UINT rows = 0u;
              if (first != std::string::npos && last != std::string::npos) {
                const auto parsed = std::from_chars(declaration.data() + first + 1u, declaration.data() + last, rows);
                if (parsed.ec == std::errc{} && parsed.ptr == declaration.data() + last) {
                  for (const auto& canonical : canonical_declarations) {
                    if (!canonical.starts_with(declaration.substr(0u, first + 1u))) continue;
                    const auto end = canonical.find(']', first);
                    if (end == std::string::npos || declaration.substr(last) != canonical.substr(end)) continue;
                    UINT available = 0u;
                    const auto range = std::from_chars(canonical.data() + first + 1u, canonical.data() + end, available);
                    if (range.ec == std::errc{} && range.ptr == canonical.data() + end && rows <= available) {
                      bounded = true;
                      break;
                    }
                  }
                }
              }
            }
            if (!bounded) throw std::runtime_error("pixel resource declaration differs from its canonical program: " + declaration);
          }
          // The matching host already binds these resources. Permit unused
          // bindings to disappear, but reject any new slot, resource type or
          // constant-buffer size instead of silently sampling an unrelated view.
          std::vector<D3D11_SHADER_INPUT_BIND_DESC> canonical_bindings(reference_description.BoundResources);
          for (UINT index = 0u; index < reference_description.BoundResources; ++index) {
            if (FAILED(reference_reflection->GetResourceBindingDesc(index, &canonical_bindings[index]))) throw std::runtime_error("cannot inspect canonical pixel bindings");
          }
          for (UINT index = 0u; reference_description.BoundResources != 0u && index < description.BoundResources; ++index) {
            D3D11_SHADER_INPUT_BIND_DESC binding = {};
            if (FAILED(reflection->GetResourceBindingDesc(index, &binding))) throw std::runtime_error("cannot inspect pixel bindings");
            const auto canonical = std::ranges::find_if(canonical_bindings, [&binding](const auto& known) {
              return known.Type == binding.Type && known.BindPoint == binding.BindPoint;
            });
            if (canonical == canonical_bindings.end() || binding.BindCount != canonical->BindCount
                || binding.Dimension != canonical->Dimension || binding.ReturnType != canonical->ReturnType
                || binding.NumSamples != canonical->NumSamples
                || ((binding.uFlags ^ canonical->uFlags) & D3D_SIF_COMPARISON_SAMPLER) != 0u) {
              throw std::runtime_error(std::string("unsupported pixel shader binding: ") + binding.Name);
            }
            if (binding.Type == D3D_SIT_CBUFFER) {
              D3D11_SHADER_BUFFER_DESC candidate_buffer = {};
              D3D11_SHADER_BUFFER_DESC canonical_buffer = {};
              if (FAILED(reflection->GetConstantBufferByName(binding.Name)->GetDesc(&candidate_buffer))
                  || FAILED(reference_reflection->GetConstantBufferByName(canonical->Name)->GetDesc(&canonical_buffer))
                  || candidate_buffer.Size != canonical_buffer.Size) throw std::runtime_error("pixel constant-buffer layout changed");
            }
          }
          // Register edited bytes before creation. Bounded captures retain the
          // same shader selector after a live edit instead of losing the pass.
          {
            const std::unique_lock lock(mgsv_probe::stability::state.mutex);
            auto& references = mgsv_probe::stability::state.references;
            const auto known = std::ranges::find(references, code, &mgsv_probe::stability::Reference::bytes);
            if (known == references.end()) {
              references.push_back({.name = identity_name, .bytes = code, .fingerprint = mgsv_probe::stability::Fingerprint(code.data(), code.size()), .aliases = {}});
            } else if (known->name != identity_name && std::ranges::find(known->aliases, identity_name) == known->aliases.end()) {
              known->aliases.emplace_back(identity_name);
            }
          }
          PixelReplacement entry = {.hash = hash};
          if (FAILED(device->CreatePixelShader(code.data(), code.size(), nullptr, &entry.shader))) throw std::runtime_error("cannot create pixel shader replacement");
          entry.shader->SetPrivateData(PIXEL_SHADER_TAG, sizeof(hash), &hash);
          if (auto previous = std::ranges::find(replacement, hash, &PixelReplacement::hash); previous != replacement.end()) {
            *previous = std::move(entry);
          } else {
            replacement.push_back(std::move(entry));
          }
        }
      }
      {
        const std::unique_lock lock(state.mutex);
        if (state.device != device.Get() || state.pixel_revision != pixel_revision) throw std::runtime_error("pixel device or revision changed");
        replacement.swap(state.live_pixels);
        ++state.pixel_revision;
        pixel_editing.store(!state.live_pixels.empty(), std::memory_order_release);
      }
      FinishControl(request, true, "Pixel replacements selected for new recording; cached native work retains its recorded shaders");
      return true;
    }
    if (action == "reload-bend" || action == "restore-bend") {
      uint32_t bend_revision;
      {
        const std::shared_lock lock(state.mutex);
        bend_revision = state.bend_revision;
      }
      std::shared_ptr<BendShaders> replacement;
      std::shared_ptr<const BendShaders> retired_bundle;
      if (action == "reload-bend") {
        if (command.at("expected_revision").get<uint32_t>() != bend_revision) throw std::runtime_error("stale Bend reload request");
        const auto path = command.at("bundle").get<std::filesystem::path>();
        Json manifest;
        std::ifstream input(path);
        input >> manifest;
        if (!input || manifest.at("generation").get<uint32_t>() != bend_revision + 1u
            || manifest.at("settings_bytes").get<size_t>() != sizeof(ShaderInjectData)
            || manifest.at("shaders").size() != BEND_NAMES.size()) throw std::runtime_error("incompatible Bend bundle manifest");
        const std::shared_ptr<void> compiler(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* module) {
          if (module != nullptr) FreeLibrary(static_cast<HMODULE>(module));
        });
        using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
        const auto reflect = reinterpret_cast<Reflect>(compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DReflect") : nullptr);
        if (reflect == nullptr) throw std::runtime_error("D3DReflect is unavailable");
        replacement = std::make_shared<BendShaders>();
        replacement->generation = bend_revision + 1u;
        for (size_t pass = 0u; pass < BEND_NAMES.size(); ++pass) {
          const auto& record = manifest.at("shaders").at(pass);
          const auto filename = std::string(BEND_NAMES[pass]) + ".cso";
          if (record.at("file") != filename) throw std::runtime_error("Bend bundle has the wrong pass order");
          std::ifstream file(path.parent_path() / filename, std::ios::binary | std::ios::ate);
          const auto size = file ? static_cast<size_t>(file.tellg()) : 0u;
          if (size == 0u || size > 16u * 1024u * 1024u) throw std::runtime_error("invalid Bend bytecode size");
          std::vector<uint8_t> code(size);
          file.seekg(0);
          file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(size));
          if (!file || code.size() != record.at("bytes").get<size_t>()
              || renodx::utils::hash::ComputeCRC32(code.data(), code.size()) != record.at("crc32").get<uint32_t>()) throw std::runtime_error("Bend bytecode does not match bundle");
          ComPtr<ID3D11ShaderReflection> reflection;
          if (FAILED(reflect(code.data(), code.size(), __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(reflection.GetAddressOf())))) throw std::runtime_error("Bend bytecode has no reflection");
          UINT x;
          UINT y;
          UINT z;
          reflection->GetThreadGroupSize(&x, &y, &z);
          // Setup runs as one group of any size; clear and trace use 64-thread tiles.
          if ((pass == 0u ? x == 0u || x > 1024u : x != 64u) || y != 1u || z != 1u) throw std::runtime_error("Bend thread group changed");
          D3D11_SHADER_DESC description = {};
          reflection->GetDesc(&description);
          for (UINT index = 0; index < description.BoundResources; ++index) {
            D3D11_SHADER_INPUT_BIND_DESC binding = {};
            reflection->GetResourceBindingDesc(index, &binding);
            bool allowed = binding.BindCount == 1u;
            switch (binding.Type) {
              case D3D_SIT_CBUFFER: {
                D3D11_SHADER_BUFFER_DESC buffer = {};
                reflection->GetConstantBufferByName(binding.Name)->GetDesc(&buffer);
                allowed &= (binding.BindPoint == 2u && buffer.Size <= 464u)
                           || (binding.BindPoint == 3u && buffer.Size == 176u)
                           || (binding.BindPoint == 13u && buffer.Size == ((sizeof(ShaderInjectData) + 15u) & ~15u));
                break;
              }
              // Depth for the setup and the trace; the batch's light buffer for every pass.
              case D3D_SIT_TEXTURE:           allowed &= (pass != 1u && binding.BindPoint == 0u && binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2D)
                                                         || (binding.BindPoint == 4u && binding.Dimension == D3D_SRV_DIMENSION_BUFFER); break;
              case D3D_SIT_BYTEADDRESS:       allowed &= pass != 0u && binding.BindPoint == 3u; break;
              case D3D_SIT_SAMPLER:           allowed &= pass == 2u && binding.BindPoint == 0u; break;
              case D3D_SIT_UAV_RWBYTEADDRESS: allowed &= pass == 0u && (binding.BindPoint == 0u || binding.BindPoint == 2u); break;
              case D3D_SIT_UAV_RWTYPED:       allowed &= binding.BindPoint == 1u && binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2D && binding.ReturnType == D3D_RETURN_TYPE_FLOAT; break;
              default:                        allowed = false; break;
            }
            if (!allowed) throw std::runtime_error(std::string("unsupported Bend binding: ") + binding.Name);
          }
          if (FAILED(device->CreateComputeShader(code.data(), code.size(), nullptr, &replacement->shaders[pass]))) throw std::runtime_error("cannot create live Bend shader");
          const ShaderTag tag = {.stage = static_cast<Stage>(static_cast<size_t>(Stage::BEND_SETUP) + pass), .byte_count = static_cast<uint32_t>(size), .generation = replacement->generation};
          replacement->shaders[pass]->SetPrivateData(SHADER_TAG, sizeof(tag), &tag);
        }
      }
      {
        const std::unique_lock lock(state.mutex);
        if (state.device != device.Get() || state.bend_revision != bend_revision) throw std::runtime_error("Bend device or revision changed");
        retired_bundle = std::move(state.live_bend);
        state.live_bend = std::move(replacement);
        ++state.bend_revision;
        bend_editing.store(state.live_bend != nullptr || !state.bend_chains.empty(), std::memory_order_release);
      }
      FinishControl(request, true, "Bend bundle selected for new recording; GPU execution requires a completed capture");
      return true;
    }
    if (action == "capture") {
      const auto warmup = command.value("warmup_presents", 0u);
      if (warmup > 600u) throw std::runtime_error("warmup must be at most 600 Presents");
      const std::unique_lock lock(state.mutex);
      state.capture_request = request;
      state.capture_generation = state.live_reflections != nullptr ? state.live_reflections->generation : 0u;
      state.capture_ready_present = state.present_count + warmup;
      state.armed_at = GetTickCount64();
      state.status = "Waiting for requested warmup Presents, then a matching reflection capture";
      if (warmup == 0u) {
        reflection_requested.store(true, std::memory_order_release);
        observing.store(true, std::memory_order_release);
      }
      return true;
    }
    if (revision == std::numeric_limits<uint32_t>::max()) throw std::runtime_error("probe revision exhausted; restart the game");
    std::shared_ptr<ReflectionShaders> replacement;
    if (action == "reload") {
      if (command.at("expected_revision").get<uint32_t>() != revision) throw std::runtime_error("stale reload request; query Status and compile again");
      const auto path = command.at("bundle").get<std::filesystem::path>();
      Json manifest;
      std::ifstream input(path);
      input >> manifest;
      if (!input || manifest.at("generation").get<uint32_t>() != revision + 1u
          || manifest.at("settings_bytes").get<size_t>() != sizeof(ShaderInjectData)
          || manifest.at("shaders").size() != REFLECTION_NAMES.size()) {
        throw std::runtime_error("incompatible reflection bundle manifest");
      }
      const std::shared_ptr<void> compiler(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* module) {
        if (module != nullptr) {
          FreeLibrary(static_cast<HMODULE>(module));
        }
      });
      using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
      const auto reflect = reinterpret_cast<Reflect>(compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DReflect") : nullptr);
      if (reflect == nullptr) throw std::runtime_error("D3DReflect is unavailable");
      replacement = std::make_shared<ReflectionShaders>();
      replacement->generation = revision + 1u;
      replacement->manifest = manifest;
      for (size_t pass = 0u; pass < REFLECTION_NAMES.size(); ++pass) {
        const auto& record = manifest.at("shaders").at(pass);
        const auto filename = std::string(REFLECTION_NAMES[pass]) + ".cso";
        if (record.at("file") != filename) throw std::runtime_error("reflection bundle has the wrong pass order");
        std::ifstream bytecode(path.parent_path() / filename, std::ios::binary | std::ios::ate);
        const auto size = bytecode ? static_cast<size_t>(bytecode.tellg()) : 0u;
        if (size == 0u || size > 16u * 1024u * 1024u) throw std::runtime_error("invalid reflection bytecode size");
        std::vector<uint8_t> bytes(size);
        bytecode.seekg(0);
        bytecode.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
        if (!bytecode || size != record.at("bytes").get<size_t>()
            || renodx::utils::hash::ComputeCRC32(bytes.data(), bytes.size()) != record.at("crc32").get<uint32_t>()) {
          throw std::runtime_error("reflection bytecode differs from the compiled bundle");
        }
        ComPtr<ID3D11ShaderReflection> reflection;
        if (FAILED(reflect(bytes.data(), bytes.size(), __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(reflection.GetAddressOf())))) {
          throw std::runtime_error("reflection bytecode has no validation information");
        }
        D3D11_SHADER_DESC description = {};
        UINT threads_x = 0u;
        UINT threads_y = 0u;
        UINT threads_z = 0u;
        reflection->GetDesc(&description);
        reflection->GetThreadGroupSize(&threads_x, &threads_y, &threads_z);
        if (D3D11_SHVER_GET_TYPE(description.Version) != D3D11_SHVER_COMPUTE_SHADER
            || threads_x != 8u || threads_y != 8u || threads_z != 1u || reflection->GetNumInterfaceSlots() != 0u) {
          throw std::runtime_error("reflection experiment changes the compute dispatch contract");
        }
        bool settings_bound = false;
        bool geometry_output_bound = false;
        uint32_t output_mask = 0u;
        for (UINT index = 0u; index < description.BoundResources; ++index) {
          D3D11_SHADER_INPUT_BIND_DESC binding = {};
          reflection->GetResourceBindingDesc(index, &binding);
          bool allowed = binding.BindCount == 1u;
          switch (binding.Type) {
            case D3D_SIT_CBUFFER: {
              UINT expected = 0u;
              switch (binding.BindPoint) {
                case 2u:  expected = 480u; break;
                case 3u:  expected = 64u; break;
                case 4u:
                case 5u:  expected = 208u; break;
                case 13u: expected = (sizeof(ShaderInjectData) + 15u) & ~15u; break;
                default:  break;
              }
              D3D11_SHADER_BUFFER_DESC buffer = {};
              reflection->GetConstantBufferByName(binding.Name)->GetDesc(&buffer);
              allowed &= expected != 0u && buffer.Size == expected;
              if (binding.BindPoint == 13u) {
                auto* type = reflection->GetConstantBufferByName(binding.Name)->GetVariableByName("shader_injection")->GetType();
                if (type == nullptr) throw std::runtime_error("experiment removes the shared settings structure");
                D3D11_SHADER_TYPE_DESC layout = {};
                allowed &= SUCCEEDED(type->GetDesc(&layout)) && layout.Members * sizeof(float) == sizeof(ShaderInjectData);
                for (const auto& [name, offset] : SETTING_OFFSETS) {
                  D3D11_SHADER_TYPE_DESC member = {};
                  auto* member_type = type->GetMemberTypeByName(name);
                  allowed &= member_type != nullptr && SUCCEEDED(member_type->GetDesc(&member))
                             && member.Offset == offset && member.Type == D3D_SVT_FLOAT;
                }
                settings_bound = allowed;
              } else if (binding.BindPoint == 2u) {
                for (const auto& [name, offset] : std::array{
                         std::pair{"reflection_projection_view", 0u}, std::pair{"reflection_projection_matrix", 64u},
                         std::pair{"reflection_projection", 336u}, std::pair{"reflection_exposure", 368u},
                         std::pair{"reflection_camera_center", 448u}}) {
                  D3D11_SHADER_VARIABLE_DESC variable = {};
                  allowed &= SUCCEEDED(reflection->GetConstantBufferByName(binding.Name)->GetVariableByName(name)->GetDesc(&variable))
                             && variable.StartOffset == offset;
                }
              }
              break;
            }
            case D3D_SIT_TEXTURE:
              allowed &= (binding.BindPoint <= 17u || (pass > 0u && binding.BindPoint == 19u) || (pass == 1u && binding.BindPoint == 20u))
                         && binding.Dimension == (binding.BindPoint == 16u ? D3D_SRV_DIMENSION_TEXTURE2DARRAY : D3D_SRV_DIMENSION_TEXTURE2D)
                         && binding.ReturnType == (binding.BindPoint == 11u ? D3D_RETURN_TYPE_UINT : D3D_RETURN_TYPE_FLOAT);
              break;
            case D3D_SIT_SAMPLER:
              allowed &= binding.BindPoint == 0u && (binding.uFlags & D3D_SIF_COMPARISON_SAMPLER) == 0u;
              break;
            case D3D_SIT_UAV_RWTYPED:
              allowed &= binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2D
                         && (binding.BindPoint == 0u || (pass <= 1u && binding.BindPoint == 1u));
              allowed &= binding.ReturnType == (pass == 1u && binding.BindPoint == 1u ? D3D_RETURN_TYPE_UINT : D3D_RETURN_TYPE_FLOAT);
              geometry_output_bound |= pass == 1u && binding.BindPoint == 1u && binding.ReturnType == D3D_RETURN_TYPE_UINT;
              if (allowed) output_mask |= 1u << binding.BindPoint;
              break;
            default:
              allowed = false;
              break;
          }
          if (!allowed) throw std::runtime_error(std::string("reflection experiment changes an unsupported binding: ") + binding.Name);
        }
        if (pass == 1u && (!settings_bound || !geometry_output_bound)) throw std::runtime_error("temporal experiment removes the GPU history metadata contract");
        constexpr std::array required_outputs = {0x3u, 0x3u, 0x1u, 0x1u};
        if ((output_mask & required_outputs[pass]) != required_outputs[pass]) throw std::runtime_error("experiment removes a required reflection output");
        if (FAILED(device->CreateComputeShader(bytes.data(), bytes.size(), nullptr, &replacement->shaders[pass]))) {
          throw std::runtime_error("cannot create compiled reflection shader");
        }
        ShaderTag tag = {.stage = static_cast<Stage>(static_cast<size_t>(Stage::REFLECTION_TRACE) + pass), .byte_count = static_cast<uint32_t>(size), .generation = revision + 1u};
        for (const auto byte : bytes) {
          tag.bytecode_fnv1a64 ^= byte;
          tag.bytecode_fnv1a64 *= 1099511628211ULL;
        }
        if (FAILED(replacement->shaders[pass]->SetPrivateData(SHADER_TAG, sizeof(tag), &tag))) throw std::runtime_error("cannot identify the live reflection shader");
        replacement->manifest["shaders"][pass]["bytecode_fnv1a64"] = std::to_string(tag.bytecode_fnv1a64);
      }
    } else if (action != "restore") {
      throw std::runtime_error("unknown probe control action");
    }
    {
      const std::unique_lock lock(state.mutex);
      if (state.device != device.Get() || state.revision != revision) throw std::runtime_error("probe device or revision changed during reload");
      if (state.capture != nullptr || !state.capture_request.empty()) throw std::runtime_error("capture started during reload; retry after it completes");
      state.live_reflections = std::move(replacement);
      ++state.revision;
      reflection_editing.store(true, std::memory_order_release);
    }
    FinishControl(request, true, action == "reload" ? "Reflection shader bundle activated; GPU execution is not yet confirmed" : "Embedded reflection shaders selected for new chains");
    reshade::log::message(reshade::log::level::info, ("MgsvLightingProbe: " + action + " reflection shaders; revision=" + std::to_string(revision + 1u)).c_str());
    return true;
  } catch (const std::exception& error) {
    FinishControl(request, false, error.what());
    reshade::log::message(reshade::log::level::warning, ("MgsvLightingProbe: control request rejected: " + std::string(error.what())).c_str());
    return false;
  }
}

// Release shaders have no reflection. Match complete DXBC bytes from the local
// MGSV build, then tag the actual COM shader with copied POD metadata.
void LabelShader(ID3D11ComputeShader* shader, const void* bytecode, size_t size) {
  if (shader == nullptr || bytecode == nullptr || size == 0u) return;
  mgsv_probe::stability::Identify(shader, bytecode, size, renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(bytecode), size));
  ShaderTag tag;
  {
    const std::shared_lock lock(state.mutex);
    for (const auto& known : state.shaders) {
      if (known.bytecode.size() == size && std::memcmp(bytecode, known.bytecode.data(), size) == 0) {
        tag.stage = known.stage;
        break;
      }
    }
  }
  if (tag.stage == Stage::UNKNOWN) return;
  tag.byte_count = static_cast<uint32_t>(size);
  for (size_t index = 0u; index < size; ++index) {
    tag.bytecode_fnv1a64 ^= static_cast<const uint8_t*>(bytecode)[index];
    tag.bytecode_fnv1a64 *= 1099511628211ULL;
  }
  shader->SetPrivateData(SHADER_TAG, sizeof(tag), &tag);
  static std::array<std::atomic_flag, STAGE_NAMES.size()> reported;
  if (!reported[static_cast<size_t>(tag.stage)].test_and_set()) {
    reshade::log::message(reshade::log::level::info, (std::string("MgsvLightingProbe: recognized ") + STAGE_NAMES[static_cast<size_t>(tag.stage)]).c_str());
  }
}

const char* ComputeOperation(ID3D11DeviceContext* context, const char* fallback) {
  if (mgsv_probe::profiling::active_context.load(std::memory_order_acquire) == nullptr) return fallback;
  ComPtr<ID3D11ComputeShader> shader;
  context->CSGetShader(&shader, nullptr, nullptr);
  ShaderTag tag;
  UINT bytes = sizeof(tag);
  if (shader != nullptr && SUCCEEDED(shader->GetPrivateData(SHADER_TAG, &bytes, &tag)) && bytes == sizeof(tag)
      && tag.stage != Stage::UNKNOWN && static_cast<size_t>(tag.stage) < STAGE_NAMES.size()) {
    return STAGE_NAMES[static_cast<size_t>(tag.stage)];
  }
  return fallback;
}

HRESULT STDMETHODCALLTYPE HookCreateComputeShader(ID3D11Device* device, const void* code, SIZE_T size,
                                                  ID3D11ClassLinkage* linkage, ID3D11ComputeShader** shader) {
  const HookCall call;
  const HRESULT result = original_create(device, code, size, linkage, shader);
  if (SUCCEEDED(result) && shader != nullptr) {
    LabelShader(*shader, code, size);
  }
  return result;
}

void LabelPixelShader(ID3D11PixelShader* shader, const void* bytecode, size_t size) {
  if (shader == nullptr || bytecode == nullptr || size == 0u) return;
  const auto native_hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(bytecode), size);
  mgsv_probe::stability::Identify(shader, bytecode, size, native_hash);
  uint32_t hash = 0u;
  {
    const std::shared_lock lock(state.mutex);
    const std::array<std::span<const PixelIdentity>, 3> identities = {state.pixel_shaders, state.material_producers, state.embedded_shaders};
    for (const auto& known : identities | std::views::join) {
      if (known.hash == native_hash || (known.bytecode.size() == size && std::memcmp(bytecode, known.bytecode.data(), size) == 0)) {
        hash = known.hash;
        break;
      }
    }
  }
  if (hash != 0u) {
    shader->SetPrivateData(PIXEL_SHADER_TAG, sizeof(hash), &hash);
  }
}

HRESULT STDMETHODCALLTYPE HookCreatePixelShader(ID3D11Device* device, const void* code, SIZE_T size,
                                                ID3D11ClassLinkage* linkage, ID3D11PixelShader** shader) {
  const HookCall call;
  const HRESULT result = original_create_pixel(device, code, size, linkage, shader);
  if (SUCCEEDED(result) && shader != nullptr) {
    LabelPixelShader(*shader, code, size);
    uint32_t hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(code), size);
    // The addon replaces velocity pixel bytecode. Resolve its exact compiled
    // reference as well as the original CRC; the vertex program stays native.
    if (hash != 0x9815404Fu && hash != 0x58C10658u) {
      mgsv_probe::stability::Identity identity;
      UINT bytes = sizeof(identity);
      if (SUCCEEDED((*shader)->GetPrivateData(mgsv_probe::stability::IDENTITY, &bytes, &identity))) {
        const std::shared_lock lock(mgsv_probe::stability::state.mutex);
        const auto& references = mgsv_probe::stability::state.references;
        if (identity.reference != 0u && identity.reference <= references.size()) {
          const auto& name = references[identity.reference - 1u].name;
          if (name == "0x9815404F") {
            hash = 0x9815404Fu;
          }
          if (name == "0x58C10658") {
            hash = 0x58C10658u;
          }
        }
      }
    }
    if (hash == 0x9815404Fu || hash == 0x58C10658u) {
      (*shader)->SetPrivateData(VELOCITY_SHADER_TAG, sizeof(hash), &hash);
    }
  }
  return result;
}

HRESULT STDMETHODCALLTYPE HookCreateVertexShader(ID3D11Device* device, const void* code, SIZE_T size,
                                                 ID3D11ClassLinkage* linkage, ID3D11VertexShader** shader) {
  const HookCall call;
  const HRESULT result = original_create_vertex(device, code, size, linkage, shader);
  if (SUCCEEDED(result) && shader != nullptr) {
    mgsv_probe::stability::Identify(*shader, code, size, renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(code), size));
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(code), size);
    if (hash == 0x1D2531B7u || hash == 0x7B809E72u) {
      (*shader)->SetPrivateData(VELOCITY_SHADER_TAG, sizeof(hash), &hash);
    }
  }
  return result;
}

static void CaptureResource(ID3D11DeviceContext* context, Capture* capture, size_t record_index, const std::string& role,
                            ID3D11Resource* resource, DXGI_FORMAT view_format, uint32_t first_constant = 0u,
                            uint32_t constant_count = 0u, uint32_t mip_count = 1u) {
  if (resource == nullptr) throw std::runtime_error("missing " + role);
  ComPtr<ID3D11Device> device;
  resource->GetDevice(&device);
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11Buffer> buffer;
  D3D11_TEXTURE2D_DESC source_description = {};
  uint32_t mip_levels = 1u;
  if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) {
    texture->GetDesc(&source_description);
    if (source_description.ArraySize != 1u || source_description.SampleDesc.Count != 1u) throw std::runtime_error("unsupported subresources in " + role);
    mip_levels = std::min(mip_count, source_description.MipLevels);
  } else if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&buffer)))) {
    throw std::runtime_error("unsupported resource in " + role);
  }
  // Capture only the bound mip range. Each level has its own private copy,
  // including copies recorded in deferred lists, so later reuse cannot alter it.
  for (uint32_t mip_level = 0u; mip_level < mip_levels; ++mip_level) {
    Readback saved;
    const std::string mip_role = (mip_level == 0u ? role : role + "_mip" + std::to_string(mip_level));
    const std::string name = std::to_string(record_index) + "_" + mip_role;
    saved.metadata = {{"name", name}, {"stage", record_index}, {"role", mip_role}, {"source", reinterpret_cast<uintptr_t>(resource)}, {"view_format", view_format}, {"file", name + ".bin"}};
    if (texture != nullptr) {
      D3D11_TEXTURE2D_DESC desc = source_description;
      desc.Width = std::max(1u, desc.Width >> mip_level);
      desc.Height = std::max(1u, desc.Height >> mip_level);
      desc.MipLevels = 1u;
      saved.metadata["mip_level"] = mip_level;
      uint32_t bytes_per_pixel = 0u;
      switch (desc.Format) {
        case DXGI_FORMAT_R32G32B32A32_UINT:
          bytes_per_pixel = 16u;
          break;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
          bytes_per_pixel = 8u;
          break;
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R24G8_TYPELESS:
          bytes_per_pixel = 4u;
          break;
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R8G8_UNORM:
          bytes_per_pixel = 2u;
          break;
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R8_UNORM:
          bytes_per_pixel = 1u;
          break;
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
          saved.row_bytes = std::max(1u, (desc.Width + 3u) / 4u) * 8u;
          saved.rows = std::max(1u, (desc.Height + 3u) / 4u);
          break;
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC5_UNORM:
          saved.row_bytes = std::max(1u, (desc.Width + 3u) / 4u) * 16u;
          saved.rows = std::max(1u, (desc.Height + 3u) / 4u);
          break;
        default:
          throw std::runtime_error("unsupported storage format " + std::to_string(desc.Format) + " in " + role);
      }
      if (bytes_per_pixel != 0u) {
        saved.row_bytes = desc.Width * bytes_per_pixel;
        saved.rows = desc.Height;
      }
      saved.metadata.update({{"kind", "texture"}, {"width", desc.Width}, {"height", desc.Height}, {"storage_format", desc.Format}, {"row_bytes", saved.row_bytes}});
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0u;
      ComPtr<ID3D11Texture2D> created;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &created))) throw std::runtime_error("cannot stage " + role);
      created.As(&saved.staging);
      if ((capture->pixel || capture->reflection) && context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = 0u;
        created.Reset();
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &created))) throw std::runtime_error("cannot record " + role);
        created.As(&saved.recorded);
      }
    } else if (buffer != nullptr) {
      D3D11_BUFFER_DESC desc = {};
      buffer->GetDesc(&desc);
      saved.row_bytes = desc.ByteWidth;
      saved.rows = 1u;
      saved.metadata.update({{"kind", "buffer"}, {"byte_width", desc.ByteWidth}, {"first_constant", first_constant}, {"constant_count", constant_count}});
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> created;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &created))) throw std::runtime_error("cannot stage " + role);
      created.As(&saved.staging);
      if ((capture->pixel || capture->reflection) && context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = 0u;
        created.Reset();
        if (FAILED(device->CreateBuffer(&desc, nullptr, &created))) throw std::runtime_error("cannot record " + role);
        created.As(&saved.recorded);
      }
    } else {
      throw std::runtime_error("unsupported resource in " + role);
    }
    auto* destination = (saved.recorded != nullptr ? saved.recorded.Get() : saved.staging.Get());
    if (texture != nullptr) {
      context->CopySubresourceRegion(destination, 0u, 0u, 0u, 0u, resource, mip_level, nullptr);
    } else {
      context->CopyResource(destination, resource);
    }
    capture->readbacks.push_back(std::move(saved));
  }
}

bool ArmPixelCapture(uint32_t hash, bool smaller_display_only) {
  if (mgsv_probe::present_watch::Status().value("active", false)) return false;
  if (mgsv_probe::stability::Status().value("active", false)) return false;
  bool armed = false;
  {
    const std::unique_lock lock(state.mutex);
    if (state.armed || state.capture != nullptr || !state.hooks_installed || pixel_requested.load(std::memory_order_relaxed) != 0u
        || reflection_requested.load(std::memory_order_relaxed)) return false;
    for (const auto& pixel : state.pixel_shaders) {
      if (pixel.hash != hash) continue;
      state.armed_at = GetTickCount64();
      state.smaller_display_only = smaller_display_only;
      state.status = std::string("Waiting for ") + pixel.label;
      pixel_requested.store(hash, std::memory_order_release);
      armed = true;
      break;
    }
  }
  if (armed) {
    reshade::log::message(reshade::log::level::info, ("MgsvLightingProbe: pixel capture armed hash=" + std::to_string(hash)).c_str());
  }
  return armed;
}

std::shared_ptr<Capture> BeginPixelCapture(ID3D11DeviceContext* context) {
  const uint32_t requested = pixel_requested.load(std::memory_order_acquire);
  if (requested == 0u || requested == PIXEL_CAPTURE_PENDING) return nullptr;
  try {
    ComPtr<ID3D11PixelShader> shader;
    context->PSGetShader(&shader, nullptr, nullptr);
    uint32_t hash = 0u;
    UINT bytes = sizeof(hash);
    if (shader == nullptr || FAILED(shader->GetPrivateData(PIXEL_SHADER_TAG, &bytes, &hash)) || hash != requested) return nullptr;

    if (std::ranges::find(SHADOW_PIXEL_HASHES, hash) != SHADOW_PIXEL_HASHES.end()) {
      ComPtr<ID3D11BlendState> blend;
      UINT sample_mask = 0u;
      context->OMGetBlendState(&blend, nullptr, &sample_mask);
      if (sample_mask == 0u) return nullptr;
      if (blend != nullptr) {
        D3D11_BLEND_DESC description = {};
        blend->GetDesc(&description);
        if ((description.RenderTarget[0].RenderTargetWriteMask & 7u) == 0u) return nullptr;
      }
    }
    bool smaller_display_only;
    {
      const std::shared_lock lock(state.mutex);
      smaller_display_only = state.smaller_display_only;
    }
    if (smaller_display_only) {
      ComPtr<ID3D11ShaderResourceView> input;
      ComPtr<ID3D11RenderTargetView> target;
      ComPtr<ID3D11Resource> input_resource;
      ComPtr<ID3D11Resource> target_resource;
      ComPtr<ID3D11Texture2D> input_texture;
      ComPtr<ID3D11Texture2D> target_texture;
      context->PSGetShaderResources(0u, 1u, &input);
      context->OMGetRenderTargets(1u, &target, nullptr);
      if (input == nullptr || target == nullptr) return nullptr;
      input->GetResource(&input_resource);
      target->GetResource(&target_resource);
      if (FAILED(input_resource.As(&input_texture)) || FAILED(target_resource.As(&target_texture))) return nullptr;
      D3D11_TEXTURE2D_DESC source;
      D3D11_TEXTURE2D_DESC destination;
      input_texture->GetDesc(&source);
      target_texture->GetDesc(&destination);
      if (source.Width >= destination.Width && source.Height >= destination.Height) return nullptr;
    }
    auto capture = std::make_shared<Capture>();
    capture->pixel = true;
    capture->recording_context = context;
    {
      const std::unique_lock lock(state.mutex);
      if (state.capture != nullptr || pixel_requested.load(std::memory_order_relaxed) != requested
          || state.smaller_display_only != smaller_display_only) return nullptr;
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (device.Get() != state.device) return nullptr;
      const D3D11_QUERY_DESC query = {.Query = D3D11_QUERY_EVENT};
      if (FAILED(state.device->CreateQuery(&query, &capture->completion))) throw std::runtime_error("pixel completion query creation failed");
      const D3D11_QUERY_DESC timestamp = {.Query = D3D11_QUERY_TIMESTAMP};
      const D3D11_QUERY_DESC disjoint = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
      if (FAILED(state.device->CreateQuery(&timestamp, &capture->timing_start))
          || FAILED(state.device->CreateQuery(&timestamp, &capture->timing_end))
          || FAILED(state.device->CreateQuery(&disjoint, &capture->timing_disjoint))) throw std::runtime_error("pixel timestamp query creation failed");
      state.capture = capture;
      state.status = "Copying native pixel-shader inputs and output";
      pixel_requested.store(PIXEL_CAPTURE_PENDING, std::memory_order_release);
    }
    if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      context->Begin(capture->timing_disjoint.Get());
    }
    capture->stages.push_back({{"kind", "pixel_draw"}, {"shader_hash", hash}, {"context", reinterpret_cast<uintptr_t>(context)}, {"deferred", context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED}, {"filtered_for_smaller_source", smaller_display_only}});
    std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
    UINT viewport_count = static_cast<UINT>(viewports.size());
    context->RSGetViewports(&viewport_count, viewports.data());
    capture->stages[0]["viewports"] = Json::array();
    for (UINT index = 0u; index < viewport_count; ++index) {
      const auto& viewport = viewports[index];
      capture->stages[0]["viewports"].push_back({{"x", viewport.TopLeftX}, {"y", viewport.TopLeftY}, {"width", viewport.Width}, {"height", viewport.Height}, {"min_depth", viewport.MinDepth}, {"max_depth", viewport.MaxDepth}});
    }
    const bool composite = std::ranges::find(MATERIAL_COMPOSITE_HASHES, hash) != MATERIAL_COMPOSITE_HASHES.end();
    const bool ambient = hash == AMBIENT_PIXEL_HASH;
    const bool rain = hash == 0xBDE1F4CDu || hash == 0x6E29F0ABu;
    const bool directional = hash == 0x5AFD2E17u || hash == 0x0C708B4Bu || hash == 0xFB8F891Fu || hash == 0xB067B01Du;
    const bool shadow_light = std::ranges::find(SHADOW_PIXEL_HASHES, hash) != SHADOW_PIXEL_HASHES.end();
    for (UINT slot = 0u; slot < 32u; ++slot) {
      bool needed = slot <= 2u;
      if (composite) {
        needed = (rain && slot <= 4u)
                 || (slot >= 8u && slot <= 13u) || (slot >= 16u && slot <= 26u);
      } else if (ambient) {
        needed = slot == 0u || slot == 2u || slot == 3u || (slot >= 22u && slot <= 27u);
      } else if (hash == 0xD6714838u || hash == 0x77E6EA19u) {
        needed = slot <= 3u || slot == 12u;
      } else {
        needed = needed || (slot == 18u && (shadow_light || hash == 0xDC3A84C3u))
                 || (shadow_light && (slot == 3u || slot == 9u || slot == 10u || (slot >= 22u && slot <= 24u)))
                 || (slot == 10u && (hash == 0xFB8F891Fu || hash == 0xB067B01Du));
      }
      if (!needed) continue;
      ComPtr<ID3D11ShaderResourceView> input;
      context->PSGetShaderResources(slot, 1u, &input);
      if (input == nullptr) continue;
      D3D11_SHADER_RESOURCE_VIEW_DESC view;
      input->GetDesc(&view);
      if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0u) continue;
      ComPtr<ID3D11Resource> resource;
      input->GetResource(&resource);
      CaptureResource(context, capture.get(), 0u, "bound_ps" + std::to_string(slot), resource.Get(), view.Format, 0u, 0u, view.Texture2D.MipLevels);
    }
    if (shadow_light) {
      ComPtr<ID3D11ShaderResourceView> dispatch;
      context->PSGetShaderResources(19u, 1u, &dispatch);
      if (dispatch != nullptr) {
        ComPtr<ID3D11Resource> resource;
        dispatch->GetResource(&resource);
        D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
        dispatch->GetDesc(&view);
        if (view.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX) {
          // A batch exposes one 400-byte record from a larger shared buffer.
          // Preserve the range so exported bytes identify this draw's record.
          capture->stages[0]["bend_dispatch_view"] = {
              {"first_byte", static_cast<uint64_t>(view.BufferEx.FirstElement) * 4u},
              {"byte_count", static_cast<uint64_t>(view.BufferEx.NumElements) * 4u},
              {"flags", view.BufferEx.Flags},
              {"batch_record_stride", 400u}};
        }
        CaptureResource(context, capture.get(), 0u, "bend_dispatch", resource.Get(), DXGI_FORMAT_UNKNOWN);
      }
    }
    for (const UINT slot : {0u, 2u, 3u, 4u, 5u, 13u}) {
      ComPtr<ID3D11DeviceContext1> context1;
      ComPtr<ID3D11Buffer> buffer;
      UINT first = 0u;
      UINT count = 0u;
      if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
        context1->PSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
      } else {
        context->PSGetConstantBuffers(slot, 1u, &buffer);
      }
      if (buffer != nullptr) {
        CaptureResource(context, capture.get(), 0u, "ps_b" + std::to_string(slot), buffer.Get(), DXGI_FORMAT_UNKNOWN, first, count);
      }
    }
    context->OMGetRenderTargets(1u, &capture->pixel_target, nullptr);
    if (capture->pixel_target == nullptr) throw std::runtime_error("pixel draw has no target");
    D3D11_RENDER_TARGET_VIEW_DESC target;
    ComPtr<ID3D11Resource> resource;
    capture->pixel_target->GetDesc(&target);
    capture->pixel_target->GetResource(&resource);
    CaptureResource(context, capture.get(), 0u, "target_before", resource.Get(), target.Format);
    std::array<ID3D11RenderTargetView*, 3> outputs = {};
    context->OMGetRenderTargets(static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
    if (outputs[0] != nullptr) outputs[0]->Release();
    for (size_t index = 0u; index < capture->pixel_aux_targets.size(); ++index) {
      capture->pixel_aux_targets[index].Attach(outputs[index + 1u]);
      if (outputs[index + 1u] == nullptr) continue;
      outputs[index + 1u]->GetDesc(&target);
      outputs[index + 1u]->GetResource(resource.ReleaseAndGetAddressOf());
      CaptureResource(context, capture.get(), 0u, "target" + std::to_string(index + 1u) + "_before", resource.Get(), target.Format);
    }
    // Input copies deliberately sit outside the measured native draw.
    context->End(capture->timing_start.Get());
    return capture;
  } catch (const std::exception& error) {
    Fail(error.what());
    return nullptr;
  }
}

void EndPixelCapture(ID3D11DeviceContext* context, const std::shared_ptr<Capture>& capture) {
  if (capture == nullptr) return;
  try {
    context->End(capture->timing_end.Get());
    if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      context->End(capture->timing_disjoint.Get());
    }
    D3D11_RENDER_TARGET_VIEW_DESC target;
    ComPtr<ID3D11Resource> resource;
    capture->pixel_target->GetDesc(&target);
    capture->pixel_target->GetResource(&resource);
    CaptureResource(context, capture.get(), 0u, "target_after", resource.Get(), target.Format);
    for (size_t index = 0u; index < capture->pixel_aux_targets.size(); ++index) {
      const auto& output = capture->pixel_aux_targets[index];
      if (output == nullptr) continue;
      output->GetDesc(&target);
      output->GetResource(resource.ReleaseAndGetAddressOf());
      CaptureResource(context, capture.get(), 0u, "target" + std::to_string(index + 1u) + "_after", resource.Get(), target.Format);
    }
    if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      context->End(capture->completion.Get());
    }
    const std::unique_lock lock(state.mutex);
    if (state.capture != capture) return;
    capture->query_issued = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    state.status = (capture->query_issued ? "Waiting for GPU completion" : "Waiting for the captured recording to finish and execute");
  } catch (const std::exception& error) {
    Fail(error.what());
  }
}

// Replace only the two native character-velocity vertex programs. The game
// keeps ownership of its raster state, inputs, bone history and alpha tests.
struct VelocityVertexScope {
  ID3D11DeviceContext* context = nullptr;
  ComPtr<ID3D11VertexShader> original;
  ComPtr<ID3D11VertexShader> replacement;
  explicit VelocityVertexScope(ID3D11DeviceContext* current) {
    if (!velocity_vertex_editing.load(std::memory_order_acquire)) return;
    current->VSGetShader(&original, nullptr, nullptr);
    uint32_t hash = 0u;
    UINT bytes = sizeof(hash);
    if (original == nullptr || FAILED(original->GetPrivateData(VELOCITY_SHADER_TAG, &bytes, &hash))
        || (hash != 0x1D2531B7u && hash != 0x7B809E72u)) return;
    {
      const std::shared_lock lock(state.mutex);
      replacement = state.velocity_vertex;
    }
    if (replacement != nullptr) {
      context = current;
      current->VSSetShader(replacement.Get(), nullptr, 0u);
      velocity_vertex_draws.fetch_add(1u, std::memory_order_relaxed);
    }
  }
  ~VelocityVertexScope() {
    if (context != nullptr) {
      context->VSSetShader(original.Get(), nullptr, 0u);
    }
  }
  VelocityVertexScope(const VelocityVertexScope&) = delete;
  VelocityVertexScope& operator=(const VelocityVertexScope&) = delete;
  VelocityVertexScope(VelocityVertexScope&&) = delete;
  VelocityVertexScope& operator=(VelocityVertexScope&&) = delete;
};

struct PixelShaderScope {
  ID3D11DeviceContext* context = nullptr;
  ComPtr<ID3D11PixelShader> original;
  ComPtr<ID3D11PixelShader> replacement;

  explicit PixelShaderScope(ID3D11DeviceContext* current) {
    if (!pixel_editing.load(std::memory_order_acquire)) return;
    current->PSGetShader(&original, nullptr, nullptr);
    uint32_t hash = 0u;
    UINT bytes = sizeof(hash);
    if (original == nullptr || FAILED(original->GetPrivateData(PIXEL_SHADER_TAG, &bytes, &hash))) return;
    {
      const std::shared_lock lock(state.mutex);
      if (const auto found = std::ranges::find(state.live_pixels, hash, &PixelReplacement::hash); found != state.live_pixels.end()) {
        replacement = found->shader;
      }
    }
    if (replacement != nullptr) {
      context = current;
      context->PSSetShader(replacement.Get(), nullptr, 0u);
    }
  }
  ~PixelShaderScope() {
    if (context != nullptr) {
      context->PSSetShader(original.Get(), nullptr, 0u);
    }
  }
  PixelShaderScope(const PixelShaderScope&) = delete;
  PixelShaderScope& operator=(const PixelShaderScope&) = delete;
  PixelShaderScope(PixelShaderScope&&) = delete;
  PixelShaderScope& operator=(PixelShaderScope&&) = delete;
};

void STDMETHODCALLTYPE HookDraw(ID3D11DeviceContext* context, UINT count, UINT first) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, "Draw");
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "Draw", {count, first});
  original_draw[0](context, count, first);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDeferredDraw(ID3D11DeviceContext* context, UINT count, UINT first) {
  const HookCall call;
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "Draw", {count, first});
  original_draw[1](context, count, first);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDrawIndexed(ID3D11DeviceContext* context, UINT count, UINT first, INT base) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, "DrawIndexed");
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawIndexed", {count, first, base});
  original_draw_indexed[0](context, count, first, base);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDeferredDrawIndexed(ID3D11DeviceContext* context, UINT count, UINT first, INT base) {
  const HookCall call;
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawIndexed", {count, first, base});
  original_draw_indexed[1](context, count, first, base);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDrawInstanced(ID3D11DeviceContext* context, UINT count, UINT instances, UINT first, UINT instance) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, "DrawInstanced");
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawInstanced", {count, instances, first, instance});
  original_draw_instanced[0](context, count, instances, first, instance);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDeferredDrawInstanced(ID3D11DeviceContext* context, UINT count, UINT instances, UINT first, UINT instance) {
  const HookCall call;
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawInstanced", {count, instances, first, instance});
  original_draw_instanced[1](context, count, instances, first, instance);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDrawIndexedInstanced(ID3D11DeviceContext* context, UINT count, UINT instances, UINT first, INT base, UINT instance) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, "DrawIndexedInstanced");
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawIndexedInstanced", {count, instances, first, base, instance});
  original_draw_indexed_instanced[0](context, count, instances, first, base, instance);
  EndPixelCapture(context, capture);
}
void STDMETHODCALLTYPE HookDeferredDrawIndexedInstanced(ID3D11DeviceContext* context, UINT count, UINT instances, UINT first, INT base, UINT instance) {
  const HookCall call;
  const PixelShaderScope pixel_scope(context);
  const VelocityVertexScope velocity_scope(context);
  mgsv_probe::profiling::RecordLightInputs(context, PIXEL_SHADER_TAG);
  const auto capture = BeginPixelCapture(context);
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawIndexedInstanced", {count, instances, first, base, instance});
  original_draw_indexed_instanced[1](context, count, instances, first, base, instance);
  EndPixelCapture(context, capture);
}

HRESULT STDMETHODCALLTYPE HookFinish(ID3D11DeviceContext* context, BOOL restore, ID3D11CommandList** result) {
  const HookCall call;
  const HRESULT status = original_finish(context, restore, result);
  mgsv_probe::stability::Finish(context, status, SUCCEEDED(status) && result != nullptr ? *result : nullptr, restore);
  if (mgsv_probe::native_ownership::current.load(std::memory_order_relaxed) != nullptr) {
    mgsv_probe::native_ownership::Finished(context, status, SUCCEEDED(status) && result != nullptr ? mgsv_probe::command_lists::Assign(*result) : 0u, restore != FALSE);
  }
  if (SUCCEEDED(status) && mgsv_probe::profiling::active_context.load(std::memory_order_acquire) != nullptr) {
    // Every list finished while profiling gets an ID, so its execution record joins.
    mgsv_probe::command_lists::Assign(result != nullptr ? *result : nullptr);
    const std::unique_lock lock(mgsv_probe::profiling::state.mutex);
    auto& recordings = mgsv_probe::profiling::state.recordings;
    const auto recording = std::ranges::find_if(recordings, [context](const auto& candidate) {
      return candidate.context == reinterpret_cast<uintptr_t>(context) && !candidate.finished;
    });
    if (recording != recordings.end()) {
      recording->finished = true;
      recording->finished_list_id = mgsv_probe::command_lists::Assign(result != nullptr ? *result : nullptr);
      recording->finished_list_address = reinterpret_cast<uintptr_t>(result != nullptr ? *result : nullptr);
    }
  }
  if (pixel_requested.load(std::memory_order_acquire) != 0u || reflection_requested.load(std::memory_order_acquire)) {
    try {
      const std::unique_lock lock(state.mutex);
      if (state.capture != nullptr && (state.capture->pixel || state.capture->reflection) && state.capture->recording_context.Get() == context
          && state.capture->finished_list_id == 0u) {
        if (FAILED(status)) throw std::runtime_error("the captured recording could not be finished");
        if (result == nullptr || *result == nullptr) throw std::runtime_error("the captured recording was discarded without a command list");
        state.capture->finished_list_id = mgsv_probe::command_lists::Assign(*result);
        if (state.capture->finished_list_id == 0u) throw std::runtime_error("cannot identify the finished capture command list");
        state.capture->stages[0]["finished_list"] = reinterpret_cast<uintptr_t>(*result);
        state.capture->stages[0]["finished_list_id"] = state.capture->finished_list_id;
      }
    } catch (const std::exception& error) {
      Fail(error.what());
    }
  }
  return status;
}

static void RunExecute(ID3D11DeviceContext* context, ID3D11CommandList* list, BOOL restore, ExecuteCommandList execute) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, "ExecuteCommandList", false, list);
  const bool capture_requested = pixel_requested.load(std::memory_order_acquire) != 0u || reflection_requested.load(std::memory_order_acquire);
  const auto list_id = (capture_requested ? mgsv_probe::command_lists::Read(list) : 0u);
  std::shared_ptr<Capture> timed_capture;
  if (pixel_requested.load(std::memory_order_acquire) != 0u) {
    const std::shared_lock lock(state.mutex);
    if (context == state.immediate && state.capture != nullptr && state.capture->pixel
        && !state.capture->query_issued && list_id != 0u && state.capture->finished_list_id == list_id) {
      timed_capture = state.capture;
    }
  }
  if (timed_capture != nullptr) {
    context->Begin(timed_capture->timing_disjoint.Get());
  }
  auto inventory_timing = mgsv_probe::stability::BeginExecute(context);
  auto* const timeline_end = mgsv_probe::frame_timeline::BeginList(context);
  execute(context, list, restore);
  if (timeline_end != nullptr) {
    context->End(timeline_end);
  }
  mgsv_probe::stability::Execute(context, list, restore, std::move(inventory_timing));
  if (mgsv_probe::native_ownership::current.load(std::memory_order_relaxed) != nullptr) {
    mgsv_probe::native_ownership::Executed(context, mgsv_probe::command_lists::Read(list), restore != FALSE);
  }
  if (timed_capture != nullptr) {
    context->End(timed_capture->timing_disjoint.Get());
    timed_capture->ReadPixelTiming(context);
  }
  if (pixel_requested.load(std::memory_order_acquire) == 0u && !reflection_requested.load(std::memory_order_acquire)) return;
  std::shared_ptr<Capture> capture;
  {
    const std::shared_lock lock(state.mutex);
    if (context == state.immediate && state.capture != nullptr && (state.capture->pixel || state.capture->reflection) && !state.capture->query_issued
        && list_id != 0u && state.capture->finished_list_id == list_id) {
      capture = state.capture;
    }
  }
  if (capture != nullptr) {
    // The game may replay a cached list. Freeze its first execution into
    // separate staging resources so later replays cannot overwrite the export.
    for (const auto& saved : capture->readbacks) {
      if (saved.recorded != nullptr) {
        context->CopyResource(saved.staging.Get(), saved.recorded.Get());
      }
    }
    context->End(capture->completion.Get());
    const std::unique_lock lock(state.mutex);
    if (state.capture != capture) return;
    capture->query_issued = true;
    state.status = "Waiting for GPU completion";
  }
}

static void STDMETHODCALLTYPE HookExecute(ID3D11DeviceContext* context, ID3D11CommandList* list, BOOL restore) {
  RunExecute(context, list, restore, original_execute);
}

static void STDMETHODCALLTYPE HookDeferredExecute(ID3D11DeviceContext* context, ID3D11CommandList* list, BOOL restore) {
  RunExecute(context, list, restore, original_deferred_execute);
}

template <size_t context_index>
static void STDMETHODCALLTYPE HookDrawAuto(ID3D11DeviceContext* context) {
  const HookCall call;
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, "DrawAuto");
  original_draw_auto[context_index](context);
}

template <size_t context_index, size_t indexed>
static void STDMETHODCALLTYPE HookDrawIndirect(ID3D11DeviceContext* context, ID3D11Buffer* arguments, UINT offset) {
  const HookCall call;
  mgsv_probe::native_ownership::WorkRecorded(context, false);
  const mgsv_probe::stability::WorkScope stability(context, indexed != 0u ? "DrawIndexedInstancedIndirect" : "DrawInstancedIndirect", {static_cast<int64_t>(reinterpret_cast<uintptr_t>(arguments)), offset});
  original_draw_indirect[context_index][indexed](context, arguments, offset);
}

// One resolve contains the raw trace, its geometry/material inputs, and the
// final weighted result. Copies remain beside that dispatch in its GPU stream.
static bool CaptureReflectionDispatch(ID3D11DeviceContext* context, UINT x, UINT y, UINT z, Dispatch dispatch) {
  ComPtr<ID3D11ComputeShader> shader;
  context->CSGetShader(&shader, nullptr, nullptr);
  ShaderTag tag;
  UINT bytes = sizeof(tag);
  if (shader == nullptr || FAILED(shader->GetPrivateData(SHADER_TAG, &bytes, &tag)) || bytes != sizeof(tag) || tag.stage != Stage::REFLECTION_RESOLVE) return false;
  std::shared_ptr<Capture> capture;
  ComPtr<ID3D11UnorderedAccessView> output;
  try {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    {
      const std::unique_lock lock(state.mutex);
      if (device.Get() == state.device && reflection_requested.load(std::memory_order_relaxed) && state.capture == nullptr) {
        if (!state.capture_request.empty() && tag.generation != state.capture_generation) return false;
        capture = std::make_shared<Capture>();
        capture->reflection = true;
        capture->recording_context = context;
        const D3D11_QUERY_DESC query = {.Query = D3D11_QUERY_EVENT};
        if (FAILED(state.device->CreateQuery(&query, &capture->completion))) throw std::runtime_error("reflection query creation failed");
        state.capture = capture;
        // Keep the request active until export so Finish/Execute also observe
        // deferred reflection copies, even though this is not a pixel capture.
        state.status = "Copying reflection resolve inputs and output";
      }
    }
    if (capture != nullptr) {
      capture->stages.push_back({{"name", "reflection_resolve"}, {"shader_generation", tag.generation}, {"bytecode_fnv1a64", tag.bytecode_fnv1a64}, {"bytecode_size", tag.byte_count}, {"groups", {x, y, z}}, {"context", reinterpret_cast<uintptr_t>(context)}, {"deferred", context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED}});
      for (const auto& [slot, role] : std::array{
               std::pair{0u, "normal"}, std::pair{1u, "material"}, std::pair{2u, "depth"}, std::pair{3u, "scene_color"},
               std::pair{7u, "material_palette"}, std::pair{17u, "scene_environment"},
               std::pair{8u, "filtered_reflection"}, std::pair{11u, "history_geometry"}, std::pair{13u, "hit_distance"},
               std::pair{19u, "raw_reflection"}}) {
        ComPtr<ID3D11ShaderResourceView> input;
        ComPtr<ID3D11Resource> resource;
        context->CSGetShaderResources(slot, 1u, &input);
        if (input == nullptr) throw std::runtime_error(std::string("missing reflection input ") + role);
        D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
        input->GetDesc(&view);
        if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0u) throw std::runtime_error("unsupported reflection input view");
        input->GetResource(&resource);
        CaptureResource(context, capture.get(), 0u, role, resource.Get(), view.Format, 0u, 0u, view.Texture2D.MipLevels);
      }
      for (const auto& [slot, role] : std::array{std::pair{2u, "scene"}, std::pair{3u, "native_system"}, std::pair{4u, "native_composite"}, std::pair{5u, "native_trace"}, std::pair{13u, "settings"}}) {
        ComPtr<ID3D11DeviceContext1> context1;
        ComPtr<ID3D11Buffer> buffer;
        UINT first = 0u;
        UINT count = 0u;
        if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
          context1->CSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
        } else {
          context->CSGetConstantBuffers(slot, 1u, &buffer);
        }
        CaptureResource(context, capture.get(), 0u, role, buffer.Get(), DXGI_FORMAT_UNKNOWN, first, count);
      }
      context->CSGetUnorderedAccessViews(0u, 1u, &output);
      if (output == nullptr) throw std::runtime_error("missing reflection resolve output");
    }
  } catch (const std::exception& error) {
    Fail(error.what());
    capture.reset();
  }
  dispatch(context, x, y, z);
  if (capture == nullptr) return true;
  try {
    ComPtr<ID3D11Resource> resource;
    D3D11_UNORDERED_ACCESS_VIEW_DESC view = {};
    output->GetDesc(&view);
    output->GetResource(&resource);
    CaptureResource(context, capture.get(), 0u, "resolved_reflection", resource.Get(), view.Format);
    if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      context->End(capture->completion.Get());
    }
    {
      const std::unique_lock lock(state.mutex);
      if (state.capture == capture) {
        capture->query_issued = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
        state.status = (capture->query_issued ? "Waiting for GPU completion" : "Waiting for reflection recording to finish and execute");
      }
    }
    observing.store(false, std::memory_order_release);
  } catch (const std::exception& error) {
    Fail(error.what());
  }
  return true;
}

// Select one immutable bundle at trace and retain it through resolve. Old
// deferred lists keep their recorded shaders; new recording uses the new set.
// The compiled temporal signature separates history between those generations.
struct BendSelection {
  ComPtr<ID3D11ComputeShader> original;
  ComPtr<ID3D11ComputeShader> replacement;
};

}  // namespace

// Keep setup, clear, and trace from one version, even if a reload occurs while
// another thread records a light. Cached command lists retain their version.
static BendSelection SelectBendShader(ID3D11DeviceContext* context) {
  BendSelection result;
  if (!bend_editing.load(std::memory_order_acquire)) return result;
  context->CSGetShader(&result.original, nullptr, nullptr);
  ShaderTag tag;
  UINT bytes = sizeof(tag);
  if (result.original == nullptr || FAILED(result.original->GetPrivateData(SHADER_TAG, &bytes, &tag)) || bytes != sizeof(tag)
      || tag.stage < Stage::BEND_SETUP || tag.stage > Stage::BEND_TRACE) return result;
  const auto pass = static_cast<size_t>(tag.stage) - static_cast<size_t>(Stage::BEND_SETUP);
  std::shared_ptr<const BendShaders> selected_bundle;
  std::shared_ptr<const BendShaders> retired_bundle;
  const std::unique_lock lock(state.mutex);
  auto chain = std::ranges::find(state.bend_chains, context, &BendChain::context);
  if (pass == 0u) {
    if (chain == state.bend_chains.end()) {
      if (state.live_bend == nullptr) return result;
      state.bend_chains.push_back({.context = context, .shaders = state.live_bend});
      chain = std::prev(state.bend_chains.end());
    } else {
      retired_bundle = std::move(chain->shaders);
      chain->shaders = state.live_bend;
    }
  }
  if (chain != state.bend_chains.end() && chain->shaders != nullptr) {
    selected_bundle = chain->shaders;
    result.replacement = selected_bundle->shaders[pass];
  }
  if (pass == 2u) {
    state.last_recorded_bend_generation = chain != state.bend_chains.end() && chain->shaders != nullptr ? chain->shaders->generation : 0u;
    ++state.recorded_bend_traces;
    std::erase_if(state.bend_chains, [context](const auto& entry) { return entry.context == context; });
    // Restore must also stop per-dispatch shader lookups once every leased
    // chain finishes. Otherwise an idle probe keeps adding recording overhead.
    if (state.live_bend == nullptr && state.bend_chains.empty()) {
      bend_editing.store(false, std::memory_order_release);
    }
  }
  return result;
}

static void RunBendIndirect(ID3D11DeviceContext* context, ID3D11Buffer* arguments, UINT offset, DispatchIndirect dispatch) {
  const auto selected = SelectBendShader(context);
  const ComputeShaderRestore restore = {.context = selected.replacement != nullptr ? context : nullptr, .shader = selected.original};
  if (selected.replacement != nullptr) {
    context->CSSetShader(selected.replacement.Get(), nullptr, 0u);
  }
  mgsv_probe::native_ownership::WorkRecorded(context, true);
  const mgsv_probe::stability::WorkScope stability(context, "DispatchIndirect", {static_cast<int64_t>(reinterpret_cast<uintptr_t>(arguments)), offset}, true);
  dispatch(context, arguments, offset);
}

static void STDMETHODCALLTYPE HookDispatchIndirect(ID3D11DeviceContext* context, ID3D11Buffer* arguments, UINT offset) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, ComputeOperation(context, "DispatchIndirect"), true);
  RunBendIndirect(context, arguments, offset, original_dispatch_indirect[0]);
}

static void STDMETHODCALLTYPE HookDeferredDispatchIndirect(ID3D11DeviceContext* context, ID3D11Buffer* arguments, UINT offset) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, ComputeOperation(context, "DispatchIndirect"), true);
  RunBendIndirect(context, arguments, offset, original_dispatch_indirect[1]);
}

namespace {

bool RunReflectionDispatch(ID3D11DeviceContext* context, UINT x, UINT y, UINT z, Dispatch dispatch) {
  if (!reflection_editing.load(std::memory_order_acquire) && !observing.load(std::memory_order_acquire)) return false;
  ComPtr<ID3D11ComputeShader> original;
  context->CSGetShader(&original, nullptr, nullptr);
  ShaderTag tag;
  UINT bytes = sizeof(tag);
  if (original == nullptr || FAILED(original->GetPrivateData(SHADER_TAG, &bytes, &tag)) || bytes != sizeof(tag)
      || tag.stage < Stage::REFLECTION_TRACE || tag.stage > Stage::REFLECTION_RESOLVE) return false;
  const size_t pass = static_cast<size_t>(tag.stage) - static_cast<size_t>(Stage::REFLECTION_TRACE);
  std::shared_ptr<const ReflectionShaders> bundle;
  try {
    const std::unique_lock lock(state.mutex);
    const auto chain = std::ranges::find(state.reflection_chains, context, &ReflectionChain::context);
    if (pass == 0u) {
      bundle = state.live_reflections;
      if (chain == state.reflection_chains.end()) {
        state.reflection_chains.push_back({.context = context, .shaders = bundle});
      } else {
        chain->shaders = bundle;
      }
    } else if (chain != state.reflection_chains.end()) {
      bundle = chain->shaders;
    }
  } catch (const std::exception& error) {
    Fail(error.what());
    return false;
  }
  const ComputeShaderRestore restore = {.context = bundle != nullptr ? context : nullptr, .shader = original};
  if (bundle != nullptr) {
    context->CSSetShader(bundle->shaders[pass].Get(), nullptr, 0u);
    tag.generation = bundle->generation;
  }
  if (!observing.load(std::memory_order_acquire) || !CaptureReflectionDispatch(context, x, y, z, dispatch)) {
    dispatch(context, x, y, z);
  }
  if (pass == 3u) {
    const std::unique_lock lock(state.mutex);
    state.last_recorded_generation = tag.generation;
    ++state.recorded_resolves;
    std::erase_if(state.reflection_chains, [context](const auto& chain) { return chain.context == context; });
  }
  return true;
}

static void STDMETHODCALLTYPE HookDeferredDispatch(ID3D11DeviceContext* context, UINT x, UINT y, UINT z) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, ComputeOperation(context, "Dispatch"), true);
  const auto selected = SelectBendShader(context);
  const ComputeShaderRestore restore = {.context = selected.replacement != nullptr ? context : nullptr, .shader = selected.original};
  if (selected.replacement != nullptr) {
    context->CSSetShader(selected.replacement.Get(), nullptr, 0u);
  }
  mgsv_probe::native_ownership::WorkRecorded(context, true);
  const mgsv_probe::stability::WorkScope stability(context, "Dispatch", {x, y, z}, true);
  if (RunReflectionDispatch(context, x, y, z, original_deferred_dispatch)) return;
  original_deferred_dispatch(context, x, y, z);
}

void STDMETHODCALLTYPE HookDispatch(ID3D11DeviceContext* context, UINT x, UINT y, UINT z) {
  const HookCall call;
  const mgsv_probe::profiling::TimingScope timing(context, ComputeOperation(context, "Dispatch"), true);
  const auto selected = SelectBendShader(context);
  const ComputeShaderRestore restore = {.context = selected.replacement != nullptr ? context : nullptr, .shader = selected.original};
  if (selected.replacement != nullptr) {
    context->CSSetShader(selected.replacement.Get(), nullptr, 0u);
  }
  mgsv_probe::native_ownership::WorkRecorded(context, true);
  const mgsv_probe::stability::WorkScope stability(context, "Dispatch", {x, y, z}, true);
  if (RunReflectionDispatch(context, x, y, z, original_dispatch)) return;
  if (!observing.load(std::memory_order_acquire)) {
    original_dispatch(context, x, y, z);
    return;
  }
  std::shared_ptr<Capture> capture;
  ShaderTag tag;
  size_t record_index = 0u;
  std::array<ComPtr<ID3D11ShaderResourceView>, 12> inputs;
  std::array<ComPtr<ID3D11UnorderedAccessView>, 5> outputs;
  const auto save_input = [&](UINT slot, const char* role) {
    if (inputs[slot] == nullptr) throw std::runtime_error(std::string("missing input ") + role);
    ComPtr<ID3D11Resource> resource;
    inputs[slot]->GetResource(&resource);
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
    inputs[slot]->GetDesc(&view);
    if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0u) throw std::runtime_error("unsupported input view");
    CaptureResource(context, capture.get(), record_index, role, resource.Get(), view.Format, 0u, 0u, view.Texture2D.MipLevels);
  };
  try {
    {
      const std::shared_lock lock(state.mutex);
      if (context == state.immediate) {
        capture = state.capture;
      }
    }
    if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      ComPtr<ID3D11ComputeShader> shader;
      context->CSGetShader(&shader, nullptr, nullptr);
      UINT bytes = sizeof(tag);
      if (shader != nullptr) {
        if (FAILED(shader->GetPrivateData(SHADER_TAG, &bytes, &tag)) || bytes != sizeof(tag)) {
          tag = {};
        }
      }
      if (tag.stage != Stage::UNKNOWN && tag.stage <= Stage::APPLY) {
        {
          const std::unique_lock lock(state.mutex);
          if (context != state.immediate) {
            tag.stage = Stage::UNKNOWN;
          } else if (tag.stage == Stage::TRACE && state.armed) {
            capture = std::make_shared<Capture>();
            state.capture = capture;
            state.armed = false;
            state.status = "Copying one immediate-context lighting chain";
          } else if (tag.stage == Stage::TRACE && capture != nullptr && !capture->query_issued) {
            throw std::runtime_error("another trace started before the captured chain reached application");
          }
        }
        if (capture != nullptr && !capture->query_issued && tag.stage != Stage::UNKNOWN) {
          if (capture->completion == nullptr) {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            const D3D11_QUERY_DESC query = {.Query = D3D11_QUERY_EVENT};
            if (FAILED(device->CreateQuery(&query, &capture->completion))) throw std::runtime_error("cannot create completion query");
          }
          std::array<ID3D11ShaderResourceView*, 12> bound_inputs = {};
          std::array<ID3D11UnorderedAccessView*, 5> bound_outputs = {};
          context->CSGetShaderResources(0u, static_cast<UINT>(bound_inputs.size()), bound_inputs.data());
          context->CSGetUnorderedAccessViews(0u, static_cast<UINT>(bound_outputs.size()), bound_outputs.data());
          for (size_t index = 0u; index < inputs.size(); ++index) inputs[index].Attach(bound_inputs[index]);
          for (size_t index = 0u; index < outputs.size(); ++index) outputs[index].Attach(bound_outputs[index]);
          record_index = capture->stages.size();
          Json record = {{"name", STAGE_NAMES[static_cast<size_t>(tag.stage)]}, {"bytecode_fnv1a64", tag.bytecode_fnv1a64}, {"bytecode_size", tag.byte_count}, {"groups", {x, y, z}}, {"inputs", Json::array()}, {"outputs", Json::array()}};
          record["diffuse_layout"] = "gi_rgb_ao_alpha_negative_missing";
          for (const auto& input : inputs) {
            ComPtr<ID3D11Resource> resource;
            if (input != nullptr) {
              input->GetResource(&resource);
            }
            record["inputs"].push_back(reinterpret_cast<uintptr_t>(resource.Get()));
          }
          for (const auto& output : outputs) {
            ComPtr<ID3D11Resource> resource;
            if (output != nullptr) {
              output->GetResource(&resource);
            }
            record["outputs"].push_back(reinterpret_cast<uintptr_t>(resource.Get()));
          }
          if (tag.stage != Stage::TRACE) {
            const auto expected_diffuse = reinterpret_cast<uintptr_t>(capture->current_diffuse.Get());
            if (record["inputs"][0] != expected_diffuse) throw std::runtime_error("lighting stages do not share the expected diffuse resource edge");
            const UINT specular_slot = (tag.stage == Stage::FILTER ? 4u : 9u);
            record["specular_edge_matches"] = record["inputs"][specular_slot] == reinterpret_cast<uintptr_t>(capture->current_specular.Get());
          }
          capture->stages.push_back(std::move(record));
          for (const UINT slot : {0u, 13u}) {
            ComPtr<ID3D11DeviceContext1> context1;
            ComPtr<ID3D11Buffer> buffer;
            UINT first = 0u;
            UINT count = 0u;
            if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
              context1->CSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
            } else {
              context->CSGetConstantBuffers(slot, 1u, &buffer);
            }
            CaptureResource(context, capture.get(), record_index, slot == 0u ? "geometry" : "settings", buffer.Get(), DXGI_FORMAT_UNKNOWN, first, count);
          }
          if (tag.stage == Stage::TRACE) {
            save_input(0u, "depth");
            save_input(1u, "normal");
            save_input(3u, "source_diffuse");
            save_input(4u, "source_albedo");
            save_input(7u, "material");
            save_input(8u, "environment");
          } else if (tag.stage == Stage::TEMPORAL) {
            // Keep the actual history and camera inputs, so offline replay
            // need not substitute a static camera or invented motion.
            save_input(0u, "current_diffuse");
            save_input(3u, "velocity");
            save_input(4u, "object_velocity");
            save_input(5u, "previous_diffuse");
            save_input(6u, "previous_geometry");
            save_input(9u, "current_specular");
            save_input(10u, "previous_specular");
            Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
            context->QueryInterface(IID_PPV_ARGS(&context1));
            for (UINT slot : {1u, 2u}) {
              ComPtr<ID3D11Buffer> buffer;
              UINT first = 0u, count = 0u;
              if (context1 != nullptr) {
                context1->CSGetConstantBuffers1(slot, 1u, &buffer, &first, &count);
              } else {
                context->CSGetConstantBuffers(slot, 1u, &buffer);
              }
              if (buffer != nullptr) {
                CaptureResource(context, capture.get(), record_index, slot == 1u ? "current_scene" : "previous_scene", buffer.Get(), DXGI_FORMAT_UNKNOWN, first, count);
              }
            }
          } else if (tag.stage == Stage::APPLY) {
            save_input(1u, "depth");
            save_input(4u, "normal");
            save_input(5u, "environment");
            save_input(6u, "material");
            save_input(7u, "raw_specular");
            save_input(8u, "temporal_specular");
            save_input(9u, "filtered_specular");
          }
        } else {
          capture.reset();
        }
      } else {
        capture.reset();
      }
    } else {
      capture.reset();
    }
  } catch (const std::exception& error) {
    Fail(error.what());
    capture.reset();
  }
  // Every native dispatch executes exactly once, including capture failures.
  // No probe lock is held while calling the driver or another hook.
  original_dispatch(context, x, y, z);
  if (capture == nullptr) return;
  try {
    const UINT slot = SPECULAR_OUTPUT_SLOTS[static_cast<size_t>(tag.stage)];
    if (outputs[slot] == nullptr) throw std::runtime_error("missing specular output");
    ComPtr<ID3D11Resource> resource;
    D3D11_UNORDERED_ACCESS_VIEW_DESC view = {};
    outputs[slot]->GetResource(&resource);
    outputs[slot]->GetDesc(&view);
    CaptureResource(context, capture.get(), record_index, "specular", resource.Get(), view.Format);
    if (tag.stage == Stage::APPLY) {
      context->End(capture->completion.Get());
      {
        const std::unique_lock lock(state.mutex);
        capture->query_issued = true;
        state.status = "Waiting for GPU completion";
      }
      observing.store(false, std::memory_order_release);
    } else {
      capture->current_specular = resource;
      const UINT diffuse_slot = (tag.stage == Stage::TRACE ? 1u : 0u);
      if (outputs[diffuse_slot] == nullptr) throw std::runtime_error("missing diffuse resource edge");
      outputs[diffuse_slot]->GetResource(capture->current_diffuse.ReleaseAndGetAddressOf());
      // One requested capture now preserves both lighting signals, not only
      // the resource identity used to connect the next pass.
      D3D11_UNORDERED_ACCESS_VIEW_DESC diffuse_view = {};
      outputs[diffuse_slot]->GetDesc(&diffuse_view);
      CaptureResource(context, capture.get(), record_index, "indirect_diffuse", capture->current_diffuse.Get(), diffuse_view.Format);
    }
  } catch (const std::exception& error) {
    Fail(error.what());
  }
}

void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout /*layout*/,
                    uint32_t count, const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d11 || count != 1u) return;
  for (uint32_t index = 0u; index < count; ++index) {
    if (subobjects[index].data == nullptr) continue;
    const auto* shader = static_cast<const reshade::api::shader_desc*>(subobjects[index].data);
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::compute_shader) {
      LabelShader(reinterpret_cast<ID3D11ComputeShader*>(pipeline.handle), shader->code, shader->code_size);  // NOLINT(performance-no-int-to-ptr)
    } else if (subobjects[index].type == reshade::api::pipeline_subobject_type::pixel_shader) {
      LabelPixelShader(reinterpret_cast<ID3D11PixelShader*>(pipeline.handle), shader->code, shader->code_size);  // NOLINT(performance-no-int-to-ptr)
    } else if (subobjects[index].type == reshade::api::pipeline_subobject_type::vertex_shader) {
      mgsv_probe::stability::Identify(reinterpret_cast<ID3D11VertexShader*>(pipeline.handle), shader->code, shader->code_size, renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(shader->code), shader->code_size));
    }
  }
}

void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  mgsv_probe::projection_capture::Install();
  mgsv_probe::command_tree::Install();
  mgsv_probe::plugin_scope::Install();
  auto* native = reinterpret_cast<ID3D11Device*>(device->get_native());  // NOLINT(performance-no-int-to-ptr)
  ComPtr<ID3D11DeviceContext> immediate;
  native->GetImmediateContext(&immediate);
  if (immediate == nullptr) return;
  {
    const std::unique_lock lock(state.mutex);
    if (state.device != nullptr) return;
    state.device = native;
    state.immediate = immediate.Get();
  }
  try {
    std::array<ShaderIdentity, STAGE_NAMES.size() - 1u> shaders;
    const std::array names = {"gtvbgi.cso", "gtvbgi_temporal.cso", "gtvbgi_filter.cso", "gtvbgi_add.cso", "reflection_trace.cso", "reflection_temporal.cso", "reflection_filter.cso", "reflection_resolve.cso", "bend_setup.cso", "bend_clear.cso", "bend_trace.cso", "gtvbgi_depth_mips.cso"};
    const auto directory = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "build/mgsv.include/embed";
    {
      std::vector<mgsv_probe::stability::Reference> references;
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().extension() != ".cso") continue;
        std::ifstream input(entry.path(), std::ios::binary | std::ios::ate);
        const auto length = input ? static_cast<size_t>(input.tellg()) : 0u;
        if (length == 0u || length > 16u * 1024u * 1024u) continue;
        mgsv_probe::stability::Reference reference = {.name = entry.path().stem().string(), .bytes = std::vector<uint8_t>(length)};
        input.seekg(0);
        input.read(reinterpret_cast<char*>(reference.bytes.data()), static_cast<std::streamsize>(length));
        if (!input) throw std::runtime_error("cannot load stability shader reference");
        reference.fingerprint = mgsv_probe::stability::Fingerprint(reference.bytes.data(), reference.bytes.size());
        const auto identical = std::ranges::find_if(references, [&reference](const auto& known) {
          return known.fingerprint == reference.fingerprint && known.bytes == reference.bytes;
        });
        if (identical != references.end()) {
          identical->aliases.push_back(reference.name);
          continue;
        }
        references.push_back(std::move(reference));
      }
      const std::unique_lock lock(mgsv_probe::stability::state.mutex);
      mgsv_probe::stability::state.references = std::move(references);
    }
    for (size_t index = 0u; index < shaders.size(); ++index) {
      std::ifstream file(directory / names[index], std::ios::binary | std::ios::ate);
      if (!file && index >= 4u && index <= 7u && !MGSV_PROBE_HAS_REFLECTIONS) continue;
      if (!file) {
        // That stage cannot be identified or reloaded. The rest of the probe still works.
        reshade::log::message(reshade::log::level::warning, (std::string("MgsvLightingProbe: missing reference bytecode: ") + names[index] + "; that stage is not identified").c_str());
        continue;
      }
      const auto size = static_cast<size_t>(file.tellg());
      if (size == 0u || size > 16u * 1024u * 1024u) throw std::runtime_error("invalid reference bytecode size");
      shaders[index].stage = static_cast<Stage>(index + 1u);
      shaders[index].bytecode.resize(size);
      file.seekg(0);
      file.read(reinterpret_cast<char*>(shaders[index].bytecode.data()), static_cast<std::streamsize>(size));
      if (!file) throw std::runtime_error("reference bytecode read failed");
    }
    {
      const std::unique_lock lock(state.mutex);
      state.shaders = std::move(shaders);
    }
    std::array<PixelIdentity, PIXEL_SHADER_COUNT> pixels;
    {
      const std::shared_lock lock(state.mutex);
      pixels = state.pixel_shaders;
    }
    const auto load_reference = [&directory](PixelIdentity* pixel, bool required) {
      std::ifstream file(directory / (pixel->name + ".cso"), std::ios::binary | std::ios::ate);
      if (!file) {
        if (required) throw std::runtime_error("missing material reference bytecode: " + pixel->name);
        return;  // Unmodified native shaders are identified by their original CRC.
      }
      const auto size = static_cast<size_t>(file.tellg());
      if (size == 0u || size > 16u * 1024u * 1024u) throw std::runtime_error("invalid pixel reference bytecode size");
      pixel->bytecode.resize(size);
      file.seekg(0);
      file.read(reinterpret_cast<char*>(pixel->bytecode.data()), static_cast<std::streamsize>(size));
      if (!file) throw std::runtime_error("pixel reference bytecode read failed");
    };
    for (auto& pixel : pixels) {
      load_reference(&pixel, false);
    }
    // The local probe already reads this build's shader files. Read the host
    // registry once too, keeping its producers authoritative without another
    // hash list or embedding their bytecode into the probe binary.
    std::vector<PixelIdentity> material_producers;
    std::ifstream registry(directory.parent_path().parent_path().parent_path() / "src/games/mgsv/materials/native/material_shaders.h");
    if (!registry) throw std::runtime_error("cannot read the host material registry");
    constexpr std::string_view hash_prefix = ".hash = 0x";
    bool reading_materials = false;
    for (std::string line; std::getline(registry, line);) {
      if (line.find("MATERIAL_SHADERS =") != std::string::npos) {
        reading_materials = true;
        continue;
      }
      if (!reading_materials) continue;
      // The same header also declares terrain vertex ports. They are not
      // pixel reload candidates and have a different signature contract.
      if (line.find("});") != std::string::npos) break;
      const auto position = line.find(hash_prefix);
      if (position == std::string::npos) continue;
      const auto first = position + hash_prefix.size();
      if (line.size() - first < 8u) throw std::runtime_error("invalid host material hash");
      uint32_t hash = 0u;
      const auto parsed = std::from_chars(line.data() + first, line.data() + first + 8u, hash, 16);
      if (parsed.ec != std::errc{} || parsed.ptr != line.data() + first + 8u || hash == 0u
          || std::ranges::find(material_producers, hash, &PixelIdentity::hash) != material_producers.end()) throw std::runtime_error("invalid or duplicate host material hash");
      PixelIdentity pixel = {.hash = hash, .name = std::format("0x{:08X}", hash), .label = "Material G-buffer producer"};
      load_reference(&pixel, true);
      material_producers.push_back(std::move(pixel));
    }
    if (material_producers.empty()) throw std::runtime_error("host material registry is empty");
    std::vector<PixelIdentity> embedded_shaders;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
      const auto name = entry.path().stem().string();
      if (entry.path().extension() != ".cso" || name.size() != 10u || !name.starts_with("0x")) continue;
      uint32_t hash = 0u;
      const auto parsed = std::from_chars(name.data() + 2u, name.data() + name.size(), hash, 16);
      if (parsed.ec != std::errc{} || parsed.ptr != name.data() + name.size()
          || std::ranges::find(pixels, hash, &PixelIdentity::hash) != pixels.end()
          || std::ranges::find(material_producers, hash, &PixelIdentity::hash) != material_producers.end()) continue;
      PixelIdentity shader = {.hash = hash, .name = name, .label = "Embedded shader"};
      load_reference(&shader, true);
      embedded_shaders.push_back(std::move(shader));
    }
    {
      const std::unique_lock lock(state.mutex);
      state.pixel_shaders = std::move(pixels);
      state.material_producers = std::move(material_producers);
      state.embedded_shaders = std::move(embedded_shaders);
    }
    ComPtr<ID3D11DeviceContext> deferred;
    if (FAILED(native->CreateDeferredContext(0u, &deferred))) throw std::runtime_error("cannot inspect deferred-context draw methods");
    const std::array<void**, 2> tables = {*reinterpret_cast<void***>(immediate.Get()), *reinterpret_cast<void***>(deferred.Get())};
    for (size_t index = 0u; index < tables.size(); ++index) {
      original_map[index] = reinterpret_cast<Map>(tables[index][14]);
      original_unmap[index] = reinterpret_cast<Unmap>(tables[index][15]);
      original_clear_target[index] = reinterpret_cast<ClearRenderTarget>(tables[index][50]);
      original_clear_depth[index] = reinterpret_cast<ClearDepth>(tables[index][53]);
      original_copy_region[index] = reinterpret_cast<CopySubresourceRegion>(tables[index][46]);
      original_copy[index] = reinterpret_cast<CopyResource>(tables[index][47]);
      original_update[index] = reinterpret_cast<UpdateSubresource>(tables[index][48]);
      original_draw[index] = reinterpret_cast<Draw>(tables[index][13]);
      original_draw_indexed[index] = reinterpret_cast<DrawIndexed>(tables[index][12]);
      original_draw_instanced[index] = reinterpret_cast<DrawInstanced>(tables[index][21]);
      original_draw_indexed_instanced[index] = reinterpret_cast<DrawIndexedInstanced>(tables[index][20]);
      original_dispatch_indirect[index] = reinterpret_cast<DispatchIndirect>(tables[index][42]);
      original_draw_auto[index] = reinterpret_cast<DrawAuto>(tables[index][38]);
      original_draw_indirect[index][0] = reinterpret_cast<DispatchIndirect>(tables[index][40]);
      original_draw_indirect[index][1] = reinterpret_cast<DispatchIndirect>(tables[index][39]);
    }
    std::array<ComPtr<ID3D11DeviceContext1>, 2> contexts1;
    immediate.As(&contexts1[0]);
    deferred.As(&contexts1[1]);
    for (size_t index = 0u; index < contexts1.size(); ++index) {
      if (contexts1[index] == nullptr) continue;
      auto** table = *reinterpret_cast<void***>(contexts1[index].Get());
      original_copy_region1[index] = reinterpret_cast<CopyRegion1>(table[115]);
      original_clear_view[index] = reinterpret_cast<ClearView>(table[132]);
    }
    original_create = reinterpret_cast<CreateComputeShader>((*reinterpret_cast<void***>(native))[18]);
    original_create_pixel = reinterpret_cast<CreatePixelShader>((*reinterpret_cast<void***>(native))[15]);
    original_create_vertex = reinterpret_cast<CreateVertexShader>((*reinterpret_cast<void***>(native))[12]);
    original_dispatch = reinterpret_cast<Dispatch>((*reinterpret_cast<void***>(immediate.Get()))[41]);
    original_deferred_dispatch = reinterpret_cast<Dispatch>(tables[1][41]);
    original_finish = reinterpret_cast<FinishCommandList>(tables[1][114]);
    original_execute = reinterpret_cast<ExecuteCommandList>(tables[0][58]);
    original_deferred_execute = reinterpret_cast<ExecuteCommandList>(tables[1][58]);
    std::vector<renodx::utils::detour::Function> hooks = {
        renodx::utils::detour::Function{&original_create, HookCreateComputeShader},
        renodx::utils::detour::Function{&original_create_pixel, HookCreatePixelShader},
        renodx::utils::detour::Function{&original_create_vertex, HookCreateVertexShader},
        renodx::utils::detour::Function{&original_dispatch, HookDispatch},
        renodx::utils::detour::Function{original_dispatch_indirect.data(), HookDispatchIndirect},
        renodx::utils::detour::Function{original_draw.data(), HookDraw},
        renodx::utils::detour::Function{original_draw_indexed.data(), HookDrawIndexed},
        renodx::utils::detour::Function{original_draw_instanced.data(), HookDrawInstanced},
        renodx::utils::detour::Function{original_draw_indexed_instanced.data(), HookDrawIndexedInstanced},
        renodx::utils::detour::Function{&original_finish, HookFinish},
        renodx::utils::detour::Function{&original_execute, HookExecute},
        renodx::utils::detour::Function{original_draw_auto.data(), HookDrawAuto<0>},
        renodx::utils::detour::Function{original_draw_indirect[0].data(), HookDrawIndirect<0, 0>},
        renodx::utils::detour::Function{&original_draw_indirect[0][1], HookDrawIndirect<0, 1>},
        renodx::utils::detour::Function{original_map.data(), HookMap},
        renodx::utils::detour::Function{original_unmap.data(), HookUnmap},
        renodx::utils::detour::Function{original_clear_target.data(), HookClearTarget},
        renodx::utils::detour::Function{original_clear_depth.data(), HookClearDepth},
        renodx::utils::detour::Function{original_copy_region.data(), HookCopySubresourceRegion},
        renodx::utils::detour::Function{original_copy.data(), HookCopyResource},
        renodx::utils::detour::Function{original_update.data(), HookUpdateSubresource},
    };
    if (original_execute != original_deferred_execute) {
      hooks.emplace_back(&original_deferred_execute, HookDeferredExecute);
    }
    if (original_draw_auto[0] != original_draw_auto[1]) {
      hooks.emplace_back(&original_draw_auto[1], HookDrawAuto<1>);
    }
    if (original_draw_indirect[0][0] != original_draw_indirect[1][0]) {
      hooks.emplace_back(original_draw_indirect[1].data(), HookDrawIndirect<1, 0>);
    }
    if (original_draw_indirect[0][1] != original_draw_indirect[1][1]) {
      hooks.emplace_back(&original_draw_indirect[1][1], HookDrawIndirect<1, 1>);
    }
    if (original_map[1] != original_map[0]) {
      hooks.emplace_back(&original_map[1], HookDeferredMap);
    }
    if (original_unmap[1] != original_unmap[0]) {
      hooks.emplace_back(&original_unmap[1], HookDeferredUnmap);
    }
    if (original_clear_target[1] != original_clear_target[0]) {
      hooks.emplace_back(&original_clear_target[1], HookDeferredClearTarget);
    }
    if (original_clear_depth[1] != original_clear_depth[0]) {
      hooks.emplace_back(&original_clear_depth[1], HookDeferredClearDepth);
    }
    if (original_copy_region1[0] != nullptr) {
      hooks.emplace_back(&original_copy_region1[0], HookCopyRegion1);
    }
    if (original_copy_region1[1] != nullptr && original_copy_region1[1] != original_copy_region1[0]) {
      hooks.emplace_back(&original_copy_region1[1], HookDeferredCopyRegion1);
    }
    if (original_clear_view[0] != nullptr) {
      hooks.emplace_back(&original_clear_view[0], HookClearView);
    }
    if (original_clear_view[1] != nullptr && original_clear_view[1] != original_clear_view[0]) {
      hooks.emplace_back(&original_clear_view[1], HookDeferredClearView);
    }
    if (original_copy_region[1] != original_copy_region[0]) {
      hooks.emplace_back(&original_copy_region[1], HookDeferredCopySubresourceRegion);
    }
    if (original_copy[1] != original_copy[0]) {
      hooks.emplace_back(&original_copy[1], HookDeferredCopyResource);
    }
    if (original_update[1] != original_update[0]) {
      hooks.emplace_back(&original_update[1], HookDeferredUpdateSubresource);
    }
    if (original_deferred_dispatch != original_dispatch) {
      hooks.emplace_back(&original_deferred_dispatch, HookDeferredDispatch);
    }
    if (original_dispatch_indirect[1] != original_dispatch_indirect[0]) {
      hooks.emplace_back(&original_dispatch_indirect[1], HookDeferredDispatchIndirect);
    }
    if (original_draw[1] != original_draw[0]) {
      hooks.emplace_back(&original_draw[1], HookDeferredDraw);
    }
    if (original_draw_indexed[1] != original_draw_indexed[0]) {
      hooks.emplace_back(&original_draw_indexed[1], HookDeferredDrawIndexed);
    }
    if (original_draw_instanced[1] != original_draw_instanced[0]) {
      hooks.emplace_back(&original_draw_instanced[1], HookDeferredDrawInstanced);
    }
    if (original_draw_indexed_instanced[1] != original_draw_indexed_instanced[0]) {
      hooks.emplace_back(&original_draw_indexed_instanced[1], HookDeferredDrawIndexedInstanced);
    }
    renodx::utils::detour::Install(hooks);
    {
      const std::unique_lock lock(state.mutex);
      state.hooks_installed = true;
      state.installed_hooks = std::move(hooks);
    }
    const std::wstring event_name = L"Local\\RenoDX.MGSV.LightingProbe." + std::to_wstring(GetCurrentProcessId()) + L".Capture";
    auto event = std::shared_ptr<void>(CreateEventW(nullptr, FALSE, FALSE, event_name.c_str()), [](void* handle) {
      if (handle != nullptr) {
        CloseHandle(handle);
      }
    });
    if (event == nullptr) throw std::runtime_error("cannot create capture trigger");
    auto reflection_event = std::shared_ptr<void>(CreateEventW(nullptr, FALSE, FALSE, (event_name + L".Reflections").c_str()), [](void* handle) {
      if (handle != nullptr) {
        CloseHandle(handle);
      }
    });
    if (reflection_event == nullptr) throw std::runtime_error("cannot create reflection capture trigger");
    std::array<std::shared_ptr<void>, PIXEL_SHADER_COUNT> pixel_events;
    for (size_t index = 0u; index < pixel_events.size(); ++index) {
      const auto name = event_name + L".Pixel_" + std::to_wstring(state.pixel_shaders[index].hash);
      pixel_events[index] = std::shared_ptr<void>(CreateEventW(nullptr, FALSE, FALSE, name.c_str()), [](void* handle) {
        if (handle != nullptr) {
          CloseHandle(handle);
        }
      });
      if (pixel_events[index] == nullptr) throw std::runtime_error("cannot create pixel capture trigger");
    }
    auto smaller_event = std::shared_ptr<void>(CreateEventW(nullptr, FALSE, FALSE, (event_name + L".DisplaySmaller").c_str()), [](void* handle) {
      if (handle != nullptr) {
        CloseHandle(handle);
      }
    });
    if (smaller_event == nullptr) throw std::runtime_error("cannot create display capture trigger");
    auto control_event = std::shared_ptr<void>(CreateEventW(nullptr, FALSE, FALSE, (L"Local\\RenoDX.MGSV.LightingProbe." + std::to_wstring(GetCurrentProcessId()) + L".Control").c_str()), [](void* handle) {
      if (handle != nullptr) CloseHandle(handle);
    });
    auto control_ack = std::shared_ptr<void>(CreateEventW(nullptr, TRUE, FALSE, (L"Local\\RenoDX.MGSV.LightingProbe." + std::to_wstring(GetCurrentProcessId()) + L".Control.Complete").c_str()), [](void* handle) {
      if (handle != nullptr) CloseHandle(handle);
    });
    if (control_event == nullptr || control_ack == nullptr) throw std::runtime_error("cannot create probe control events");
    const auto control_directory = directory.parent_path().parent_path().parent_path() / "build/analysis/mgsv/mgsv-probe-control" / std::to_string(GetCurrentProcessId());
    std::filesystem::create_directories(control_directory);
    {
      const std::unique_lock lock(state.mutex);
      state.capture_event = std::move(event);
      state.reflection_event = std::move(reflection_event);
      state.pixel_events = std::move(pixel_events);
      state.smaller_display_event = std::move(smaller_event);
      state.control_event = std::move(control_event);
      state.control_ack = std::move(control_ack);
      state.control_directory = control_directory;
      state.status = "Ready; captures are manual";
    }
    mgsv::engine::views::Install();
    FinishControl("startup", true, "Probe ready; reload and capture are request-driven");
    reshade::log::message(reshade::log::level::info, ("MgsvLightingProbe: ready; native compute and pixel observation; capture event PID=" + std::to_string(GetCurrentProcessId())).c_str());
  } catch (const std::exception& error) {
    Fail(error.what());
  }
}

void Stop() {
  try {
    mgsv_probe::ownership::Complete("Device or probe stopped");
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::warning, error.what());
  }
  mgsv::engine::views::Shutdown();
  mgsv_probe::present_watch::Cancel();
  mgsv_probe::stability::Cancel();
  bool installed;
  std::vector<renodx::utils::detour::Function> hooks;
  {
    const std::shared_lock lock(state.mutex);
    installed = state.hooks_installed;
    hooks = state.installed_hooks;
  }
  observing.store(false, std::memory_order_release);
  pixel_requested.store(0u, std::memory_order_release);
  reflection_requested.store(false, std::memory_order_release);
  reflection_editing.store(false, std::memory_order_release);
  bend_editing.store(false, std::memory_order_release);
  pixel_editing.store(false, std::memory_order_release);
  velocity_vertex_editing.store(false, std::memory_order_release);
  if (installed) {
    try {
      renodx::utils::detour::Uninstall(hooks);
      while (hook_calls.load(std::memory_order_acquire) != 0u) _mm_pause();
    } catch (const std::exception& error) {
      Fail(error.what());
      // Failed removal must not leave callbacks pointing into an unloaded DLL.
      HMODULE pinned = nullptr;
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                         reinterpret_cast<LPCWSTR>(&HookDispatch), &pinned);
      return;
    }
  }
  std::shared_ptr<Capture> retired;
  std::shared_ptr<void> event;
  std::shared_ptr<void> reflection_event;
  std::array<std::shared_ptr<void>, PIXEL_SHADER_COUNT> pixel_events;
  std::shared_ptr<void> smaller_event;
  {
    const std::unique_lock lock(state.mutex);
    retired = std::move(state.capture);
    event = std::move(state.capture_event);
    reflection_event = std::move(state.reflection_event);
    pixel_events.swap(state.pixel_events);
    smaller_event = std::move(state.smaller_display_event);
    state.installed_hooks.clear();
    state.reflection_chains.clear();
    state.live_reflections.reset();
    state.bend_chains.clear();
    state.live_bend.reset();
    state.live_pixels.clear();
    state.material_producers.clear();
    state.embedded_shaders.clear();
    state.velocity_vertex.Reset();
    state.velocity_vertex_revision = 0u;
    velocity_vertex_draws.store(0u, std::memory_order_relaxed);
    state.pixel_revision = 0u;
    state.bend_revision = 0u;
    state.control_event.reset();
    state.control_ack.reset();
    state.capture_request.clear();
    state.revision = 0u;
    state.present_count = 0u;
    state.device = nullptr;
    state.immediate = nullptr;
    state.hooks_installed = false;
    state.armed = false;
    state.status = "Device retired";
  }
}

void OnDestroyDevice(reshade::api::device* device) {
  {
    const std::shared_lock lock(state.mutex);
    if (reinterpret_cast<ID3D11Device*>(device->get_native()) != state.device) return;  // NOLINT(performance-no-int-to-ptr)
  }
  Stop();
}

void OnResetCommandList(reshade::api::command_list* commands) {
  if (commands->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(state.mutex);
  std::erase_if(state.reflection_chains, [commands](const auto& chain) {
    return reinterpret_cast<uintptr_t>(chain.context) == commands->get_native();
  });
  std::erase_if(state.bend_chains, [commands](const auto& chain) {
    return reinterpret_cast<uintptr_t>(chain.context) == commands->get_native();
  });
}

void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, const reshade::api::rect* /*source*/,
               const reshade::api::rect* /*destination*/, uint32_t /*count*/, const reshade::api::rect* /*dirty*/) {
  if (queue->get_device()->get_api() != reshade::api::device_api::d3d11) return;
  std::shared_ptr<Capture> capture;
  std::shared_ptr<void> event;
  std::shared_ptr<void> reflection_event;
  std::array<std::shared_ptr<void>, PIXEL_SHADER_COUNT> pixel_events;
  std::shared_ptr<void> smaller_event;
  std::shared_ptr<void> control_event;
  std::filesystem::path control_directory;
  std::array<uint32_t, PIXEL_SHADER_COUNT> pixel_hashes;
  ID3D11DeviceContext* context;
  {
    const std::unique_lock lock(state.mutex);
    if (reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native()) != state.device) return;  // NOLINT(performance-no-int-to-ptr)
    event = state.capture_event;
    reflection_event = state.reflection_event;
    pixel_events = state.pixel_events;
    smaller_event = state.smaller_display_event;
    for (size_t index = 0u; index < pixel_hashes.size(); ++index) {
      pixel_hashes[index] = state.pixel_shaders[index].hash;
    }
    capture = state.capture;
    context = state.immediate;
    control_event = state.control_event;
    control_directory = state.control_directory;
    ++state.present_count;
    if (!state.capture_request.empty() && state.capture == nullptr
        && !reflection_requested.load(std::memory_order_relaxed) && state.present_count >= state.capture_ready_present) {
      state.armed_at = GetTickCount64();
      state.status = "Waiting for the requested reflection shader generation";
      reflection_requested.store(true, std::memory_order_release);
      observing.store(true, std::memory_order_release);
    }
  }
  mgsv_probe::stability::Present(context);
  mgsv_probe::frame_timeline::Present(context);
  mgsv_probe::scene_census::Present();
  try {
    mgsv_probe::ownership::Present(swapchain != nullptr ? reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()) : nullptr);  // NOLINT(performance-no-int-to-ptr)
    mgsv_probe::plugin_scope::PresentTiming();
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::warning, error.what());
  }
  if (mgsv_probe::present_watch::Status().value("active", false)) {
    ComPtr<ID3D11Texture2D> back_buffer;
    if (swapchain != nullptr) {
      auto* resource = reinterpret_cast<ID3D11Resource*>(swapchain->get_current_back_buffer().handle);  // NOLINT(performance-no-int-to-ptr)
      if (resource != nullptr) {
        resource->QueryInterface(IID_PPV_ARGS(&back_buffer));
      }
    }
    mgsv_probe::present_watch::Present(context, back_buffer.Get());
  }
  if (control_event != nullptr && WaitForSingleObject(control_event.get(), 0u) == WAIT_OBJECT_0) {
    try {
      Json command;
      std::ifstream file(control_directory / "request.json");
      file >> command;
      if (!file) throw std::runtime_error("cannot read probe control request");
      ProcessControl(command);
    } catch (const std::exception& error) {
      FinishControl("invalid_request", false, error.what());
    }
  }
  if (event != nullptr && WaitForSingleObject(event.get(), 0u) == WAIT_OBJECT_0) {
    bool armed = false;
    {
      const std::unique_lock lock(state.mutex);
      if (!mgsv_probe::present_watch::Status().value("active", false) && !mgsv_probe::stability::Status().value("active", false) && state.capture == nullptr && state.hooks_installed && pixel_requested.load(std::memory_order_relaxed) == 0u
          && !reflection_requested.load(std::memory_order_relaxed)) {
        state.armed = true;
        state.armed_at = GetTickCount64();
        state.status = "Waiting for an immediate-context GT-VBGI trace";
        observing.store(true, std::memory_order_release);
        armed = true;
      }
    }
    if (armed) {
      reshade::log::message(reshade::log::level::info, "MgsvLightingProbe: capture armed");
    }
  }
  if (reflection_event != nullptr && WaitForSingleObject(reflection_event.get(), 0u) == WAIT_OBJECT_0) {
    const std::unique_lock lock(state.mutex);
    if (!mgsv_probe::present_watch::Status().value("active", false) && !mgsv_probe::stability::Status().value("active", false) && !state.armed && state.capture == nullptr && state.hooks_installed && pixel_requested.load(std::memory_order_relaxed) == 0u) {
      state.armed_at = GetTickCount64();
      state.status = "Waiting for a reflection resolve";
      reflection_requested.store(true, std::memory_order_release);
      observing.store(true, std::memory_order_release);
    }
  }
  for (size_t index = 0u; index < pixel_events.size(); ++index) {
    if (pixel_events[index] == nullptr || WaitForSingleObject(pixel_events[index].get(), 0u) != WAIT_OBJECT_0) continue;
    ArmPixelCapture(pixel_hashes[index], false);
  }
  if (smaller_event != nullptr && WaitForSingleObject(smaller_event.get(), 0u) == WAIT_OBJECT_0) {
    ArmPixelCapture(0x1FF96E86u, true);
  }
  bool expired = false;
  bool query_issued = false;
  {
    const std::shared_lock lock(state.mutex);
    expired = ((state.armed || reflection_requested.load(std::memory_order_relaxed) || pixel_requested.load(std::memory_order_relaxed) != 0u) && GetTickCount64() - state.armed_at > 10000u)
              || (capture != nullptr && GetTickCount64() - capture->started > 10000u);
    query_issued = capture != nullptr && capture->query_issued;
  }
  if (!query_issued) {
    if (expired) {
      Fail("capture timed out; the selected shader or its completed submission was not observed");
    }
    return;
  }
  BOOL finished = FALSE;
  const HRESULT ready = context->GetData(capture->completion.Get(), &finished, sizeof(finished), D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (ready == S_FALSE || (ready == S_OK && finished == FALSE)) {
    if (expired) {
      Fail("capture timed out waiting for GPU completion");
    }
    return;
  }
  try {
    if (FAILED(ready)) throw std::runtime_error("GPU completion query failed");
    if (capture->pixel && capture->recording_context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      capture->ReadPixelTiming(context);
    }
    const char* capture_directory = "build/analysis/mgsv/mgsv-specular-probe";
    if (capture->reflection) {
      capture_directory = "build/analysis/mgsv/mgsv-reflection-probe";
    } else if (capture->pixel) {
      capture_directory = "build/analysis/mgsv/mgsv-scaling-probe";
    }
    const std::filesystem::path directory = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path()
                                            / capture_directory
                                            / ("capture_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(capture->started));
    std::filesystem::create_directories(directory.parent_path());
    if (!std::filesystem::create_directory(directory)) throw std::runtime_error("capture directory already exists");
    Json manifest = {{"version", 1}, {"process", GetCurrentProcessId()}, {"immediate_context", true}, {"gpu_complete", true}, {"stages", capture->stages}, {"readbacks", Json::array()}, {"settings_bytes", sizeof(ShaderInjectData)}, {"settings_offsets", Json::object()}};
    for (const auto& [name, offset] : SETTING_OFFSETS) {
      manifest["settings_offsets"][name] = offset;
    }
    if (capture->pixel || capture->reflection) {
      manifest["capture_type"] = (capture->reflection ? "reflection_resolve" : "pixel_draw");
      manifest["immediate_context"] = capture->recording_context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    }
    if (capture->reflection) {
      manifest["shader_generation"] = capture->stages[0].at("shader_generation");
    }
    ShaderInjectData captured_settings = {};
    bool settings_available = false;
    bool metadata_available = false;
    uint32_t history_signature = 0u;
    uint32_t trace_height = 0u;
    // These count completed GPU-written alpha markers, not CPU observations.
    // Reuse the exported bytes; ordinary gameplay gets no additional readback.
    std::array<uint64_t, 4> reflection_coverage = {};
    for (const auto& saved : capture->readbacks) {
      if (saved.metadata["role"] == "raw_reflection") {
        trace_height = saved.rows;
      }
    }
    for (const auto& saved : capture->readbacks) {
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(context->Map(saved.staging.Get(), 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) throw std::runtime_error("completed staging resource cannot be mapped");
      std::vector<uint8_t> pixels(static_cast<size_t>(saved.row_bytes) * saved.rows);
      for (uint32_t row = 0u; row < saved.rows; ++row) {
        std::memcpy(pixels.data() + (static_cast<size_t>(row) * saved.row_bytes),
                    static_cast<const uint8_t*>(mapped.pData) + (static_cast<size_t>(row) * mapped.RowPitch), saved.row_bytes);
      }
      context->Unmap(saved.staging.Get(), 0u);
      if (capture->reflection
          && (saved.metadata["role"] == "scene_environment" || saved.metadata["role"] == "resolved_reflection")
          && saved.metadata["storage_format"] == static_cast<uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT)) {
        const size_t counter = (saved.metadata["role"] == "scene_environment" ? 0u : 2u);
        reflection_coverage[counter] += pixels.size() / 8u;
        for (size_t offset = 6u; offset + sizeof(uint16_t) <= pixels.size(); offset += 8u) {
          uint16_t alpha = 0u;
          std::memcpy(&alpha, pixels.data() + offset, sizeof(alpha));
          // Finite nonnegative binary16 values, including either signed zero.
          if ((alpha & 0x7c00u) != 0x7c00u && ((alpha & 0x8000u) == 0u || (alpha & 0x7fffu) == 0u)) {
            ++reflection_coverage[counter + 1u];
          }
        }
      }
      if (capture->reflection && saved.metadata["role"] == "settings") {
        const auto offset = saved.metadata.at("first_constant").get<size_t>() * 16u;
        if (offset + sizeof(captured_settings) <= pixels.size()) {
          std::memcpy(&captured_settings, pixels.data() + offset, sizeof(captured_settings));
          settings_available = true;
        }
      } else if (capture->reflection && saved.metadata["role"] == "history_geometry") {
        const auto offset = static_cast<size_t>(trace_height) * saved.row_bytes + sizeof(uint32_t);
        if (trace_height > 0u && offset + sizeof(history_signature) <= pixels.size()) {
          std::memcpy(&history_signature, pixels.data() + offset, sizeof(history_signature));
          metadata_available = true;
        }
      }
      std::ofstream file(directory / saved.metadata["file"].get<std::string>(), std::ios::binary);
      file.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      if (!file) throw std::runtime_error("capture file write failed");
      manifest["readbacks"].push_back(saved.metadata);
    }
    bool generation_verified = false;
#if MGSV_PROBE_HAS_REFLECTIONS
    if (capture->reflection && settings_available && metadata_available) {
      // Match the GPU-written history hash against the frozen settings and
      // compiler salt. Selecting a shader on the CPU alone is not proof.
      const auto bits = [](float value) { return std::bit_cast<uint32_t>(value); };
      const auto budget = [](float value) {
        if (!std::isfinite(value) || value >= static_cast<float>(std::numeric_limits<uint32_t>::max())) return 0u;
        value = std::max(value, 1.f);
        const auto integral = static_cast<uint32_t>(std::floor(value));
        const auto fraction = value - static_cast<float>(integral);
        return integral + ((fraction > 0.5f || (fraction == 0.5f && (integral & 1u) != 0u)) ? 1u : 0u);
      };
      constexpr uint32_t PRIME = 16777619u;
      constexpr uint32_t SPATIAL_SALT = 0x9e3779b9u;
      const uint32_t signature = ((bits(captured_settings.indirect_lighting_mode >= 0.5f ? 1.f : 0.f) * PRIME
                                   ^ bits(captured_settings.specular_occlusion_strength))
                                  * PRIME)
                                 ^ (static_cast<uint32_t>(captured_settings.reflections_spatial_enabled) * SPATIAL_SALT)
                                 ^ bits(captured_settings.reconstruction_mode);
      const uint32_t source_signature = (bits(captured_settings.ambient_occlusion_strength) * PRIME ^ bits(captured_settings.diffuse_bounce_strength)) * PRIME;
      const uint32_t trace_signature = 0x474C4F53u ^ budget(captured_settings.reflections_trace_steps);
      const uint32_t expected = signature ^ source_signature ^ trace_signature ^ manifest["shader_generation"].get<uint32_t>();
      generation_verified = history_signature == expected;
      manifest["history_signature"] = {{"actual", history_signature}, {"expected", expected}};
      manifest["gpu_generation_verified"] = generation_verified;
    }
#endif
    if (capture->reflection) {
      manifest["gpu_validity_markers"] = {
          {"environment_total", reflection_coverage[0]}, {"environment_valid", reflection_coverage[1]}, {"resolved_total", reflection_coverage[2]}, {"resolved_valid", reflection_coverage[3]}};
      if (generation_verified && reflection_coverage[2] != 0u) {
        std::string message = "MgsvLightingProbe: completed GPU reflection capture: environment markers valid "
                              + std::to_string(reflection_coverage[1]) + "/" + std::to_string(reflection_coverage[0])
                              + "; resolved markers valid " + std::to_string(reflection_coverage[3]) + "/" + std::to_string(reflection_coverage[2]);
        if (reflection_coverage[3] == 0u) {
          message += "; every resolved pixel requests Native fallback";
          if (reflection_coverage[1] == 0u) {
            message += "; scene-environment data is unavailable everywhere; check lighting capture variants and copies";
          }
        }
        reshade::log::message(reflection_coverage[3] == 0u ? reshade::log::level::warning : reshade::log::level::info, message.c_str());
      }
    }
    std::ofstream file(directory / "manifest.json");
    file << manifest.dump(2);
    if (!file) throw std::runtime_error("capture manifest write failed");
    std::shared_ptr<Capture> retired;
    std::string request;
    {
      const std::unique_lock lock(state.mutex);
      retired = std::move(state.capture);
      state.last_capture = directory;
      state.last_capture_generation = (capture->reflection ? manifest["shader_generation"].get<uint32_t>() : 0u);
      state.last_capture_generation_verified = generation_verified;
      state.status = "Capture saved after GPU completion";
      pixel_requested.store(0u, std::memory_order_release);
      reflection_requested.store(false, std::memory_order_release);
      request = state.capture_request;
    }
    if (!request.empty()) {
      FinishControl(request, generation_verified,
                    generation_verified ? "Capture saved after GPU completion; reflection generation verified"
                                        : "GPU history signature did not match the requested reflection generation; inspect the saved capture",
                    directory);
    }
    reshade::log::message(reshade::log::level::info, ("MgsvLightingProbe: completed " + directory.string()).c_str());
  } catch (const std::exception& error) {
    Fail(error.what());
  }
}

void DrawOverlay(reshade::api::effect_runtime* /*runtime*/) {
  std::shared_ptr<void> event;
  std::shared_ptr<void> reflection_event;
  std::array<std::shared_ptr<void>, PIXEL_SHADER_COUNT> pixel_events;
  std::shared_ptr<void> smaller_event;
  std::array<const char*, PIXEL_SHADER_COUNT> labels;
  int selection;
  bool busy;
  std::string status;
  std::string directory;
  uint32_t reflection_generation = 0u;
  {
    const std::shared_lock lock(state.mutex);
    event = state.capture_event;
    reflection_event = state.reflection_event;
    pixel_events = state.pixel_events;
    smaller_event = state.smaller_display_event;
    for (size_t index = 0u; index < labels.size(); ++index) {
      labels[index] = state.pixel_shaders[index].label;
    }
    selection = state.pixel_selection;
    busy = state.armed || state.capture != nullptr || reflection_requested.load(std::memory_order_relaxed) || pixel_requested.load(std::memory_order_relaxed) != 0u;
    status = state.status;
    directory = state.last_capture.string();
    reflection_generation = (state.live_reflections != nullptr ? state.live_reflections->generation : 0u);
  }
  ImGui::TextWrapped("%s", status.c_str());
  const auto stability = mgsv_probe::stability::Status();
  const auto ownership = mgsv_probe::ownership::Status();
  busy = busy || stability.value("active", false) || mgsv_probe::present_watch::Status().value("active", false) || ownership.value("active", false);
  ImGui::BeginDisabled(busy || event == nullptr);
  if (ImGui::Button("Capture next lighting chain")) {
    SetEvent(event.get());
  }
  if (ImGui::Button("Capture reflection resolve") && reflection_event != nullptr) {
    SetEvent(reflection_event.get());
  }
  if (ImGui::Combo("Pixel draw", &selection, labels.data(), static_cast<int>(labels.size()))) {
    const std::unique_lock lock(state.mutex);
    state.pixel_selection = selection;
  }
  if (ImGui::Button("Capture selected pixel draw") && pixel_events[static_cast<size_t>(selection)] != nullptr) {
    SetEvent(pixel_events[static_cast<size_t>(selection)].get());
  }
  if (ImGui::Button("Capture display with smaller input") && smaller_event != nullptr) {
    SetEvent(smaller_event.get());
  }
  if (ImGui::Button("Profile one Present interval")) {
    mgsv_probe::profiling::Request();
  }
  if (ImGui::Button("Record instability timeline (120 frames)")) {
    ProcessControl({{"request", "overlay_stability"}, {"action", "stability"}, {"frames", 120u}, {"pixels", false}, {"label", "overlay timeline"}});
  }
  if (ownership.value("supported", false) && ImGui::Button("Capture native ownership (3 frames)")) {
    ProcessControl({{"request", "overlay_ownership"}, {"action", "ownership"}, {"frames", 3u}, {"label", "overlay ownership"}});
  }
  if (ImGui::Button("Capture reconstruction inputs (4 frames)")) {
    ProcessControl({{"request", "overlay_stability_pixels"}, {"action", "stability"}, {"frames", 4u}, {"pixels", true}, {"budget_mib", 1024u}, {"snapshot_shaders", {"prepare_reconstruction"}}, {"label", "overlay reconstruction inputs"}});
  }
  ImGui::EndDisabled();
  ImGui::TextWrapped("Native ownership — %s", ownership.value("hooks", std::string()).c_str());
  ImGui::TextWrapped("%s (%u/%u frames)", ownership.value("status", std::string()).c_str(), ownership.value("frame", 0u), ownership.value("frames", 0u));
  if (ownership.value("active", false) && ImGui::Button("Cancel ownership capture")) {
    ProcessControl({{"request", "overlay_cancel_ownership"}, {"action", "cancel-ownership"}});
  }
  ImGui::TextWrapped("Stability: %s (%u/%u frames)", stability.value("status", std::string()).c_str(), stability.value("frame", 0u), stability.value("frames", 0u));
  if (stability.value("active", false)) {
    if (ImGui::Button("Mark visible flash")) mgsv_probe::stability::Mark("visible flash");
    if (ImGui::Button("Cancel stability capture")) mgsv_probe::stability::Cancel();
  }
  ImGui::TextWrapped("Copies one lighting chain or pixel draw at its actual GPU position. Deferred pixel draws are exported only after their recorded list executes and its completion query finishes. A manual capture can briefly stall.");
  if (!directory.empty()) {
    ImGui::TextWrapped("Saved: %s", directory.c_str());
  }
  ImGui::Text("Reflection generation: %u (0 = embedded)", reflection_generation);
  ImGui::TextWrapped("Use control.ps1 to compile, reload, restore, and capture without operating this overlay.");
  const auto profile = mgsv_probe::profiling::GetStatus();
  ImGui::TextWrapped("Timing: %s", profile.at("status").get<std::string>().c_str());
  if (ImGui::Button("Restore embedded reflection shaders")) {
    ProcessControl({{"request", "overlay_restore"}, {"action", "restore"}});
  }
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "MGSV Lighting Probe";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "Local capture and reflection shader reload";

extern "C" __declspec(dllexport) bool RunStabilityFixture(const wchar_t* output, bool warp) try {
  namespace stability = mgsv_probe::stability;
  if (output == nullptr || stability::state.session != nullptr || stability::active.load()) return false;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };
  const std::shared_ptr<void> runtime(LoadLibraryW(L"d3d11.dll"), [](void* value) {
    if (value != nullptr) {
      FreeLibrary(static_cast<HMODULE>(value));
    }
  });
  const std::shared_ptr<void> compiler(LoadLibraryW(L"d3dcompiler_47.dll"), [](void* value) {
    if (value != nullptr) {
      FreeLibrary(static_cast<HMODULE>(value));
    }
  });
  require(runtime != nullptr && compiler != nullptr, "fixture runtime/compiler unavailable");
  const auto create = reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(static_cast<HMODULE>(runtime.get()), "D3D11CreateDevice"));
  const auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DCompile"));
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> immediate;
  ComPtr<ID3D11DeviceContext> deferred;
  const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  require(SUCCEEDED(create(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                           &level, 1u, D3D11_SDK_VERSION, &device, nullptr, &immediate)),
          "fixture D3D11 debug device unavailable");
  require(SUCCEEDED(device->CreateDeferredContext(0u, &deferred)), "fixture deferred context unavailable");
  constexpr std::string_view source = "Texture2D<float4> src:register(t0);RWTexture2D<float4> dst:register(u0);cbuffer C:register(b0){float4 x;}[numthreads(8,8,1)]void main(uint3 id:SV_DispatchThreadID){if(id.x<16&&id.y<8)dst[id.xy]=src[id.xy]+x;}";
  ComPtr<ID3DBlob> bytecode;
  ComPtr<ID3DBlob> errors;
  require(SUCCEEDED(compile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "cs_5_0", 0u, 0u, &bytecode, &errors)), "fixture compute compile failed");
  ComPtr<ID3D11ComputeShader> shader;
  require(SUCCEEDED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader)), "fixture compute creation failed");
  {
    const std::unique_lock lock(mgsv_probe::stability::state.mutex);
    const auto* begin = static_cast<const uint8_t*>(bytecode->GetBufferPointer());
    mgsv_probe::stability::state.references.push_back({.name = "fsr3_encode_game_output", .bytes = std::vector<uint8_t>(begin, begin + bytecode->GetBufferSize()), .fingerprint = stability::Fingerprint(begin, bytecode->GetBufferSize())});
  }
  stability::Identify(shader.Get(), bytecode->GetBufferPointer(), bytecode->GetBufferSize(), 1u);
  const D3D11_TEXTURE2D_DESC description = {.Width = 16u, .Height = 8u, .MipLevels = 1u, .ArraySize = 1u, .Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .SampleDesc = {.Count = 1u}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS};
  ComPtr<ID3D11Texture2D> input;
  ComPtr<ID3D11Texture2D> destination;
  require(SUCCEEDED(device->CreateTexture2D(&description, nullptr, &input)) && SUCCEEDED(device->CreateTexture2D(&description, nullptr, &destination)), "fixture textures failed");
  ComPtr<ID3D11RenderTargetView> input_target;
  ComPtr<ID3D11ShaderResourceView> input_view;
  ComPtr<ID3D11UnorderedAccessView> output_view;
  require(SUCCEEDED(device->CreateRenderTargetView(input.Get(), nullptr, &input_target))
              && SUCCEEDED(device->CreateShaderResourceView(input.Get(), nullptr, &input_view))
              && SUCCEEDED(device->CreateUnorderedAccessView(destination.Get(), nullptr, &output_view)),
          "fixture views failed");
  require(renodx::utils::resource::shared.RegisterModule(), "fixture registry registration failed");
  const std::shared_ptr<void> registry_lease(&renodx::utils::resource::shared, [resource = reinterpret_cast<uintptr_t>(input.Get()), view = reinterpret_cast<uintptr_t>(input_view.Get())](void*) {
    renodx::utils::resource::shared.data->resource_view_infos.erase(view);
    renodx::utils::resource::shared.data->resource_infos.erase(resource);
    renodx::utils::resource::shared.UnregisterModule();
  });
  renodx::utils::resource::UpsertResourceInfo({reinterpret_cast<uintptr_t>(input.Get())}, [&](renodx::utils::resource::ResourceInfo* info, bool) {
    info->resource = {reinterpret_cast<uintptr_t>(input.Get())};
    info->clone = {reinterpret_cast<uintptr_t>(destination.Get())};
    info->clone_enabled = true;
  });
  renodx::utils::resource::UpsertResourceViewInfo({reinterpret_cast<uintptr_t>(input_view.Get())}, [&](renodx::utils::resource::ResourceViewInfo* info, bool) {
    info->view = {reinterpret_cast<uintptr_t>(input_view.Get())};
    info->original_resource = {reinterpret_cast<uintptr_t>(input.Get())};
    info->clone_resource = {reinterpret_cast<uintptr_t>(destination.Get())};
    info->clone_enabled = true;
  });
  const std::array<float, 4> first = {0.25f, 0.5f, 0.75f, 1.f};
  const std::array<float, 4> second = {0.75f, 0.25f, 0.5f, 1.f};
  immediate->ClearRenderTargetView(input_target.Get(), first.data());
  std::array<float, 128> constants = {};
  constants[64] = 0.125f;
  const D3D11_BUFFER_DESC constant_description = {.ByteWidth = sizeof(constants), .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  const D3D11_SUBRESOURCE_DATA initial = {.pSysMem = constants.data()};
  ComPtr<ID3D11Buffer> buffer;
  require(SUCCEEDED(device->CreateBuffer(&constant_description, &initial, &buffer)), "fixture constants failed");
  ComPtr<ID3D11DeviceContext1> deferred1;
  require(SUCCEEDED(deferred.As(&deferred1)), "fixture needs ranged constant buffers");
  const UINT first_constant = 16u;
  const UINT constant_count = 16u;
  deferred1->CSSetConstantBuffers1(0u, 1u, buffer.GetAddressOf(), &first_constant, &constant_count);
  deferred->CSSetShader(shader.Get(), nullptr, 0u);
  deferred->CSSetShaderResources(0u, 1u, input_view.GetAddressOf());
  deferred->CSSetUnorderedAccessViews(0u, 1u, output_view.GetAddressOf(), nullptr);
  require(stability::Request({{"pixels", true}, {"frames", 2u}, {"budget_mib", 16u}, {"label", "isolated replay fixture"}}, output), "fixture request failed");
  stability::Present(immediate.Get());
  {
    const stability::WorkScope capture(deferred.Get(), "Dispatch", {2, 1, 1}, true);
    deferred->Dispatch(2u, 1u, 1u);
  }
  ComPtr<ID3D11CommandList> list;
  const HRESULT finished = deferred->FinishCommandList(FALSE, &list);
  require(SUCCEEDED(finished), "fixture finish failed");
  stability::Finish(deferred.Get(), finished, list.Get(), FALSE);
  immediate->ExecuteCommandList(list.Get(), TRUE);
  stability::Execute(immediate.Get(), list.Get(), TRUE);
  stability::Present(immediate.Get());
  immediate->ClearRenderTargetView(input_target.Get(), second.data());
  immediate->ExecuteCommandList(list.Get(), TRUE);
  stability::Execute(immediate.Get(), list.Get(), TRUE);
  stability::Mark("different source on replay");
  stability::Present(immediate.Get());
  immediate->Flush();
  const uint64_t deadline = GetTickCount64() + 10000u;
  while (stability::Status().value("active", false) && GetTickCount64() < deadline) {
    stability::Present(immediate.Get());
    SwitchToThread();
  }
  const auto status = stability::Status();
  require(status.value("status", std::string()) == "Saved GPU-complete stability capture", "fixture capture did not complete");
  const auto directory = std::filesystem::path(status.at("path").get<std::string>());
  Json manifest;
  std::ifstream(directory / "manifest.json") >> manifest;
  require(manifest.at("upgrade_registry_available").get<bool>(), "fixture registry reader unavailable");
  const auto& clone_binding = manifest.at("recordings").at(0).at("events").at(0).at("bindings").at(0);
  require(clone_binding.at("upgrade").at("original_resource") == reinterpret_cast<uintptr_t>(input.Get())
              && clone_binding.at("upgrade").at("allocation").at("clone_resource") == reinterpret_cast<uintptr_t>(destination.Get())
              && clone_binding.at("upgrade").at("allocation").at("clone_enabled").get<bool>(),
          "fixture clone lineage lost");
  size_t outputs = 0u;
  size_t ranges = 0u;
  for (const auto& readback : manifest.at("readbacks")) {
    if (readback.at("role") == "cs_b0") {
      require(readback.at("first_constant") == 16u && readback.at("constant_count") == 16u, "fixture bound range lost");
      ++ranges;
    }
    if (readback.at("role") != "cs_u0_after") continue;
    std::array<float, 16u * 8u * 4u> pixels = {};
    std::ifstream file(directory / readback.at("file").get<std::string>(), std::ios::binary);
    file.read(reinterpret_cast<char*>(pixels.data()), sizeof(pixels));
    require(file.good(), "fixture frozen output truncated");
    const auto expected = (readback.at("frame") == 0u ? first : second);
    for (size_t pixel = 0u; pixel < 128u; ++pixel) {
      require(pixels[pixel * 4u] == expected[0] + 0.125f && pixels[(pixel * 4u) + 1u] == expected[1]
                  && pixels[(pixel * 4u) + 2u] == expected[2] && pixels[(pixel * 4u) + 3u] == expected[3],
              "fixture replay overwrote frozen pixels");
    }
    ++outputs;
  }
  require(outputs == 2u && ranges == 2u, "fixture lacks two independent execution/range snapshots");
  stability::Cancel();
  {
    const stability::WorkScope idle(immediate.Get(), "Dispatch", {2, 1, 1}, true);
    require(idle.session == nullptr && !stability::active.load(), "fixture idle observation must not create a session");
  }
  require(stability::Request({{"pixels", true}, {"frames", 1u}, {"budget_mib", 16u}}, output), "fixture budget request failed");
  stability::Present(immediate.Get());
  std::shared_ptr<stability::Session> limited;
  {
    const std::shared_lock lock(mgsv_probe::stability::state.mutex);
    limited = stability::state.session;
  }
  {
    const std::unique_lock lock(limited->mutex);
    limited->budget = 1u;
  }
  immediate->ExecuteCommandList(list.Get(), TRUE);
  stability::Execute(immediate.Get(), list.Get(), TRUE);
  immediate->CSSetShader(shader.Get(), nullptr, 0u);
  immediate->CSSetConstantBuffers(0u, 1u, buffer.GetAddressOf());
  immediate->CSSetShaderResources(0u, 1u, input_view.GetAddressOf());
  immediate->CSSetUnorderedAccessViews(0u, 1u, output_view.GetAddressOf(), nullptr);
  {
    const stability::WorkScope capture(immediate.Get(), "Dispatch", {2, 1, 1}, true);
    immediate->Dispatch(2u, 1u, 1u);
  }
  {
    const std::shared_lock lock(limited->mutex);
    require(limited->bytes == 0u && !limited->omitted.empty(), "fixture budget must reject snapshots explicitly");
    require(!limited->timeline[0].at("contents_observed").get<bool>(), "fixture must identify unknown cached work");
    require(limited->events > 0u, "fixture budget must retain metadata");
  }
  constexpr std::string_view pixel_source = "float4 main():SV_Target0{return 1;}";
  ComPtr<ID3DBlob> pixel_code;
  ComPtr<ID3D11PixelShader> pixel;
  require(SUCCEEDED(compile(pixel_source.data(), pixel_source.size(), nullptr, nullptr, nullptr, "main", "ps_5_0", 0u, 0u, &pixel_code, &errors))
              && SUCCEEDED(device->CreatePixelShader(pixel_code->GetBufferPointer(), pixel_code->GetBufferSize(), nullptr, &pixel)),
          "fixture pixel signature shader unavailable");
  stability::Identify(pixel.Get(), pixel_code->GetBufferPointer(), pixel_code->GetBufferSize(), 0x12345678u);
  immediate->PSSetShader(pixel.Get(), nullptr, 0u);
  immediate->OMSetRenderTargets(0u, nullptr, nullptr);
  {
    const stability::WorkScope capture(immediate.Get(), "FixtureNoRTV");
  }
  {
    const std::shared_lock lock(limited->mutex);
    const auto& event = limited->recordings.back()->events.back();
    require(event.at("output_merger").at("no_color_target").get<bool>() && event.at("output_merger").at("signature_missing_targets") == 1u,
            "fixture missed non-anchor no-RTV color-output candidate");
  }
  // Observe bindings only: deliberately do not execute a draw with missing targets.
  immediate->CSSetUnorderedAccessViews(0u, 1u, std::array<ID3D11UnorderedAccessView*, 1>{}.data(), nullptr);
  immediate->OMSetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, 1u, output_view.GetAddressOf(), nullptr);
  {
    const stability::WorkScope capture(immediate.Get(), "FixturePixelUAV");
  }
  {
    const std::shared_lock lock(limited->mutex);
    require(limited->recordings.back()->events.back().at("output_merger").at("pixel_uav_mask") == 1u,
            "fixture missed UAV-only graphics output");
  }
  immediate->OMSetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, 1u, std::array<ID3D11UnorderedAccessView*, 1>{}.data(), nullptr);
  const D3D11_TEXTURE2D_DESC depth_description = {.Width = 16u, .Height = 8u, .MipLevels = 1u, .ArraySize = 1u, .Format = DXGI_FORMAT_D32_FLOAT, .SampleDesc = {.Count = 1u}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_DEPTH_STENCIL};
  ComPtr<ID3D11Texture2D> depth_texture;
  ComPtr<ID3D11DepthStencilView> depth_view;
  require(SUCCEEDED(device->CreateTexture2D(&depth_description, nullptr, &depth_texture)) && SUCCEEDED(device->CreateDepthStencilView(depth_texture.Get(), nullptr, &depth_view)), "fixture depth-only output unavailable");
  immediate->OMSetRenderTargets(0u, nullptr, depth_view.Get());
  {
    const stability::WorkScope capture(immediate.Get(), "FixtureDepthOnly");
  }
  {
    const std::shared_lock lock(limited->mutex);
    require(limited->recordings.back()->events.back().at("output_merger").at("depth_bound").get<bool>(), "fixture lost depth-only target");
  }
  renodx::utils::resource::UpdateResourceInfo({reinterpret_cast<uintptr_t>(input.Get())}, [](renodx::utils::resource::ResourceInfo* info) {
    info->clone_enabled = false;
  });
  {
    const std::unique_lock lock(limited->mutex);
    require(!stability::UpgradeState(limited.get(), reinterpret_cast<uintptr_t>(input_view.Get()), true).at("allocation").at("clone_enabled").get<bool>(), "fixture clone state was stale-cached");
  }
  stability::Cancel();
  {
    namespace watch = mgsv_probe::present_watch;
    immediate->ClearState();
    const D3D11_TEXTURE2D_DESC watched_description = {.Width = 128u, .Height = 128u, .MipLevels = 1u, .ArraySize = 1u, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {.Count = 1u}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> watched;
    require(SUCCEEDED(device->CreateTexture2D(&watched_description, nullptr, &watched)), "fixture Present-watch texture unavailable");
    require(watch::Request({{"frames", 3u}, {"label", "isolated spatial and temporal patch test"}}, std::filesystem::path(output) / "present-watch"), "fixture Present watch request failed");
    std::vector<uint8_t> watched_pixels(128u * 128u * 4u);
    for (UINT frame = 0u; frame < 3u; ++frame) {
      for (UINT y = 0u; y < 128u; ++y) {
        for (UINT x = 0u; x < 128u; ++x) {
          const size_t offset = ((static_cast<size_t>(y) * 128u) + x) * 4u;
          watched_pixels[offset] = static_cast<uint8_t>(frame * 64u);
          watched_pixels[offset + 1u] = static_cast<uint8_t>(x);
          watched_pixels[offset + 2u] = static_cast<uint8_t>(y);
          watched_pixels[offset + 3u] = 255u;
        }
      }
      immediate->UpdateSubresource(watched.Get(), 0u, nullptr, watched_pixels.data(), 128u * 4u, 0u);
      watch::Present(immediate.Get(), watched.Get());
    }
    immediate->Flush();
    const uint64_t watch_deadline = GetTickCount64() + 10000u;
    while (watch::Status().value("active", false) && GetTickCount64() < watch_deadline) {
      watch::Present(immediate.Get(), watched.Get());
      SwitchToThread();
    }
    const auto watch_status = watch::Status();
    require(watch_status.value("status", std::string()) == "Saved GPU-complete Present patch watch", "fixture Present watch did not finish");
    const auto watch_directory = std::filesystem::path(watch_status.at("path").get<std::string>());
    Json patches;
    std::ifstream(watch_directory / "manifest.json") >> patches;
    require(patches.at("samples").size() == 3u && patches.at("dropped") == 0u, "fixture Present watch lost an interval");
    std::ifstream patch_file(watch_directory / "patches.bin", std::ios::binary);
    const std::vector<uint8_t> patch_bytes{std::istreambuf_iterator<char>(patch_file), {}};
    for (const auto& sample : patches.at("samples")) {
      for (size_t index = 0u; index < watch::PATCH_CENTERS.size(); ++index) {
        const size_t offset = sample.at("offset").get<size_t>() + (index * watch::PATCH_SIZE * watch::PATCH_SIZE * 4u);
        require(offset + 4u <= patch_bytes.size()
                    && patch_bytes[offset] == sample.at("frame").get<UINT>() * 64u
                    && patch_bytes[offset + 1u] == patches.at("boxes").at(index).at(0).get<UINT>()
                    && patch_bytes[offset + 2u] == patches.at("boxes").at(index).at(1).get<UINT>(),
                "fixture Present patch has wrong frame or spatial source");
      }
    }
    watch::Cancel();
    watch::Present(immediate.Get(), watched.Get());
    require(watch::Status().at("status") == "Idle", "fixture Present watch is not dormant after cancellation");
  }
  ComPtr<ID3D11InfoQueue> info;
  require(SUCCEEDED(device.As(&info)), "fixture debug queue unavailable");
  for (UINT64 index = 0u; index < info->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
    SIZE_T size = 0u;
    info->GetMessage(index, nullptr, &size);
    std::vector<uint8_t> message(size);
    auto* value = reinterpret_cast<D3D11_MESSAGE*>(message.data());
    info->GetMessage(index, value, &size);
    require(value->Severity > D3D11_MESSAGE_SEVERITY_WARNING, value->pDescription);
  }
  std::ofstream(directory / "fixture.json") << Json({{"passed", true}, {"warp", warp}, {"frozen_outputs", outputs}, {"ranged_constants", ranges}, {"checked_pixels", 256u}, {"debug_warnings", 0u}, {"budget_rejection", true}, {"idle_dormant", true}, {"unknown_cached_list", true}, {"clone_lineage", true}, {"clone_state_changes", true}, {"no_rtv_non_anchor", true}, {"pixel_uav_only", true}, {"depth_only", true}, {"present_watch_spatial_temporal_patches", true}}).dump(2);
  return true;
} catch (const std::exception& error) {
  if (output != nullptr) {
    std::filesystem::create_directories(output);
    std::ofstream(std::filesystem::path(output) / "fixture-error.txt") << error.what();
  }
  mgsv_probe::stability::Cancel();
  mgsv_probe::present_watch::Cancel();
  return false;
}

// The local ReShade fixture calls the same control path as the file controller.
// The JSON is copied; no ownership or C++ objects cross the addon boundary.
extern "C" __declspec(dllexport) bool ProcessProbeControl(const char* command) {
  const HookCall call;
  try {
    return command != nullptr && ProcessControl(Json::parse(command));
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::warning, error.what());
    return false;
  }
}

extern "C" __declspec(dllexport) bool RequestPixelCapture(uint32_t hash, bool smaller_display_only) {
  return ArmPixelCapture(hash, smaller_display_only);
}

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE /*reshade_module*/) {
  if (!reshade::register_addon(module)) return false;
  mgsv_probe::reflection_reload::api::shared.RegisterModule();
  mgsv::reconstruction::probe::shared.RegisterModule();
  mgsv_probe::lighting_controls::api::shared.RegisterModule();
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::destroy_swapchain>(mgsv_probe::ownership::OnDestroySwapchain);
  reshade::register_event<reshade::addon_event::destroy_device>(mgsv_probe::profiling::OnDestroyDevice);
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  reshade::register_event<reshade::addon_event::present>(mgsv_probe::profiling::OnPresent);
  reshade::register_event<reshade::addon_event::present>(mgsv_probe::screenshot::OnPresent);
  reshade::register_event<reshade::addon_event::reshade_present>(mgsv_probe::screenshot::OnReshadePresent);
  reshade::register_overlay(nullptr, DrawOverlay);
  mgsv_probe::shared_gbuffer::Use();
  return true;
}

// ReShade calls this before FreeLibrary, outside the DLL loader callback.
extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE /*reshade_module*/) {
  Stop();
  mgsv_probe::shared_gbuffer::Release();
  mgsv_probe::lighting_controls::api::shared.UnregisterModule();
  mgsv::reconstruction::probe::shared.UnregisterModule();
  mgsv_probe::reflection_reload::api::shared.UnregisterModule();
  reshade::unregister_overlay(nullptr, DrawOverlay);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
  reshade::unregister_event<reshade::addon_event::present>(mgsv_probe::profiling::OnPresent);
  reshade::unregister_event<reshade::addon_event::present>(mgsv_probe::screenshot::OnPresent);
  reshade::unregister_event<reshade::addon_event::reshade_present>(mgsv_probe::screenshot::OnReshadePresent);
  reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnResetCommandList);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::destroy_swapchain>(mgsv_probe::ownership::OnDestroySwapchain);
  reshade::unregister_event<reshade::addon_event::destroy_device>(mgsv_probe::profiling::OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::unregister_addon(module);
}
