// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_SHADER_HIGHLIGHT_HPP_
#define MGSV_LIGHTING_PROBE_SHADER_HIGHLIGHT_HPP_

#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "stability.hpp"

// Replaces selected pixel shaders with a solid diagnostic color across all
// declared SV_Target outputs so rare materials or twin hashes show up live.
namespace mgsv_probe::shader_highlight {

using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;

struct State {
  std::shared_mutex mutex;
  std::vector<uint32_t> hashes;
  std::array<float, 4> color = {4.f, 0.f, 4.f, 1.f};
  std::unordered_map<uint32_t, ComPtr<ID3D11PixelShader>> cache;
  std::string last_error;
};
static State state;
static std::atomic<bool> active = false;

inline bool Active() {
  return active.load(std::memory_order_acquire);
}

inline void Set(const std::vector<uint32_t>& hashes, std::array<float, 4> color) {
  const std::unique_lock lock(state.mutex);
  state.hashes = hashes;
  state.color = color;
  state.cache.clear();
  state.last_error.clear();
  active.store(!state.hashes.empty(), std::memory_order_release);
}

inline void Clear() {
  const std::unique_lock lock(state.mutex);
  state.hashes.clear();
  state.cache.clear();
  state.last_error.clear();
  active.store(false, std::memory_order_release);
}

inline ComPtr<ID3D11PixelShader> Select(ID3D11Device* device, ID3D11PixelShader* original, const GUID& pixel_tag_guid) {
  if (!active.load(std::memory_order_acquire) || device == nullptr || original == nullptr) return nullptr;

  uint32_t pixel_tag = 0u;
  UINT tag_bytes = sizeof(pixel_tag);
  if (FAILED(original->GetPrivateData(pixel_tag_guid, &tag_bytes, &pixel_tag)) || tag_bytes != sizeof(pixel_tag)) {
    pixel_tag = 0u;
  }

  stability::Identity identity;
  UINT id_bytes = sizeof(identity);
  const bool has_identity = SUCCEEDED(original->GetPrivateData(stability::IDENTITY, &id_bytes, &identity))
                            && id_bytes == sizeof(identity);
  const uint32_t raw_crc = (has_identity ? identity.crc : 0u);

  uint32_t mask = 1u;
  std::array<float, 4> color = {};
  {
    const std::shared_lock lock(state.mutex);
    const bool match_tag = (pixel_tag != 0u && std::ranges::find(state.hashes, pixel_tag) != state.hashes.end());
    const bool match_crc = (raw_crc != 0u && std::ranges::find(state.hashes, raw_crc) != state.hashes.end());
    if (!match_tag && !match_crc) return nullptr;
    mask = (has_identity && identity.color_target_mask != 0u ? identity.color_target_mask : 1u);
    if (const auto found = state.cache.find(mask); found != state.cache.end()) {
      return found->second;
    }
    color = state.color;
  }

  std::string source = "struct Out {\n";
  for (uint32_t slot = 0u; slot < 8u; ++slot) {
    if ((mask & (1u << slot)) != 0u) {
      char line[64] = {};
      std::snprintf(line, sizeof(line), "  float4 t%u : SV_Target%u;\n", slot, slot);
      source += line;
    }
  }
  source += "};\nOut main() {\n  Out o;\n";
  for (uint32_t slot = 0u; slot < 8u; ++slot) {
    if ((mask & (1u << slot)) != 0u) {
      char line[128] = {};
      std::snprintf(line, sizeof(line), "  o.t%u = float4(%.6f, %.6f, %.6f, %.6f);\n",
                    slot, color[0], color[1], color[2], color[3]);
      source += line;
    }
  }
  source += "  return o;\n}\n";

  const std::shared_ptr<void> compiler(LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
                                       [](void* module) {
                                         if (module != nullptr) {
                                           FreeLibrary(static_cast<HMODULE>(module));
                                         }
                                       });
  using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                     LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
  const auto compile = reinterpret_cast<CompileFn>(
      compiler != nullptr ? GetProcAddress(static_cast<HMODULE>(compiler.get()), "D3DCompile") : nullptr);
  if (compile == nullptr) {
    const std::unique_lock lock(state.mutex);
    state.last_error = "D3DCompile unavailable";
    return nullptr;
  }

  ComPtr<ID3DBlob> bytecode;
  ComPtr<ID3DBlob> errors;
  if (FAILED(compile(source.data(), source.size(), "highlight.hlsl", nullptr, nullptr,
                     "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &bytecode, &errors))) {
    const std::unique_lock lock(state.mutex);
    state.last_error = (errors != nullptr ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : "D3DCompile failed");
    return nullptr;
  }

  ComPtr<ID3D11PixelShader> shader;
  if (FAILED(device->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader))) {
    const std::unique_lock lock(state.mutex);
    state.last_error = "CreatePixelShader failed";
    return nullptr;
  }

  const std::unique_lock lock(state.mutex);
  state.cache[mask] = shader;
  return shader;
}

inline Json Status() {
  const std::shared_lock lock(state.mutex);
  Json hashes = Json::array();
  for (uint32_t hash : state.hashes) {
    char text[16] = {};
    std::snprintf(text, sizeof(text), "0x%08X", hash);
    hashes.push_back(text);
  }
  return {
      {"active", active.load(std::memory_order_relaxed)},
      {"hashes", std::move(hashes)},
      {"color", state.color},
      {"cached_variants", state.cache.size()},
      {"error", state.last_error},
  };
}

}  // namespace mgsv_probe::shader_highlight

#endif  // MGSV_LIGHTING_PROBE_SHADER_HIGHLIGHT_HPP_
