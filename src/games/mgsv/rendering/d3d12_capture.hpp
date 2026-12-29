// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_D3D12_CAPTURE_HPP_
#define RENODX_GAMES_MGSV_RENDERING_D3D12_CAPTURE_HPP_

// Opt-in one-shot readback of named D3D12 intermediate textures and buffers.
// Ordinary rendering pays only a single relaxed/acquire atomic load.

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace mgsv::rendering::d3d12_capture {

inline constexpr size_t MAX_RESOURCES = 32u;
inline constexpr uint64_t MAX_BUDGET_BYTES = 512ULL * 1024ULL * 1024ULL;

struct Status {
  bool active = false;
  uint32_t captured = 0u;
  uint32_t pending_readbacks = 0u;
  std::array<char, 260> directory = {};
  std::array<char, 256> error = {};
};

namespace internal {

struct Entry {
  std::string name;
  std::string filename;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
  UINT row_bytes = 0u;
  UINT rows = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  D3D12_RESOURCE_DIMENSION dimension = D3D12_RESOURCE_DIMENSION_UNKNOWN;
  uint64_t byte_size = 0u;
  uint64_t completion = 0u;
  bool submitted = false;
  bool written = false;
};

struct State {
  std::shared_mutex mutex;
  std::vector<std::string> filters;
  std::filesystem::path directory;
  std::vector<Entry> entries;
  uint64_t allocated_bytes = 0u;
  bool accepting = false;
  std::string error;
};
static State state;
static std::atomic<bool> active = false;

}  // namespace internal

// Arms a one-shot capture of named D3D12 resources. `filter` is empty or "*"
// for all resources, or a comma-separated list of exact resource names.
inline void Request(const char* filter, const char* directory) {
  const std::unique_lock lock(internal::state.mutex);
  internal::state.filters.clear();
  if (filter != nullptr && filter[0] != '\0') {
    std::string_view remaining(filter);
    while (!remaining.empty()) {
      const size_t comma = remaining.find(',');
      std::string_view token = (comma == std::string_view::npos ? remaining : remaining.substr(0u, comma));
      while (!token.empty() && token.front() == ' ') {
        token.remove_prefix(1u);
      }
      while (!token.empty() && token.back() == ' ') {
        token.remove_suffix(1u);
      }
      if (!token.empty()) {
        internal::state.filters.emplace_back(token);
      }
      if (comma == std::string_view::npos) break;
      remaining.remove_prefix(comma + 1u);
    }
  }
  internal::state.directory = (directory != nullptr && directory[0] != '\0'
                                   ? std::filesystem::path(directory)
                                   : std::filesystem::path("mgsv-d3d12-capture"));
  internal::state.entries.clear();
  internal::state.allocated_bytes = 0u;
  internal::state.error.clear();
  internal::state.accepting = true;
  internal::active.store(true, std::memory_order_release);
}

// Records a copy of `resource` into a readback buffer when a matching capture
// is armed. Restores `resource` back to `current_state` before returning.
inline void Capture(ID3D12Device* device, ID3D12GraphicsCommandList* commands, const char* name,
                    ID3D12Resource* resource, D3D12_RESOURCE_STATES current_state) {
  if (!internal::active.load(std::memory_order_acquire)) return;
  if (device == nullptr || commands == nullptr || name == nullptr || resource == nullptr) return;
  const std::unique_lock lock(internal::state.mutex);
  if (!internal::state.accepting || internal::state.entries.size() >= MAX_RESOURCES) return;
  bool matched = internal::state.filters.empty();
  for (const auto& pattern : internal::state.filters) {
    if (pattern == "*" || pattern == name) {
      matched = true;
      break;
    }
  }
  if (!matched) return;
  for (const auto& existing : internal::state.entries) {
    if (existing.name == name) return;
  }

  const D3D12_RESOURCE_DESC desc = resource->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) return;

  internal::Entry entry;
  entry.name = name;
  entry.filename = std::string(name) + ".bin";
  entry.dimension = desc.Dimension;
  entry.format = desc.Format;

  UINT64 total_bytes = 0u;
  if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
    UINT num_rows = 0u;
    UINT64 row_size = 0u;
    device->GetCopyableFootprints(&desc, 0u, 1u, 0u, &entry.footprint, &num_rows, &row_size, &total_bytes);
    if (total_bytes == 0u || row_size == 0u || num_rows == 0u) return;
    entry.row_bytes = static_cast<UINT>(row_size);
    entry.rows = num_rows;
    entry.width = static_cast<uint32_t>(desc.Width);
    entry.height = desc.Height;
    entry.byte_size = static_cast<uint64_t>(row_size) * num_rows;
  } else {
    total_bytes = desc.Width;
    if (total_bytes == 0u) return;
    entry.row_bytes = static_cast<UINT>(std::min<uint64_t>(total_bytes, UINT32_MAX));
    entry.rows = 1u;
    entry.width = entry.row_bytes;
    entry.height = 1u;
    entry.byte_size = total_bytes;
  }

  if (internal::state.allocated_bytes + total_bytes > MAX_BUDGET_BYTES) {
    internal::state.error = "D3D12 capture budget exceeded";
    return;
  }

  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC buffer_desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = total_bytes,
      .Height = 1u,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .SampleDesc = {.Count = 1u},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                             D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&entry.readback)))) {
    internal::state.error = "Failed to allocate D3D12 capture readback buffer";
    return;
  }

  const bool transition = (current_state != D3D12_RESOURCE_STATE_COPY_SOURCE);
  if (transition) {
    const D3D12_RESOURCE_BARRIER to_copy = {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {
            .pResource = resource,
            .Subresource = (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ? 0u : D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES),
            .StateBefore = current_state,
            .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE,
        },
    };
    commands->ResourceBarrier(1u, &to_copy);
  }
  if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
    const D3D12_TEXTURE_COPY_LOCATION src = {
        .pResource = resource,
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        .SubresourceIndex = 0u,
    };
    const D3D12_TEXTURE_COPY_LOCATION dst = {
        .pResource = entry.readback.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = entry.footprint,
    };
    commands->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, nullptr);
  } else {
    commands->CopyBufferRegion(entry.readback.Get(), 0u, resource, 0u, total_bytes);
  }
  if (transition) {
    const D3D12_RESOURCE_BARRIER back = {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {
            .pResource = resource,
            .Subresource = (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ? 0u : D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES),
            .StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE,
            .StateAfter = current_state,
        },
    };
    commands->ResourceBarrier(1u, &back);
  }

  internal::state.allocated_bytes += total_bytes;
  internal::state.entries.push_back(std::move(entry));
}

// Stamps newly recorded entries with the bridge fence covering their command list.
inline void Submitted(uint64_t completion) {
  if (!internal::active.load(std::memory_order_acquire)) return;
  const std::unique_lock lock(internal::state.mutex);
  bool any_new = false;
  for (auto& entry : internal::state.entries) {
    if (!entry.submitted) {
      entry.submitted = true;
      entry.completion = completion;
      any_new = true;
    }
  }
  if (any_new) {
    internal::state.accepting = false;
  }
}

// Writes completed readbacks to disk and disarms when all pending entries finish.
inline void Collect(uint64_t completed) {
  if (!internal::active.load(std::memory_order_acquire)) return;
  const std::unique_lock lock(internal::state.mutex);
  bool wrote_any = false;
  uint32_t pending = 0u;
  std::error_code ec;
  for (auto& entry : internal::state.entries) {
    if (entry.written) continue;
    if (!entry.submitted || entry.completion > completed || entry.readback == nullptr) {
      ++pending;
      continue;
    }
    std::filesystem::create_directories(internal::state.directory, ec);
    const D3D12_RANGE read_range = {.Begin = 0u, .End = static_cast<SIZE_T>(entry.readback->GetDesc().Width)};
    void* mapped = nullptr;
    if (SUCCEEDED(entry.readback->Map(0u, &read_range, &mapped)) && mapped != nullptr) {
      std::ofstream out(internal::state.directory / entry.filename, std::ios::binary);
      const auto* base = static_cast<const char*>(mapped);
      if (entry.dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        const size_t pitch = entry.footprint.Footprint.RowPitch;
        for (UINT row = 0u; row < entry.rows; ++row) {
          out.write(base + entry.footprint.Offset + (static_cast<size_t>(row) * pitch),
                    static_cast<std::streamsize>(entry.row_bytes));
        }
      } else {
        out.write(base, static_cast<std::streamsize>(entry.byte_size));
      }
      const D3D12_RANGE empty_range = {};
      entry.readback->Unmap(0u, &empty_range);
      entry.written = out.good();
      if (!entry.written) {
        internal::state.error = "Failed writing D3D12 capture file: " + entry.filename;
      } else {
        wrote_any = true;
      }
    } else {
      internal::state.error = "Failed mapping D3D12 capture readback buffer: " + entry.filename;
    }
    entry.readback.Reset();
  }
  if (wrote_any && !internal::state.directory.empty()) {
    std::filesystem::create_directories(internal::state.directory, ec);
    std::ofstream manifest(internal::state.directory / "manifest.json", std::ios::binary);
    if (manifest) {
      manifest << "{\n  \"version\": 1,\n  \"resources\": [\n";
      bool first = true;
      for (const auto& entry : internal::state.entries) {
        if (!entry.written) continue;
        if (!first) {
          manifest << ",\n";
        }
        first = false;
        manifest << "    {\n"
                 << "      \"name\": \"" << entry.name << "\",\n"
                 << "      \"file\": \"" << entry.filename << "\",\n"
                 << "      \"width\": " << entry.width << ",\n"
                 << "      \"height\": " << entry.height << ",\n"
                 << "      \"format\": " << static_cast<uint32_t>(entry.format) << ",\n"
                 << "      \"row_bytes\": " << entry.row_bytes << ",\n"
                 << "      \"rows\": " << entry.rows << ",\n"
                 << "      \"dimension\": " << static_cast<uint32_t>(entry.dimension) << ",\n"
                 << "      \"byte_size\": " << entry.byte_size << "\n"
                 << "    }";
      }
      manifest << "\n  ]\n}\n";
    }
  }
  if (!internal::state.accepting && pending == 0u) {
    internal::active.store(false, std::memory_order_release);
  }
}

inline void ReadStatus(Status* out) {
  if (out == nullptr) return;
  const std::shared_lock lock(internal::state.mutex);
  *out = {};
  out->active = internal::active.load(std::memory_order_relaxed);
  for (const auto& entry : internal::state.entries) {
    if (entry.written) {
      ++out->captured;
    } else if (entry.readback != nullptr) {
      ++out->pending_readbacks;
    }
  }
  std::snprintf(out->directory.data(), out->directory.size(), "%s", internal::state.directory.string().c_str());
  std::snprintf(out->error.data(), out->error.size(), "%s", internal::state.error.c_str());
}

inline void Release() {
  const std::unique_lock lock(internal::state.mutex);
  internal::active.store(false, std::memory_order_release);
  internal::state.accepting = false;
  internal::state.entries.clear();
  internal::state.allocated_bytes = 0u;
}

}  // namespace mgsv::rendering::d3d12_capture

#endif  // RENODX_GAMES_MGSV_RENDERING_D3D12_CAPTURE_HPP_
