// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_LIVE_SHADERS_HPP_
#define RENODX_GAMES_MGSV_RENDERING_LIVE_SHADERS_HPP_

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

// Development: shaders the local probe replaced in the running game, by the
// name they are embedded under (gtvbgi for __gtvbgi). The passes that ask for
// their shaders here (Bytes) recreate them when the revision changes, so a
// shader edit is tried without restarting the game. Nothing is replaced unless
// the probe sends it.
namespace mgsv::rendering::live_shaders {

struct State {
  std::shared_mutex mutex;
  std::unordered_map<std::string, std::vector<uint8_t>> shaders;
  uint32_t revision = 0u;
};

static State state;

// The bytes to create name's pipeline from: the probe's replacement if it
// sent one, else the embedded shader.
inline std::vector<uint8_t> Bytes(const std::string& name, std::span<const uint8_t> embedded) {
  const std::shared_lock lock(state.mutex);
  if (const auto replaced = state.shaders.find(name); replaced != state.shaders.end()) return replaced->second;
  return {embedded.begin(), embedded.end()};
}

inline uint32_t Revision() {
  const std::shared_lock lock(state.mutex);
  return state.revision;
}

// A Direct3D 11 compute shader and the revision it was last created for.
struct ComputeShader {
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
  uint32_t revision = UINT32_MAX;
};

// Creates the shader the first time and at each new revision. A replacement
// that fails keeps the shader it would have replaced.
inline void Update(ID3D11Device* device, const char* name, std::span<const uint8_t> embedded, ComputeShader* target) {
  const uint32_t revision = Revision();
  if (target->revision == revision) return;
  target->revision = revision;
  const auto code = Bytes(name, embedded);
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> created;
  if (SUCCEEDED(device->CreateComputeShader(code.data(), code.size(), nullptr, &created))) {
    target->shader = std::move(created);
  } else {
    reshade::log::message(reshade::log::level::error, std::format("MgsvEngine: could not create the compute shader {}.", name).c_str());
  }
}

// Copies the bytes before returning. A shader whose bytes did not change
// leaves the revision alone.
inline void Replace(const char* name, const uint8_t* data, size_t size) {
  const std::unique_lock lock(state.mutex);
  auto& stored = state.shaders[name];
  if (stored.size() == size && std::equal(stored.begin(), stored.end(), data)) return;
  stored.assign(data, data + size);
  ++state.revision;
}

}  // namespace mgsv::rendering::live_shaders

#endif  // RENODX_GAMES_MGSV_RENDERING_LIVE_SHADERS_HPP_
