// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_PROJECTION_CAPTURE_HPP_
#define MGSV_LIGHTING_PROBE_PROJECTION_CAPTURE_HPP_

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

#include "native_ownership.hpp"

namespace mgsv_probe::projection_capture {
namespace native = native_ownership;
using ShDraw = void(__fastcall*)(void*, const void*);
using ShVolume = uint64_t(__fastcall*)(void*, uint32_t, float*, void*, const float*, float*, float*);
using TerrainDraw = void(__fastcall*)(const void*, void*);
using SkyDraw = void(__fastcall*)(void*, void*, const void*, void*, uint8_t);
static ShDraw sh_draw = nullptr;
static ShVolume sh_volume = nullptr;
static TerrainDraw terrain_draw = nullptr;
static SkyDraw sky_draw = nullptr;
static thread_local const uint8_t* sh_packet = nullptr;
static std::vector<renodx::utils::detour::Function> hooks;
static std::shared_mutex hook_mutex;
static std::string status = "Projection capture hooks unavailable";
static bool installed = false;

inline void Record(const std::shared_ptr<native::Session>& session, native::ProjectionRecord record) {
  native::Observe(session, [&] {
    const auto scope = native::GetScope();
    record.owner = scope.owner;
    record.node = scope.node;
    record.thread = GetCurrentThreadId();
    const std::unique_lock lock(session->mutex);
    if (session->closed) return;
    if (session->projections.size() >= 8192u) {
      ++session->dropped_events;
      return;
    }
    record.sequence = ++session->next_id;
    session->projections.push_back(record);
  });
}

inline void __fastcall ShDrawHook(void* renderer, const void* packet) {
  // CommandBuffer construction inside this call establishes the worker owner.
  // Keep the synchronous packet available until the volume helper runs there.
  struct PacketScope {
    const uint8_t* previous = sh_packet;
    ~PacketScope() { sh_packet = previous; }
  };
  const PacketScope scope;
  sh_packet = static_cast<const uint8_t*>(packet);
  sh_draw(renderer, packet);
}

inline uint64_t __fastcall ShVolumeHook(void* renderer, uint32_t shape, float* vertices,
                                        void* volume, const float* vp, float* near_depth, float* far_depth) {
  const auto success = sh_volume(renderer, shape, vertices, volume, vp, near_depth, far_depth);
  const auto session = native::current.load(std::memory_order_relaxed);
  if (session != nullptr && success != 0u && sh_packet != nullptr && shape < 4u) {
    constexpr std::array counts = {8u, 6u, 18u, 8u};
    native::ProjectionRecord record{.stage = "sh_volume", .packet = reinterpret_cast<uintptr_t>(sh_packet), .shape = shape, .count = counts[shape]};
    std::memcpy(record.view.data(), sh_packet, sizeof(record.view));
    std::memcpy(record.projection.data(), sh_packet + 0x40u, sizeof(record.projection));
    std::memcpy(record.derived_projection.data(), vp, sizeof(record.derived_projection));
    std::memcpy(record.vertices.data(), vertices, record.count * 4u * sizeof(float));
    record.depth_bounds = {*near_depth, *far_depth};
    Record(session, record);
  }
  return success;
}

inline void __fastcall TerrainDrawHook(const void* work, void* command) {
  const auto session = native::current.load(std::memory_order_relaxed);
  if (session != nullptr && work != nullptr && command != nullptr) {
    const auto* packet = *static_cast<const uint8_t* const*>(work);
    native::ProjectionRecord record{.stage = "terrain_decal", .packet = reinterpret_cast<uintptr_t>(packet)};
    std::memcpy(record.projection.data(), packet + 0x40u, sizeof(record.projection));
    std::memcpy(record.view.data(), packet + 0x80u, sizeof(record.view));
    // SetWorldMatrix uploads the command's P/V to the raster constants.
    // Compare those copies with the packet used for inverse-plane evaluation.
    const auto* raster = static_cast<const uint8_t*>(command);
    std::memcpy(record.derived_projection.data(), raster + 0x150u, sizeof(record.derived_projection));
    std::memcpy(record.derived_view.data(), raster + 0x190u, sizeof(record.derived_view));
    Record(session, record);
  }
  terrain_draw(work, command);
}

inline void __fastcall SkyDrawHook(void* renderer, void* atmosphere, const void* parameters, void* viewport, uint8_t flag) {
  const auto session = native::current.load(std::memory_order_relaxed);
  if (session != nullptr && parameters != nullptr && viewport != nullptr) {
    native::ProjectionRecord record{.stage = "sky_rays", .packet = reinterpret_cast<uintptr_t>(parameters)};
    const auto* source = static_cast<const uint8_t*>(viewport);
    const auto* values = static_cast<const uint8_t*>(parameters);
    std::memcpy(record.projection.data(), source + 0x280u, sizeof(record.projection));
    std::memcpy(record.view.data(), source + 0x2C0u, sizeof(record.view));
    std::memcpy(record.derived_projection.data(), values + 0x40u, sizeof(record.derived_projection));
    std::memcpy(record.derived_view.data(), values + 0x80u, sizeof(record.derived_view));
    Record(session, record);
  }
  sky_draw(renderer, atmosphere, parameters, viewport, flag);
}

inline bool Install() {
  const std::unique_lock lock(hook_mutex);
  if (installed) return true;
  const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (pe->FileHeader.TimeDateStamp != mgsv::engine::IMAGE_TIMESTAMP
      || pe->OptionalHeader.SizeOfImage != mgsv::engine::IMAGE_SIZE) return false;
  // These consumers are separate from the addon's producer hooks, so neither
  // addon depends on the other's detour order or trampoline bytes.
  struct Entry {
    size_t rva;
    std::string_view bytes;
    renodx::utils::detour::Function function;
  };
  const std::array entries = {
      Entry{.rva = 0x280060u, .bytes = "488bc45556574154415541564157488d", .function = {&sh_draw, ShDrawHook}},
      Entry{.rva = 0x27F450u, .bytes = "488bc448895808488970104889781841", .function = {&sh_volume, ShVolumeHook}},
      Entry{.rva = 0x292D70u, .bytes = "488bc448895818555657415441554156", .function = {&terrain_draw, TerrainDrawHook}},
      Entry{.rva = 0x306D10u, .bytes = "488bc4555657415641574881eca00000", .function = {&sky_draw, SkyDrawHook}},
  };
  for (const auto& entry : entries) {
    if (entry.bytes.empty()) return false;
    for (size_t index = 0u; index < entry.bytes.size() / 2u; ++index) {
      const auto digit = [](char c) { return static_cast<uint8_t>(c <= '9' ? c - '0' : c - 'a' + 10); };
      if (base[entry.rva + index] != ((digit(entry.bytes[index * 2u]) << 4u) | digit(entry.bytes[(index * 2u) + 1u]))) return false;
    }
  }
  HMODULE pinned = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&Install), &pinned)
      == FALSE) return false;
  try {
    for (const auto& entry : entries) {
      *entry.function.original = const_cast<uint8_t*>(base + entry.rva);
      hooks.push_back(entry.function);
    }
    renodx::utils::detour::Install(hooks);
    installed = true;
    status = "Projection capture hooks ready";
    return true;
  } catch (const std::exception& error) {
    hooks.clear();
    status = error.what();
    return false;
  }
}
}  // namespace mgsv_probe::projection_capture
#endif
