// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_RENDER_TARGETS_HPP_
#define MGSV_LIGHTING_PROBE_RENDER_TARGETS_HPP_

#include <d3d11.h>
#include <excpt.h>
#include <libloaderapi.h>
#include <winnt.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../mgsv/engine/views.hpp"

// Reads the engine's render target table, ResourceManagerBase<RenderTargetResource>.
// Every engine target has an entry: its StringId name, the RenderTargetParameter
// it was created from, and a RenderTargetDx11 that owns the D3D texture. The
// texture pointer joins the entry to the draw inventory's resources. Names
// stay hashes here: the analysis names them by StrCode64, which verifies
// itself, whereas matched global names in the decomp database can be wrong.
namespace mgsv_probe::render_targets {

namespace views = mgsv::engine::views;

// ResourceManagerBase<RenderTargetResource>::m_instance (0x142B73428).
inline constexpr uintptr_t MANAGER_RVA = 0x2B73428u;
// Manager: +0x08 entries (0x70 bytes each), +0x10 capacity, +0x14 entries in
// use, +0x20 12-byte info items whose +0x08 byte is the entry state (3 = live,
// 0 = free; the live count matched +0x14 in a running game).
// Entry: +0x08 name, +0x20 RenderTargetDx11, +0x28 RenderTargetParameter.
// RenderTargetDx11 +0x40 is the gn texture; gn texture +0x10 the ID3D11Resource.
// RenderTargetDx11 +0x30 is the gn render target or depth view and +0x50 the
// gn shader view. A gn view is a handle followed by its D3D view at +0x08
// (the texture's resource is at +0x10); bound view pointers matched in a capture.
inline constexpr size_t ENTRY_BYTES = 0x70u;
inline constexpr size_t MAX_ENTRIES = 1024u;
struct Entry {
  uint32_t index = 0u;
  uint8_t state = 0u;
  uint64_t name = 0u;
  std::array<uint32_t, 16> parameter = {};
  ID3D11Resource* texture = nullptr;
  uintptr_t target_view = 0u;
  uintptr_t shader_view = 0u;
};

struct Table {
  std::array<Entry, MAX_ENTRIES> entries = {};
  size_t count = 0u;
  uint32_t capacity = 0u;
};

// Copies raw engine memory under SEH: the table can change during a resize,
// and a fault must end the read rather than the game. No C++ unwinding here.
inline bool ReadRaw(uintptr_t base, Table* table) {
  __try {
    const auto manager = *reinterpret_cast<const uintptr_t*>(base + MANAGER_RVA);  // NOLINT(performance-no-int-to-ptr)
    if (manager == 0u) return false;
    const auto entries = *reinterpret_cast<const uintptr_t*>(manager + 0x08u);  // NOLINT(performance-no-int-to-ptr)
    const auto info = *reinterpret_cast<const uintptr_t*>(manager + 0x20u);  // NOLINT(performance-no-int-to-ptr)
    table->capacity = *reinterpret_cast<const uint32_t*>(manager + 0x10u);  // NOLINT(performance-no-int-to-ptr)
    for (uint32_t index = 0u; index < table->capacity && table->count < MAX_ENTRIES; ++index) {
      const auto state = *reinterpret_cast<const uint8_t*>(info + (index * 12u) + 8u);  // NOLINT(performance-no-int-to-ptr)
      if (state == 0u) continue;
      const uintptr_t entry = entries + (index * ENTRY_BYTES);
      auto& out = table->entries[table->count++];
      out.index = index;
      out.state = state;
      out.name = *reinterpret_cast<const uint64_t*>(entry + 0x08u);  // NOLINT(performance-no-int-to-ptr)
      std::memcpy(out.parameter.data(), reinterpret_cast<const void*>(entry + 0x28u), sizeof(out.parameter));  // NOLINT(performance-no-int-to-ptr)
      const auto target = *reinterpret_cast<const uintptr_t*>(entry + 0x20u);  // NOLINT(performance-no-int-to-ptr)
      const auto texture = target != 0u ? *reinterpret_cast<const uintptr_t*>(target + 0x40u) : 0u;  // NOLINT(performance-no-int-to-ptr)
      out.texture = texture != 0u ? *reinterpret_cast<ID3D11Resource* const*>(texture + 0x10u) : nullptr;  // NOLINT(performance-no-int-to-ptr)
      if (target != 0u) {
        const auto target_view = *reinterpret_cast<const uintptr_t*>(target + 0x30u);  // NOLINT(performance-no-int-to-ptr)
        const auto shader_view = *reinterpret_cast<const uintptr_t*>(target + 0x50u);  // NOLINT(performance-no-int-to-ptr)
        out.target_view = target_view != 0u ? *reinterpret_cast<const uintptr_t*>(target_view + 0x08u) : 0u;  // NOLINT(performance-no-int-to-ptr)
        out.shader_view = shader_view != 0u ? *reinterpret_cast<const uintptr_t*>(shader_view + 0x08u) : 0u;  // NOLINT(performance-no-int-to-ptr)
      }
    }
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// Returns false when the executable is not the verified build or the read faulted.
inline bool Read(Table* table) {
  const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  if (base == nullptr) return false;
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  if (pe->FileHeader.TimeDateStamp != mgsv::engine::IMAGE_TIMESTAMP || pe->OptionalHeader.SizeOfImage != mgsv::engine::IMAGE_SIZE) return false;
  return ReadRaw(reinterpret_cast<uintptr_t>(base), table);
}

}  // namespace mgsv_probe::render_targets
#endif
