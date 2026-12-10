// SPDX-License-Identifier: MIT
// Local diagnostic code. Never stage this directory or its output.
#ifndef MGSV_LIGHTING_PROBE_COMMAND_LISTS_HPP_
#define MGSV_LIGHTING_PROBE_COMMAND_LISTS_HPP_

#include <combaseapi.h>
#include <d3d11.h>

#include <atomic>
#include <cstdint>
#include <limits>

#pragma comment(lib, "ole32.lib")

namespace mgsv_probe::command_lists {

inline const GUID& Key() {
  // A cached native list may survive addon unload/reload. A fresh namespace
  // keeps its old counter from matching records in the next module instance.
  static const GUID KEY = [] {
    GUID value = {};
    if (FAILED(CoCreateGuid(&value))) return GUID{};
    return value;
  }();
  return KEY;
}

// Never reset at capture boundaries: cached lists can outlive several sessions.
inline std::atomic<uint64_t> next_id = 1u;

inline uint64_t Read(ID3D11CommandList* list) {
  if (list == nullptr || Key() == GUID{}) return 0u;
  uint64_t identity = 0u;
  UINT bytes = 0u;
  if (FAILED(list->GetPrivateData(Key(), &bytes, nullptr)) || bytes != sizeof(identity)) return 0u;
  if (FAILED(list->GetPrivateData(Key(), &bytes, &identity)) || bytes != sizeof(identity)) return 0u;
  return identity;
}

// Call only at a successful finish while the native result is known to be live.
// SetPrivateData copies the number; unlike a ComPtr, it does not retain the
// unwrapped list after ReShade releases the application's proxy.
inline uint64_t Assign(ID3D11CommandList* list) {
  if (list == nullptr || Key() == GUID{}) return 0u;
  if (const auto identity = Read(list); identity != 0u) return identity;
  auto identity = next_id.load(std::memory_order_relaxed);
  do {
    if (identity == std::numeric_limits<uint64_t>::max()) return 0u;
  } while (!next_id.compare_exchange_weak(identity, identity + 1u, std::memory_order_relaxed));
  if (FAILED(list->SetPrivateData(Key(), sizeof(identity), &identity))) return 0u;
  return identity;
}

}  // namespace mgsv_probe::command_lists

#endif  // MGSV_LIGHTING_PROBE_COMMAND_LISTS_HPP_