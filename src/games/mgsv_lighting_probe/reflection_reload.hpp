// Local probe support for the private DX12 reflection chain.
#ifndef MGSV_PROBE_REFLECTION_RELOAD_HPP_
#define MGSV_PROBE_REFLECTION_RELOAD_HPP_

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include <d3d11shader.h>
#include <d3d12shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <nlohmann/json.hpp>

#include "../../../external/DLSS/NVIDIAImageScaling/samples/third_party/DXC/inc/dxcapi.h"
#include "../../utils/hash.hpp"
#include "../mgsv/lighting/reflections/probe_api.hpp"
#include "stability.hpp"

namespace mgsv_probe::reflection_reload {
namespace api = mgsv::lighting::reflections::probe;
using Microsoft::WRL::ComPtr;

// Pass order, the D3D11 scene record first, matching lighting/reflections/runtime.hpp.
inline constexpr std::array PASS_NAMES = {"record_reflection_scene", "reflection_mips", "sssr_trace", "sssr_resolve", "sssr_brdf"};
static_assert(PASS_NAMES.size() == api::PASS_COUNT);
// Binding layout each pass is created with (runtime.hpp Pipelines::Create).
// A reload that needs more slots would need a new CPU binding layout.
inline constexpr std::array<UINT, api::PASS_COUNT> SRV_COUNTS = {4u, 2u, 10u, 6u, 0u};
inline constexpr std::array<UINT, api::PASS_COUNT> UAV_COUNTS = {2u, 2u, 4u, 2u, 1u};
// Highest constant-buffer register: the scene record reads the geometry at b0; the
// D3D12 passes add the camera history at b1 and the reflection constants at b3.
inline constexpr std::array<UINT, api::PASS_COUNT> LAST_CONSTANT_BUFFER = {0u, 3u, 3u, 3u, 0u};
inline constexpr std::array DENOISER_MODES = {"Default", "NoStabilization", "SpatialOnly", "TrackingPrepassOnly", "ShortHistory"};
static_assert(DENOISER_MODES.size() == static_cast<size_t>(api::DenoiserMode::COUNT));
inline constexpr UINT DXIL_FOURCC = 0x4C495844u;

// Reject changes that require a new CPU binding layout. The render thread
// cannot safely discover a changed group size or missing descriptor afterward.
template <typename Reflection>
void Validate(Reflection* reflection, size_t pass) {
  using Description = std::conditional_t<std::is_same_v<Reflection, ID3D11ShaderReflection>, D3D11_SHADER_DESC, D3D12_SHADER_DESC>;
  using Binding = std::conditional_t<std::is_same_v<Reflection, ID3D11ShaderReflection>, D3D11_SHADER_INPUT_BIND_DESC, D3D12_SHADER_INPUT_BIND_DESC>;
  using Buffer = std::conditional_t<std::is_same_v<Reflection, ID3D11ShaderReflection>, D3D11_SHADER_BUFFER_DESC, D3D12_SHADER_BUFFER_DESC>;
  Description description = {};
  UINT x = 0u;
  UINT y = 0u;
  UINT z = 0u;
  if (FAILED(reflection->GetDesc(&description)) || D3D11_SHVER_GET_TYPE(description.Version) != D3D11_SHVER_COMPUTE_SHADER
      || reflection->GetThreadGroupSize(&x, &y, &z) != 64u || x != 8u || y != 8u || z != 1u) {
    throw std::runtime_error("Reflection reload requires an 8 by 8 compute shader");
  }
  for (UINT index = 0u; index < description.BoundResources; ++index) {
    Binding binding = {};
    if (FAILED(reflection->GetResourceBindingDesc(index, &binding)) || binding.BindCount != 1u) throw std::runtime_error("Invalid reflection binding");
    if constexpr (std::is_same_v<Reflection, ID3D12ShaderReflection>) {
      if (binding.Space != 0u) throw std::runtime_error("Reflection bindings require register space zero");
    }
    switch (binding.Type) {
      case D3D_SIT_CBUFFER: {
        Buffer buffer = {};
        if (pass == 4u || binding.BindPoint > LAST_CONSTANT_BUFFER[pass]
            || FAILED(reflection->GetConstantBufferByName(binding.Name)->GetDesc(&buffer))
            || (binding.BindPoint == 3u && buffer.Size != api::CONSTANT_BYTES)) throw std::runtime_error("Reflection constant layout changed");
        break;
      }
      case D3D_SIT_TEXTURE:
        if (binding.BindPoint + binding.BindCount > SRV_COUNTS[pass]
            || binding.Dimension != D3D_SRV_DIMENSION_TEXTURE2D) throw std::runtime_error("Reflection input layout changed");
        break;
      case D3D_SIT_UAV_RWTYPED:
        if (binding.BindPoint >= UAV_COUNTS[pass] || binding.Dimension != D3D_SRV_DIMENSION_TEXTURE2D) throw std::runtime_error("Reflection output layout changed");
        break;
      case D3D_SIT_SAMPLER:
        if (pass == 0u || binding.BindPoint > 1u) throw std::runtime_error("Reflection sampler layout changed");
        break;
      default:
        throw std::runtime_error("Unsupported reflection resource binding");
    }
  }
}

inline nlohmann::json Status() {
  if (api::shared.data == nullptr) return {{"available", false}};
  const std::shared_lock lock(api::shared.data->mutex);
  if (api::shared.data->read == nullptr) return {{"available", false}};
  api::Status status;
  api::shared.data->read(&status);
  auto cameras = nlohmann::json::array();
  for (uint32_t index = 0u; index < status.camera_count; ++index) {
    const auto& camera = status.cameras[index];
    cameras.push_back({{"scene", camera.scene}, {"owner_generation", camera.owner_generation}, {"reservation", camera.reservation}, {"publication", camera.publication}, {"sample", camera.sample}, {"size", camera.size}, {"jitter", camera.jitter}, {"source_projection", camera.source_projection}, {"source_view", camera.source_view}, {"source_previous_projection", camera.source_previous_projection}, {"source_previous_view", camera.source_previous_view}, {"native_previous_projection", camera.native_previous_projection}, {"native_previous_view", camera.native_previous_view}, {"native_history_available", camera.native_history_available}, {"nrd_projection", camera.nrd_projection}, {"nrd_view", camera.nrd_view}, {"nrd_previous_projection", camera.nrd_previous_projection}, {"nrd_previous_view", camera.nrd_previous_view}, {"current_to_previous_clip", camera.current_to_previous_clip}, {"sdk_constants", camera.sdk_constants}, {"sdk_constant_bytes", camera.sdk_constant_bytes}});
  }
  return {{"available", true}, {"revision", status.revision}, {"active_revision", status.active_revision}, {"submitted_revision", status.submitted_revision}, {"pending", status.pending}, {"live", status.live}, {"nrd_submissions", status.nrd_submissions}, {"nrd_restarts", status.nrd_restarts}, {"denoiser_mode", DENOISER_MODES.at(static_cast<size_t>(status.denoiser_mode))}, {"denoiser_revision", status.denoiser_revision}, {"denoiser_submitted_revision", status.denoiser_submitted_revision}, {"camera_revision", status.camera_revision}, {"camera_requested", status.camera_requested}, {"cameras", std::move(cameras)}, {"error", status.error.data()}, {"note", "Submission counters mean queued GPU work, not completed image checks"}};
}

inline void Process(const nlohmann::json& command) {
  if (command.at("action") == "capture-reflection-camera") {
    if (api::shared.data == nullptr) throw std::runtime_error("DX12 reflection provider is unavailable");
    const std::shared_lock lock(api::shared.data->mutex);
    api::Status status;
    if (api::shared.data->capture_camera == nullptr
        || !api::shared.data->capture_camera(command.at("frames").get<uint32_t>(), &status)) {
      throw std::runtime_error("Reflection camera request rejected; finish the current capture first");
    }
    return;
  }
  if (command.at("action") == "configure-reflection-denoiser") {
    const auto mode = command.at("mode").get<std::string>();
    const auto selected = std::ranges::find(DENOISER_MODES, mode);
    if (selected == DENOISER_MODES.end()) throw std::runtime_error("Unknown reflection denoiser mode");
    if (api::shared.data == nullptr) throw std::runtime_error("DX12 reflection provider is unavailable");
    const std::shared_lock lock(api::shared.data->mutex);
    api::Status status;
    if (api::shared.data->configure_denoiser == nullptr
        || !api::shared.data->configure_denoiser(static_cast<api::DenoiserMode>(selected - DENOISER_MODES.begin()), &status)) {
      throw std::runtime_error("Reflection denoiser configuration rejected");
    }
    return;
  }
  api::Request request = {.expected_revision = command.at("expected_revision").get<uint64_t>(),
                          .restore = command.at("action") == "restore-dx12-reflections"};
  std::array<std::vector<uint8_t>, api::PASS_COUNT> bytes;
  if (!request.restore) {
    const auto path = command.at("bundle").get<std::filesystem::path>();
    nlohmann::json bundle;
    std::ifstream manifest(path);
    manifest >> bundle;
    if (!manifest || bundle.at("generation").get<uint64_t>() != request.expected_revision + 1u
        || bundle.at("shaders").size() != api::PASS_COUNT) throw std::runtime_error("Invalid DX12 reflection shader set");
    // DXC is a development dependency only. Load the repository compiler, and
    // release its reflection objects before unloading it at the end of this scope.
    const auto compiler_path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "bin/dxcompiler.dll";
    const std::shared_ptr<void> compiler(LoadLibraryExW(compiler_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH), [](void* value) {
      if (value != nullptr) FreeLibrary(static_cast<HMODULE>(value));
    });
    const auto create = reinterpret_cast<DxcCreateInstanceProc>(compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "DxcCreateInstance") : nullptr);
    if (create == nullptr) throw std::runtime_error("Cannot load the repository DXC compiler");
    ComPtr<IDxcUtils> utils;
    if (FAILED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils)))) throw std::runtime_error("Cannot create DXC reflection utilities");
    const std::shared_ptr<void> compiler11(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), [](void* value) {
      if (value != nullptr) FreeLibrary(static_cast<HMODULE>(value));
    });
    using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
    const auto reflect11 = reinterpret_cast<Reflect>(compiler11 != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler11.get()), "D3DReflect") : nullptr);
    if (reflect11 == nullptr) throw std::runtime_error("D3DReflect is unavailable");
    for (size_t index = 0u; index < api::PASS_COUNT; ++index) {
      const auto& entry = bundle.at("shaders").at(index);
      const std::string filename = std::string(PASS_NAMES[index]) + ".cso";
      if (entry.at("file") != filename) throw std::runtime_error("Reflection passes are missing or out of order");
      const auto file = path.parent_path() / filename;
      const auto size = std::filesystem::file_size(file);
      if (size < 32u || size > 16u * 1024u * 1024u || entry.at("bytes").get<uint64_t>() != size) throw std::runtime_error("Invalid reflection bytecode size");
      std::ifstream input(file, std::ios::binary);
      bytes[index].assign(std::istreambuf_iterator<char>(input), {});
      if (bytes[index].size() != size || renodx::utils::hash::ComputeCRC32(bytes[index].data(), bytes[index].size()) != entry.at("crc32").get<uint32_t>()) throw std::runtime_error("Reflection bytecode does not match its manifest");
      if (index == 0u) {
        ComPtr<ID3D11ShaderReflection> reflection;
        if (FAILED(reflect11(bytes[index].data(), bytes[index].size(), IID_PPV_ARGS(&reflection)))) throw std::runtime_error("Cannot inspect reflection preparation bytecode");
        Validate(reflection.Get(), index);
      } else {
        ComPtr<IDxcBlobEncoding> blob;
        ComPtr<IDxcContainerReflection> container;
        ComPtr<ID3D12ShaderReflection> reflection;
        UINT part = 0u;
        if (FAILED(utils->CreateBlob(bytes[index].data(), static_cast<UINT>(bytes[index].size()), DXC_CP_ACP, &blob))
            || FAILED(create(CLSID_DxcContainerReflection, IID_PPV_ARGS(&container)))
            || FAILED(container->Load(blob.Get())) || FAILED(container->FindFirstPartKind(DXIL_FOURCC, &part))
            || FAILED(container->GetPartReflection(part, IID_PPV_ARGS(&reflection)))) throw std::runtime_error("Cannot inspect DX12 reflection bytecode");
        Validate(reflection.Get(), index);
      }
      request.shaders[index] = {.data = bytes[index].data(), .size = bytes[index].size()};
    }
    // Register the exact preparation bytes before the renderer can create its
    // shader. Captures keep the same selector after edits instead of silently
    // losing the stage because its CRC no longer matches the embedded shader.
    const std::unique_lock lock(stability::state.mutex);
    if (std::ranges::none_of(stability::state.references, [&](const auto& reference) { return reference.bytes == bytes[0]; })) {
      stability::state.references.push_back({.name = PASS_NAMES[0], .bytes = bytes[0], .fingerprint = stability::Fingerprint(bytes[0].data(), bytes[0].size()), .aliases = {"reflection_reload_" + std::to_string(request.expected_revision + 1u)}});
    }
  }
  if (api::shared.data == nullptr) throw std::runtime_error("DX12 reflection provider is unavailable");
  const std::shared_lock lock(api::shared.data->mutex);
  api::Status status;
  if (api::shared.data->request == nullptr || !api::shared.data->request(&request, &status)) throw std::runtime_error("Reflection reload rejected; check revision and pending status");
}
}  // namespace mgsv_probe::reflection_reload
#endif
