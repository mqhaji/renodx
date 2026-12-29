// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_RENDERING_D3D12_DRED_HPP_
#define RENODX_GAMES_MGSV_RENDERING_D3D12_DRED_HPP_

// Opt-in D3D12 Device Removed Extended Data (DRED) capture for the bridge.
// Enabled only when the local probe requests it or RENODX_MGSV_DRED=1 is set
// before the D3D12 bridge device is created.

#include <d3d11.h>
#include <d3d12.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>

#include <include/reshade.hpp>

#include "../../../utils/directx.hpp"

namespace mgsv::rendering::d3d12_dred {

struct Report {
  bool enabled = false;
  bool removed = false;
  int32_t d3d11_reason = 0;
  int32_t d3d12_reason = 0;
  std::array<char, 8192> summary = {};
};

namespace internal {

struct State {
  std::shared_mutex mutex;
  Report report;
};
static State state;
static std::atomic<bool> enabled = false;
static std::atomic_flag recorded = ATOMIC_FLAG_INIT;

}  // namespace internal

inline bool Enabled() {
  return internal::enabled.load(std::memory_order_acquire);
}

// Call immediately before creating the D3D12 bridge device.
inline void ConfigureBeforeDeviceCreate(bool requested) {
  bool enable = requested;
  if (!enable) {
    std::array<char, 16> value = {};
    const DWORD length = GetEnvironmentVariableA("RENODX_MGSV_DRED", value.data(), static_cast<DWORD>(value.size()));
    enable = (length == 1u && value[0] == '1');
  }
  if (!enable) return;
  if (renodx::utils::directx::pD3D12GetInterface == nullptr) {
    reshade::log::message(reshade::log::level::warning, "MgsvD3D12Dred: D3D12GetInterface unavailable; DRED disabled.");
    return;
  }
  constexpr GUID dred_clsid = {
      .Data1 = 0x4a75bbc4,
      .Data2 = 0x9ff4,
      .Data3 = 0x4ad8,
      .Data4 = {0x9f, 0x18, 0xab, 0xae, 0x84, 0xdc, 0x5f, 0xf2},
  };
  Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedDataSettings> settings;
  if (FAILED(renodx::utils::directx::pD3D12GetInterface(dred_clsid, IID_PPV_ARGS(&settings)))) {
    reshade::log::message(reshade::log::level::warning, "MgsvD3D12Dred: could not retrieve DRED settings interface.");
    return;
  }
  settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  internal::enabled.store(true, std::memory_order_release);
  {
    const std::unique_lock lock(internal::state.mutex);
    internal::state.report.enabled = true;
  }
  reshade::log::message(reshade::log::level::info, "MgsvD3D12Dred: enabled auto-breadcrumbs and page-fault tracking.");
}

// Captures DRED details once per removal and writes the summary to the log.
inline void RecordDeviceRemoved(ID3D11Device* device11, ID3D12Device* device12) {
  if (internal::recorded.test_and_set(std::memory_order_acq_rel)) return;
  const HRESULT d3d11_reason = (device11 != nullptr ? device11->GetDeviceRemovedReason() : S_OK);
  const HRESULT d3d12_reason = (device12 != nullptr ? device12->GetDeviceRemovedReason() : S_OK);

  std::string text;
  std::array<char, 256> line = {};
  std::snprintf(line.data(), line.size(), "D3D11 reason=0x%08X D3D12 reason=0x%08X\n",
                static_cast<unsigned>(d3d11_reason), static_cast<unsigned>(d3d12_reason));
  text += line.data();

  if (device12 != nullptr) {
    const auto append_utf8 = [](std::string* out, const wchar_t* wide) {
      if (wide == nullptr || wide[0] == L'\0') {
        *out += "<unnamed>";
        return;
      }
      const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
      if (needed <= 1) {
        *out += "<unnamed>";
        return;
      }
      std::string utf8(static_cast<size_t>(needed - 1), '\0');
      WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), needed, nullptr, nullptr);
      *out += utf8;
    };
    const auto breadcrumb_op_name = [](D3D12_AUTO_BREADCRUMB_OP op) {
      switch (op) {
        case D3D12_AUTO_BREADCRUMB_OP_SETMARKER:                                        return "SetMarker";
        case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT:                                       return "BeginEvent";
        case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT:                                         return "EndEvent";
        case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED:                                    return "DrawInstanced";
        case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED:                             return "DrawIndexedInstanced";
        case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT:                                  return "ExecuteIndirect";
        case D3D12_AUTO_BREADCRUMB_OP_DISPATCH:                                         return "Dispatch";
        case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION:                                 return "CopyBufferRegion";
        case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION:                                return "CopyTextureRegion";
        case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE:                                     return "CopyResource";
        case D3D12_AUTO_BREADCRUMB_OP_COPYTILES:                                        return "CopyTiles";
        case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE:                               return "ResolveSubresource";
        case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW:                            return "ClearRenderTargetView";
        case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW:                         return "ClearUnorderedAccessView";
        case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW:                            return "ClearDepthStencilView";
        case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER:                                  return "ResourceBarrier";
        case D3D12_AUTO_BREADCRUMB_OP_EXECUTEBUNDLE:                                    return "ExecuteBundle";
        case D3D12_AUTO_BREADCRUMB_OP_PRESENT:                                          return "Present";
        case D3D12_AUTO_BREADCRUMB_OP_RESOLVEQUERYDATA:                                 return "ResolveQueryData";
        case D3D12_AUTO_BREADCRUMB_OP_BEGINSUBMISSION:                                  return "BeginSubmission";
        case D3D12_AUTO_BREADCRUMB_OP_ENDSUBMISSION:                                    return "EndSubmission";
        case D3D12_AUTO_BREADCRUMB_OP_DECODEFRAME:                                      return "DecodeFrame";
        case D3D12_AUTO_BREADCRUMB_OP_PROCESSFRAMES:                                    return "ProcessFrames";
        case D3D12_AUTO_BREADCRUMB_OP_ATOMICCOPYBUFFERUINT:                             return "AtomicCopyBufferUINT";
        case D3D12_AUTO_BREADCRUMB_OP_ATOMICCOPYBUFFERUINT64:                           return "AtomicCopyBufferUINT64";
        case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCEREGION:                         return "ResolveSubresourceRegion";
        case D3D12_AUTO_BREADCRUMB_OP_WRITEBUFFERIMMEDIATE:                             return "WriteBufferImmediate";
        case D3D12_AUTO_BREADCRUMB_OP_DECODEFRAME1:                                     return "DecodeFrame1";
        case D3D12_AUTO_BREADCRUMB_OP_SETPROTECTEDRESOURCESESSION:                      return "SetProtectedResourceSession";
        case D3D12_AUTO_BREADCRUMB_OP_DECODEFRAME2:                                     return "DecodeFrame2";
        case D3D12_AUTO_BREADCRUMB_OP_PROCESSFRAMES1:                                   return "ProcessFrames1";
        case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE:             return "BuildRaytracingAccelerationStructure";
        case D3D12_AUTO_BREADCRUMB_OP_EMITRAYTRACINGACCELERATIONSTRUCTUREPOSTBUILDINFO: return "EmitRTASPostbuildInfo";
        case D3D12_AUTO_BREADCRUMB_OP_COPYRAYTRACINGACCELERATIONSTRUCTURE:              return "CopyRTAS";
        case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS:                                     return "DispatchRays";
        case D3D12_AUTO_BREADCRUMB_OP_INITIALIZEMETACOMMAND:                            return "InitializeMetaCommand";
        case D3D12_AUTO_BREADCRUMB_OP_EXECUTEMETACOMMAND:                               return "ExecuteMetaCommand";
        case D3D12_AUTO_BREADCRUMB_OP_INITIALIZEEXTENSIONCOMMAND:                       return "InitializeExtensionCommand";
        case D3D12_AUTO_BREADCRUMB_OP_EXECUTEEXTENSIONCOMMAND:                          return "ExecuteExtensionCommand";
        default:                                                                        return "Other";
      }
    };
    const auto allocation_type_name = [](D3D12_DRED_ALLOCATION_TYPE type) {
      switch (type) {
        case D3D12_DRED_ALLOCATION_TYPE_COMMAND_QUEUE:            return "CommandQueue";
        case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR:        return "CommandAllocator";
        case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE:           return "PipelineState";
        case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST:             return "CommandList";
        case D3D12_DRED_ALLOCATION_TYPE_FENCE:                    return "Fence";
        case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP:          return "DescriptorHeap";
        case D3D12_DRED_ALLOCATION_TYPE_HEAP:                     return "Heap";
        case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP:               return "QueryHeap";
        case D3D12_DRED_ALLOCATION_TYPE_COMMAND_SIGNATURE:        return "CommandSignature";
        case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_LIBRARY:         return "PipelineLibrary";
        case D3D12_DRED_ALLOCATION_TYPE_VIDEO_DECODER:            return "VideoDecoder";
        case D3D12_DRED_ALLOCATION_TYPE_VIDEO_PROCESSOR:          return "VideoProcessor";
        case D3D12_DRED_ALLOCATION_TYPE_RESOURCE:                 return "Resource";
        case D3D12_DRED_ALLOCATION_TYPE_PASS:                     return "Pass";
        case D3D12_DRED_ALLOCATION_TYPE_CRYPTOSESSION:            return "CryptoSession";
        case D3D12_DRED_ALLOCATION_TYPE_CRYPTOSESSIONPOLICY:      return "CryptoSessionPolicy";
        case D3D12_DRED_ALLOCATION_TYPE_PROTECTEDRESOURCESESSION: return "ProtectedResourceSession";
        case D3D12_DRED_ALLOCATION_TYPE_VIDEO_DECODER_HEAP:       return "VideoDecoderHeap";
        case D3D12_DRED_ALLOCATION_TYPE_COMMAND_POOL:             return "CommandPool";
        case D3D12_DRED_ALLOCATION_TYPE_COMMAND_RECORDER:         return "CommandRecorder";
        case D3D12_DRED_ALLOCATION_TYPE_STATE_OBJECT:             return "StateObject";
        case D3D12_DRED_ALLOCATION_TYPE_METACOMMAND:              return "MetaCommand";
        case D3D12_DRED_ALLOCATION_TYPE_SCHEDULINGGROUP:          return "SchedulingGroup";
        case D3D12_DRED_ALLOCATION_TYPE_VIDEO_MOTION_ESTIMATOR:   return "VideoMotionEstimator";
        case D3D12_DRED_ALLOCATION_TYPE_VIDEO_MOTION_VECTOR_HEAP: return "VideoMotionVectorHeap";
        default:                                                  return "Invalid";
      }
    };
    const auto format_allocations = [&](const char* label, const D3D12_DRED_ALLOCATION_NODE* node) {
      std::snprintf(line.data(), line.size(), "  %s:\n", label);
      text += line.data();
      uint32_t count = 0u;
      for (auto* current = node; current != nullptr && count < 16u; current = current->pNext, ++count) {
        text += "    - ";
        if (current->ObjectNameW != nullptr) {
          append_utf8(&text, current->ObjectNameW);
        } else if (current->ObjectNameA != nullptr) {
          text += current->ObjectNameA;
        } else {
          text += "<unnamed>";
        }
        std::snprintf(line.data(), line.size(), " (%s)\n", allocation_type_name(current->AllocationType));
        text += line.data();
      }
      if (count == 0u) {
        text += "    (none)\n";
      }
    };

    Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData> dred;
    if (SUCCEEDED(device12->QueryInterface(IID_PPV_ARGS(&dred)))) {
      D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs = {};
      if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
        text += "Auto-breadcrumbs:\n";
        for (const auto* node = breadcrumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext) {
          const uint32_t last_value = (node->pLastBreadcrumbValue != nullptr ? *node->pLastBreadcrumbValue : 0u);
          text += "  List=";
          if (node->pCommandListDebugNameW != nullptr) {
            append_utf8(&text, node->pCommandListDebugNameW);
          } else if (node->pCommandListDebugNameA != nullptr) {
            text += node->pCommandListDebugNameA;
          } else {
            text += "<unnamed>";
          }
          text += " Queue=";
          if (node->pCommandQueueDebugNameW != nullptr) {
            append_utf8(&text, node->pCommandQueueDebugNameW);
          } else if (node->pCommandQueueDebugNameA != nullptr) {
            text += node->pCommandQueueDebugNameA;
          } else {
            text += "<unnamed>";
          }
          std::snprintf(line.data(), line.size(), " last=%u/%u\n", last_value, node->BreadcrumbCount);
          text += line.data();
          if (node->pCommandHistory != nullptr && node->BreadcrumbCount > 0u) {
            const uint32_t start = (last_value > 8u ? last_value - 8u : 0u);
            const uint32_t end = std::min(node->BreadcrumbCount, last_value + 8u);
            for (uint32_t index = start; index < end; ++index) {
              const char marker = (index == last_value ? '>' : ' ');
              std::snprintf(line.data(), line.size(), "   %c [%u] %s\n", marker, index,
                            breadcrumb_op_name(node->pCommandHistory[index]));
              text += line.data();
            }
          }
        }
      } else {
        text += "Auto-breadcrumbs unavailable.\n";
      }

      D3D12_DRED_PAGE_FAULT_OUTPUT page_fault = {};
      if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&page_fault))) {
        std::snprintf(line.data(), line.size(), "PageFaultVA=0x%016llX\n",
                      static_cast<unsigned long long>(page_fault.PageFaultVA));
        text += line.data();
        format_allocations("Existing allocations", page_fault.pHeadExistingAllocationNode);
        format_allocations("Recently freed allocations", page_fault.pHeadRecentFreedAllocationNode);
      } else {
        text += "Page-fault output unavailable.\n";
      }
    } else {
      text += "ID3D12DeviceRemovedExtendedData unavailable.\n";
    }
  }

  {
    const std::unique_lock lock(internal::state.mutex);
    internal::state.report.enabled = internal::enabled.load(std::memory_order_relaxed);
    internal::state.report.removed = true;
    internal::state.report.d3d11_reason = static_cast<int32_t>(d3d11_reason);
    internal::state.report.d3d12_reason = static_cast<int32_t>(d3d12_reason);
    std::snprintf(internal::state.report.summary.data(), internal::state.report.summary.size(), "%s", text.c_str());
  }
  reshade::log::message(reshade::log::level::error, ("MgsvD3D12Dred: GPU device removed.\n" + text).c_str());
}

inline void Read(Report* out) {
  if (out == nullptr) return;
  const std::shared_lock lock(internal::state.mutex);
  *out = internal::state.report;
}

inline void Reset() {
  internal::recorded.clear(std::memory_order_release);
  const std::unique_lock lock(internal::state.mutex);
  const bool keep_enabled = internal::enabled.load(std::memory_order_relaxed);
  internal::state.report = {.enabled = keep_enabled};
}

}  // namespace mgsv::rendering::d3d12_dred

#endif  // RENODX_GAMES_MGSV_RENDERING_D3D12_DRED_HPP_
