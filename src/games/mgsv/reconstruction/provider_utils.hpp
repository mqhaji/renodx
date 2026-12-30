/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_PROVIDER_UTILS_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_PROVIDER_UTILS_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <system_error>

#include <include/reshade.hpp>

// Shared adapter-vendor detection and sidecar DLL discovery for reconstruction
// and frame generation providers (FSR, DLSS, XeSS).
namespace mgsv::reconstruction::providers {

enum class GpuVendor : uint32_t {
  UNKNOWN = 0u,
  AMD = 0x1002u,
  NVIDIA = 0x10DEu,
  INTEL = 0x8086u,
};

inline std::atomic<GpuVendor> detected_vendor = GpuVendor::UNKNOWN;

inline GpuVendor GetVendor() {
  return detected_vendor.load(std::memory_order_acquire);
}

inline GpuVendor DetectVendor(reshade::api::device* device) {
  const GpuVendor existing = GetVendor();
  if (existing != GpuVendor::UNKNOWN || device == nullptr) return existing;
  uint32_t vendor_id = 0u;
  if (!device->get_property(reshade::api::device_properties::vendor_id, &vendor_id)) return GpuVendor::UNKNOWN;
  GpuVendor vendor = GpuVendor::UNKNOWN;
  switch (vendor_id) {
    case static_cast<uint32_t>(GpuVendor::AMD):    vendor = GpuVendor::AMD; break;
    case static_cast<uint32_t>(GpuVendor::NVIDIA): vendor = GpuVendor::NVIDIA; break;
    case static_cast<uint32_t>(GpuVendor::INTEL):  vendor = GpuVendor::INTEL; break;
    default:                                       return GpuVendor::UNKNOWN;
  }
  detected_vendor.store(vendor, std::memory_order_release);
  return vendor;
}

inline const std::filesystem::path& GetDllDirectory() {
  static const std::filesystem::path DIRECTORY = [] {
    std::array<wchar_t, 32768> executable = {};
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0u || length == executable.size()) return std::filesystem::path{};
    return std::filesystem::path(executable.data()).parent_path();
  }();
  return DIRECTORY;
}

inline bool HasRequiredDlls(std::initializer_list<const wchar_t*> files) {
  const auto& directory = GetDllDirectory();
  if (directory.empty()) return false;
  return std::ranges::all_of(files, [&directory](const wchar_t* file) {
    std::error_code error;
    return std::filesystem::is_regular_file(directory / file, error);
  });
}

}  // namespace mgsv::reconstruction::providers

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_PROVIDER_UTILS_HPP_
