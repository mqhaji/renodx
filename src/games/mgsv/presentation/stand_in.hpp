/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_PRESENTATION_STAND_IN_HPP_
#define RENODX_GAMES_MGSV_PRESENTATION_STAND_IN_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "../../../utils/gpu_fence.hpp"
#include "../engine/game_frame.hpp"
#include "../reconstruction/presented_scene.hpp"
#include "../rendering/d3d12_bridge.hpp"
#include "../rendering/d3d12_compute.hpp"
#include "../rendering/shared_texture.hpp"
#include "../rendering/submission.hpp"
#include "antilag2.hpp"
#include "dlss.hpp"
#include "fsr.hpp"
#include "generation.hpp"
#include "output/ui_compose.hpp"
#include "pacing.hpp"
#include "reflex.hpp"
#include "xess.hpp"

// Frame generation runs inside a D3D12 swap chain's Present, and a window takes
// one flip swap chain. So the game does not get a DXGI swap chain: a hook on
// DXGI's CreateSwapChain hands back a stand-in the mod implements, and the only
// real swap chain on the game's window is the one the stand-in presents
// through. ReShade calls that function after its add-on events and wraps what
// it returns, so the stand-in receives RenoDX's description and ReShade, the
// engine and the mod use it as they use any swap chain.
//
// The stand-in's one back buffer is a texture the D3D11 and D3D12 devices
// share. At Present the D3D12 queue copies it into the visible back buffer and
// presents with the game's interval; fences order the two devices on the GPU.
// The visible swap chain is AMD's (fsr.hpp) or Streamline's (dlss.hpp), which
// generates frames inside its Present. Without the generator's DLLs it is a
// plain D3D12 swap chain, and if the D3D12 path fails, a D3D11 flip swap chain,
// as the game's swap chain is without the stand-in; neither generates frames.
namespace mgsv::presentation {

namespace internal {

using rendering::d3d12_bridge::Check;

using CreateSwapChainFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* description, IDXGISwapChain** swapchain);

// Whether the game has the stand-in. The stand-in's swap chains come from
// CreateSwapChainForHwnd, which is not hooked.
static std::atomic<bool> stand_in_exists = false;

// The formats a flip swap chain takes; the stand-in's back buffer and its
// output swap chain share one.
static bool IsFlipFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
      return true;
    default:
      return false;
  }
}

class StandIn final : public IDXGISwapChain4 {
 public:
  // Throws when the game's frames cannot be shown through a swap chain of the
  // stand-in; the caller then lets DXGI create the game's swap chain.
  StandIn(IDXGIFactory* native_factory, ID3D11Device* device, const DXGI_SWAP_CHAIN_DESC& requested_description)
      : device11(device), description(requested_description) {
    if (!IsFlipFormat(description.BufferDesc.Format)) throw std::runtime_error("a flip swap chain cannot have the back buffer format");
    if (description.BufferDesc.Width == 0u || description.BufferDesc.Height == 0u) {
      RECT client = {};
      GetClientRect(description.OutputWindow, &client);
      description.BufferDesc.Width = static_cast<UINT>(client.right);
      description.BufferDesc.Height = static_cast<UINT>(client.bottom);
    }
    Check(native_factory->QueryInterface(IID_PPV_ARGS(&factory)), "Query the DXGI factory");
    device11->GetImmediateContext(&context11);
    BOOL tearing = FALSE;
    if (Microsoft::WRL::ComPtr<IDXGIFactory5> factory5;
        SUCCEEDED(factory.As(&factory5)) && SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing != FALSE) {
      output_flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    CreateFrame();
    try {
      CreateOutput(true);
    } catch (const std::exception& error) {
      unavailable_reason.store(NOT_STARTED, std::memory_order_release);
      reshade::log::message(reshade::log::level::warning, (std::string("MgsvPresent: no D3D12 swap chain, so frames are shown through D3D11 and frame generation stays off: ") + error.what()).c_str());
      ReleaseOutput();
      CreateOutput(false);
    }
    const std::unique_lock scene_lock(reconstruction::presented_scene.mutex);
    reconstruction::presented_scene.wanted = true;
  }

  StandIn(const StandIn&) = delete;
  StandIn& operator=(const StandIn&) = delete;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) || riid == __uuidof(IDXGIDeviceSubObject)
        || riid == __uuidof(IDXGISwapChain) || riid == __uuidof(IDXGISwapChain1) || riid == __uuidof(IDXGISwapChain2)
        || riid == __uuidof(IDXGISwapChain3) || riid == __uuidof(IDXGISwapChain4)) {
      AddRef();
      *object = static_cast<IDXGISwapChain4*>(this);
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return references.fetch_add(1u, std::memory_order_relaxed) + 1u; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG remaining = references.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (remaining == 0u) {
      delete this;
    }
    return remaining;
  }

  // ReShade keeps its proxy's address and the color space in the swap chain's
  // private data, and RenoDX writes the color space there, so the stand-in
  // stores it: an output swap chain can be replaced during a session.
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
    const std::unique_lock lock(mutex);
    std::erase_if(private_data, [&name](const PrivateData& entry) { return entry.name == name; });
    if (data != nullptr && size != 0u) {
      const auto* const bytes = static_cast<const uint8_t*>(data);
      private_data.push_back({.name = name, .bytes = {bytes, bytes + size}});
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* object) override {
    const std::unique_lock lock(mutex);
    std::erase_if(private_data, [&name](const PrivateData& entry) { return entry.name == name; });
    if (object != nullptr) {
      private_data.push_back({.name = name, .object = const_cast<IUnknown*>(object)});  // NOLINT(cppcoreguidelines-pro-type-const-cast)
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    if (size == nullptr) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    const auto entry = std::ranges::find_if(private_data, [&name](const PrivateData& candidate) { return candidate.name == name; });
    if (entry == private_data.end()) {
      *size = 0u;
      return DXGI_ERROR_NOT_FOUND;
    }
    const UINT stored = (entry->object != nullptr ? static_cast<UINT>(sizeof(IUnknown*)) : static_cast<UINT>(entry->bytes.size()));
    const UINT capacity = std::exchange(*size, stored);
    if (data == nullptr) return S_OK;
    if (capacity < stored) return DXGI_ERROR_MORE_DATA;
    if (entry->object != nullptr) {
      entry->object->AddRef();
      *static_cast<IUnknown**>(data) = entry->object.Get();
    } else {
      std::memcpy(data, entry->bytes.data(), stored);
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** parent) override { return factory->QueryInterface(riid, parent); }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** device) override { return device11->QueryInterface(riid, device); }

  HRESULT STDMETHODCALLTYPE Present(UINT sync_interval, UINT flags) override {
    if ((flags & DXGI_PRESENT_TEST) != 0u) return S_OK;
    const std::unique_lock frame_lock(frame_mutex);
    Microsoft::WRL::ComPtr<IDXGISwapChain4> shown;
    bool shown_d3d12 = false;
    uint32_t submitted_frame = 0u;
    // Runs with both locks held.
    const auto show_through_d3d11 = [this, &shown](const char* reason) {
      reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: presenting through D3D12 failed; frames are shown through D3D11 and frame generation is off until the game restarts: ") + reason).c_str());
      unavailable_reason.store(STOPPED, std::memory_order_release);
      try {
        // The window takes another swap chain, and frame generation releases
        // Streamline, only after the last reference to this one is released.
        shown.Reset();
        ReleaseOutput();
        CreateOutput(false);
      } catch (const std::exception& error) {
        reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: the D3D11 swap chain failed as well; nothing is shown: ") + error.what()).c_str());
        output.Reset();
      }
    };
    {
      const std::unique_lock lock(mutex);
      ++presents;
      // Taken at every Present, so a scene is never handed to a later frame.
      std::optional<reconstruction::PresentedScene> scene;
      {
        const std::unique_lock scene_lock(reconstruction::presented_scene.mutex);
        scene = std::exchange(reconstruction::presented_scene.scene, std::nullopt);
      }
      // Snapshot the engine frame once for pacing, DLSS-G, and Reflex Present markers
      // so a concurrent Kick on the main thread cannot advance the frame ID mid-Present.
      submitted_frame = engine::game_frame::Submitted();
      // Before the flush below, which submits it with the frame's last D3D11
      // work; through D3D11, the Present submits it.
      pacing::Signal(context11.Get(), submitted_frame);
      if (output_d3d12) {
        try {
          // The frame's D3D11 work ends here. Nothing else submits it: the
          // stand-in has no D3D11 present.
          const auto ready = renodx::utils::gpu_fence::QueueSignal(context11.Get(), d3d11_fence.get());
          if (ready == renodx::utils::gpu_fence::NO_SIGNAL) throw std::runtime_error("D3D11 presentation signal rejected");
          context11->Flush();

          auto& recording = recordings[presents % recordings.size()];
          WaitForQueue(recording.completion);
          Check(recording.allocator->Reset(), "Reset the presentation allocator");
          Check(commands->Reset(recording.allocator.Get(), nullptr), "Reset the presentation command list");
          // Each generator ignores the call while it has no swap chain.
          fsr_generator.Frame(device12.Get(), commands.Get(), output.Get(), scene, hud_less12.Get(), color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
          dlss_generator.Frame(output.Get(), submitted_frame, scene, hud_less12.Get(), ui12.Get());
          if (xess_generator.NeedsXellModeChange()) {
            WaitForQueue(last_use);
            xess_generator.ApplyXellMode();
          }
          xess_generator.Frame(output.Get(), submitted_frame, scene, hud_less12.Get());
          auto* const target = back_buffers[output->GetCurrentBackBufferIndex()].Get();
          rendering::d3d12_compute::Transition(commands.Get(), target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
          rendering::d3d12_compute::Transition(commands.Get(), frame12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
          commands->CopyResource(target, frame12.Get());
          rendering::d3d12_compute::Transition(commands.Get(), frame12.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
          rendering::d3d12_compute::Transition(commands.Get(), target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
          Check(commands->Close(), "Close the presentation command list");

          // The scene's D3D12 work runs before the D3D11 commands that follow
          // it, so this wait also puts the scene's depth and motion before the
          // generator's read of them.
          if (!renodx::utils::gpu_fence::QueueWait(queue.Get(), d3d11_fence.get(), ready)) throw std::runtime_error("D3D12 presentation wait rejected");
          const std::array<ID3D12CommandList*, 1> lists = {commands.Get()};
          queue->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
          recording.completion = renodx::utils::gpu_fence::QueueSignal(queue.Get(), d3d12_fence.get());
          if (recording.completion == renodx::utils::gpu_fence::NO_SIGNAL) throw std::runtime_error("D3D12 presentation signal rejected");
          last_use = recording.completion;
        } catch (const std::exception& error) {
          show_through_d3d11(error.what());
        }
      }
      if (output != nullptr && !output_d3d12) {
        context11->CopyResource(back_buffer11.Get(), frame.Get());
      }
      shown = output;
      shown_d3d12 = output_d3d12;
    }
    if (shown == nullptr) return S_OK;
    // Without vertical sync, tearing is what lets a variable refresh rate display follow the frames.
    const bool tear = sync_interval == 0u && (output_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0u;
    const UINT present_interval = ((dlss_generator.started || xess_generator.started) && sync_interval > 1u ? 1u : sync_interval);
    reflex::MarkPresent(sl::PCLMarker::ePresentStart, submitted_frame);
    xess_generator.MarkPresent(XELL_PRESENT_START);
    antilag2::BeforePresent(output.Get());
    const HRESULT result = shown->Present(present_interval, tear ? static_cast<UINT>(DXGI_PRESENT_ALLOW_TEARING) : 0u);
    xess_generator.MarkPresent(XELL_PRESENT_END);
    reflex::MarkPresent(sl::PCLMarker::ePresentEnd, submitted_frame);
    if (!shown_d3d12) return result;
    {
      const std::unique_lock lock(mutex);
      if (FAILED(result)) {
        show_through_d3d11("the swap chain's Present failed");
        return S_OK;
      }
      dlss_generator.Presented(queue.Get());
      xess_generator.Presented();
      // A generator reads the scene's textures and the frame without the UI
      // inside the swap chain's Present: AMD's on this queue, Streamline's
      // while it keeps this queue waiting. The next frame's D3D11 work draws
      // into those textures and the back buffer, so it waits for the queue to
      // get this far.
      last_use = renodx::utils::gpu_fence::QueueSignal(queue.Get(), d3d12_fence.get());
      if (last_use == renodx::utils::gpu_fence::NO_SIGNAL || !renodx::utils::gpu_fence::QueueWait(context11.Get(), d3d12_fence.get(), last_use)) {
        show_through_d3d11("the wait for the presentation queue was rejected");
      }
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT buffer, REFIID riid, void** surface) override {
    if (surface == nullptr || buffer != 0u) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    return frame->QueryInterface(riid, surface);
  }
  // The stand-in is always windowed: RenoDX shows the game borderless.
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL fullscreen, IDXGIOutput* /*target*/) override {
    return (fullscreen != FALSE ? DXGI_ERROR_NOT_CURRENTLY_AVAILABLE : S_OK);
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* fullscreen, IDXGIOutput** target) override {
    if (fullscreen != nullptr) {
      *fullscreen = FALSE;
    }
    if (target != nullptr) {
      *target = nullptr;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* result) override {
    if (result == nullptr) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    *result = description;
    return S_OK;
  }
  // Zero for the count, a size or the format keeps the count, takes the
  // window's client size or keeps the format, as DXGI's ResizeBuffers does.
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT buffer_count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    const std::unique_lock frame_lock(frame_mutex);
    const std::unique_lock lock(mutex);
    const auto previous = description;
    if (buffer_count != 0u) {
      description.BufferCount = buffer_count;
    }
    if (format != DXGI_FORMAT_UNKNOWN) {
      description.BufferDesc.Format = format;
    }
    RECT client = {};
    GetClientRect(description.OutputWindow, &client);
    description.BufferDesc.Width = (width != 0u ? width : static_cast<UINT>(client.right));
    description.BufferDesc.Height = (height != 0u ? height : static_cast<UINT>(client.bottom));
    description.Flags = flags;
    try {
      if (output == nullptr || !IsFlipFormat(description.BufferDesc.Format)
          || description.BufferDesc.Width == 0u || description.BufferDesc.Height == 0u) {
        throw std::runtime_error("no output swap chain can have the requested size or format");
      }
      WaitForQueue(last_use);
      // A generator is made for one output size; the next scene starts it again.
      fsr_generator.Stop(output.Get());
      dlss_generator.Stop();
      xess_generator.Stop();
      CreateFrame();
      // The game holds no reference to the output's buffers; only these did.
      back_buffers.clear();
      back_buffer11.Reset();
      frame12.Reset();
      hud_less12.Reset();
      ui12.Reset();
      Check(output->ResizeBuffers(0u, description.BufferDesc.Width, description.BufferDesc.Height, description.BufferDesc.Format, output_flags), "Resize the output swap chain");
      AcquireBuffers();
      return S_OK;
    } catch (const std::exception& error) {
      reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: resizing the swap chain failed, so it keeps its size: ") + error.what()).c_str());
      description = previous;
      try {
        if (output != nullptr) {
          CreateFrame();
          AcquireBuffers();
        }
      } catch (const std::exception& restore_error) {
        reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: the swap chain's buffers could not be restored: ") + restore_error.what()).c_str());
      }
      return DXGI_ERROR_INVALID_CALL;
    }
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* mode) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->ResizeTarget(mode); });
  }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** containing) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetContainingOutput(containing); });
  }
  // The game's presents, not the output's, which include generated frames.
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* statistics) override {
    const HRESULT result = Forward([&](IDXGISwapChain4* chain) { return chain->GetFrameStatistics(statistics); });
    if (SUCCEEDED(result) && statistics != nullptr) {
      const std::shared_lock lock(mutex);
      statistics->PresentCount = presents;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* count) override {
    if (count == nullptr) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    *count = presents;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* result) override {
    if (result == nullptr) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    *result = {
        .Width = description.BufferDesc.Width,
        .Height = description.BufferDesc.Height,
        .Format = description.BufferDesc.Format,
        .SampleDesc = description.SampleDesc,
        .BufferUsage = description.BufferUsage,
        .BufferCount = description.BufferCount,
        .Scaling = DXGI_SCALING_STRETCH,
        .SwapEffect = description.SwapEffect,
        .AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED,
        .Flags = description.Flags,
    };
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* result) override {
    if (result == nullptr) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    *result = {
        .RefreshRate = description.BufferDesc.RefreshRate,
        .ScanlineOrdering = description.BufferDesc.ScanlineOrdering,
        .Scaling = description.BufferDesc.Scaling,
        .Windowed = TRUE,
    };
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* window) override {
    if (window == nullptr) return DXGI_ERROR_INVALID_CALL;
    const std::shared_lock lock(mutex);
    *window = description.OutputWindow;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID riid, void** window) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetCoreWindow(riid, window); });
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync_interval, UINT flags, const DXGI_PRESENT_PARAMETERS* /*parameters*/) override {
    return Present(sync_interval, flags);
  }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** restricted) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetRestrictToOutput(restricted); });
  }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* color) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->SetBackgroundColor(color); });
  }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* color) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetBackgroundColor(color); });
  }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION rotation) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->SetRotation(rotation); });
  }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* rotation) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetRotation(rotation); });
  }

  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->SetSourceSize(width, height); });
  }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetSourceSize(width, height); });
  }
  // The game's swap chain is not created with a waitable object, so these
  // fail as DXGI's would. Passed on, they would break the provider's pacing.
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT /*latency*/) override { return DXGI_ERROR_INVALID_CALL; }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* /*latency*/) override { return DXGI_ERROR_INVALID_CALL; }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return nullptr; }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* matrix) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->SetMatrixTransform(matrix); });
  }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* matrix) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->GetMatrixTransform(matrix); });
  }

  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 0u; }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE checked, UINT* support) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->CheckColorSpaceSupport(checked, support); });
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE selected) override {
    const std::unique_lock frame_lock(frame_mutex);
    const HRESULT result = Forward([&](IDXGISwapChain4* chain) { return chain->SetColorSpace1(selected); });
    if (SUCCEEDED(result)) {
      const std::unique_lock lock(mutex);
      color_space = selected;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT buffer_count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* /*node_masks*/, IUnknown* const* /*present_queues*/) override {
    return ResizeBuffers(buffer_count, width, height, format, flags);
  }

  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* metadata) override {
    return Forward([&](IDXGISwapChain4* chain) { return chain->SetHDRMetaData(type, size, metadata); });
  }

 private:
  struct PrivateData {
    GUID name = {};
    std::vector<uint8_t> bytes;
    Microsoft::WRL::ComPtr<IUnknown> object;
  };

  // One present's command allocator, free again once the queue has passed
  // `completion`.
  struct Recording {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    uint64_t completion = renodx::utils::gpu_fence::NO_SIGNAL;
  };

  ~StandIn() {
    const std::unique_lock frame_lock(frame_mutex);
    stand_in_exists.store(false, std::memory_order_release);
    {
      const std::unique_lock scene_lock(reconstruction::presented_scene.mutex);
      reconstruction::presented_scene.wanted = false;
      reconstruction::presented_scene.scene.reset();
    }
    ReleaseOutput();
  }

  // A call that only passes through runs on a reference taken under the lock,
  // not under it: DXGI can send the window a message from inside one, and the
  // window procedure may call the swap chain again.
  template <typename Call>
  HRESULT Forward(Call call) {
    Microsoft::WRL::ComPtr<IDXGISwapChain4> current;
    {
      const std::shared_lock lock(mutex);
      current = output;
    }
    if (current == nullptr) return DXGI_ERROR_DEVICE_REMOVED;
    return call(current.Get());
  }

  // Waits on the CPU until the D3D12 queue has passed a fence value: for a
  // resize, a change of output and a command allocator the GPU still reads,
  // never in an ordinary frame.
  void WaitForQueue(uint64_t value) const {
    if (d3d12_fence == nullptr) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!d3d12_fence->IsComplete(value)) {
      if (FAILED(device12->GetDeviceRemovedReason())) return;
      if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("the D3D12 presentation queue did not finish");
      std::this_thread::yield();
    }
  }

  // The back buffer the game, ReShade and the mod draw into: the same texture
  // until the next ResizeBuffers, because all three keep it. Beside it, the
  // frame without the UI and, for DLSS, the UI image, both shared with D3D12
  // (presentation/output/ui_compose.hpp).
  void CreateFrame() {
    const D3D11_TEXTURE2D_DESC frame_description = {
        .Width = description.BufferDesc.Width,
        .Height = description.BufferDesc.Height,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = description.BufferDesc.Format,
        .SampleDesc = {.Count = 1u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
    };
    Microsoft::WRL::ComPtr<ID3D11Texture2D> created;
    Check(device11->CreateTexture2D(&frame_description, nullptr, &created), "Create the back buffer");
    auto exported = rendering::ExportTexture(created.Get());
    if (exported == nullptr) throw std::runtime_error("Export the back buffer failed");
    Microsoft::WRL::ComPtr<ID3D11Texture2D> created_hud_less;
    Check(device11->CreateTexture2D(&frame_description, nullptr, &created_hud_less), "Create the frame without the UI");
    auto exported_hud_less = rendering::ExportTexture(created_hud_less.Get());
    if (exported_hud_less == nullptr) throw std::runtime_error("Export the frame without the UI failed");
    Microsoft::WRL::ComPtr<ID3D11Texture2D> created_ui;
    std::shared_ptr<rendering::SharedTexture> exported_ui;
    if (startup_provider.load(std::memory_order_acquire) == Provider::NVIDIA_DLSS) {
      D3D11_TEXTURE2D_DESC ui_description = frame_description;
      // Single 16-bit alpha channel (kBufferTypeUIAlpha): NVIDIA asks for more precision in alpha than 10:10:10:2 has and reconstructs UI color from the back buffer and HUD-less image.
      ui_description.Format = DXGI_FORMAT_R16_FLOAT;
      Check(device11->CreateTexture2D(&ui_description, nullptr, &created_ui), "Create the UI image");
      exported_ui = rendering::ExportTexture(created_ui.Get());
      if (exported_ui == nullptr) throw std::runtime_error("Export the UI image failed");
    }
    output::ui_compose::Attach(created.Get(), output::ui_compose::CreateOutputs(device11.Get(), frame_description, created_hud_less.Get(), created_ui.Get()).Get());
    frame = std::move(created);
    frame_export = std::move(exported);
    hud_less_export = std::move(exported_hud_less);
    ui_export = std::move(exported_ui);
  }

  void AcquireBuffers() {
    if (output_d3d12) {
      DXGI_SWAP_CHAIN_DESC1 output_description;
      Check(output->GetDesc1(&output_description), "Get the D3D12 swap chain description");
      back_buffers.resize(output_description.BufferCount);
      for (UINT index = 0u; index < output_description.BufferCount; ++index) {
        Check(output->GetBuffer(index, IID_PPV_ARGS(&back_buffers[index])), "Get a D3D12 back buffer");
      }
      Check(device12->OpenSharedHandle(frame_export->handle.get(), IID_PPV_ARGS(&frame12)), "Import the back buffer into D3D12");
      Check(device12->OpenSharedHandle(hud_less_export->handle.get(), IID_PPV_ARGS(&hud_less12)), "Import the frame without the UI into D3D12");
      if (ui_export != nullptr) {
        Check(device12->OpenSharedHandle(ui_export->handle.get(), IID_PPV_ARGS(&ui12)), "Import the UI image into D3D12");
      }
    } else {
      Check(output->GetBuffer(0u, IID_PPV_ARGS(&back_buffer11)), "Get the D3D11 back buffer");
    }
  }

  void CreateOutput(bool d3d12) {
    IUnknown* presenter = device11.Get();
    if (d3d12) {
      if (queue == nullptr) {
        {
          const rendering::submission::ExecutionGuard execution_guard;
          device12 = rendering::d3d12_bridge::Get(device11.Get()).device12;
        }
        // A separate queue: a present never waits behind the frame's compute work.
        const D3D12_COMMAND_QUEUE_DESC queue_description = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> created_queue;
        if (startup_provider.load(std::memory_order_acquire) == Provider::NVIDIA_DLSS) {
          // Streamline has to see the creation of the queue its swap chain presents on.
          try {
            created_queue = dlss_generator.CreateQueue(device12.Get(), queue_description);
          } catch (const std::exception& error) {
            dlss_generator.Shutdown();
            const char* reason = nullptr;
            unavailable_reason.compare_exchange_strong(reason, NOT_STARTED, std::memory_order_acq_rel);
            reshade::log::message(reshade::log::level::warning, (std::string("MgsvPresent: Streamline did not start, so no frames are generated: ") + error.what()).c_str());
          }
        }
        if (created_queue == nullptr) {
          Check(device12->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&created_queue)), "Create the presentation queue");
        }
        for (auto& recording : recordings) {
          Check(device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&recording.allocator)), "Create a presentation command allocator");
        }
        Check(device12->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, recordings[0].allocator.Get(), nullptr, IID_PPV_ARGS(&commands)), "Create the presentation command list");
        Check(commands->Close(), "Close the new presentation command list");
        d3d11_fence = std::make_unique<renodx::utils::gpu_fence::Fence>(device11.Get());
        d3d12_fence = std::make_unique<renodx::utils::gpu_fence::Fence>(device12.Get());
        queue = std::move(created_queue);
      }
      presenter = queue.Get();
    }
    const DXGI_SWAP_CHAIN_DESC1 output_description = {
        .Width = description.BufferDesc.Width,
        .Height = description.BufferDesc.Height,
        .Format = description.BufferDesc.Format,
        .SampleDesc = {.Count = 1u},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 3u,
        .Scaling = DXGI_SCALING_STRETCH,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
        .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
        .Flags = output_flags,
    };
    if (d3d12) {
      try {
        if (dlss_generator.started) {
          output = dlss_generator.CreateSwapChain(factory.Get(), description.OutputWindow, output_description);
        } else if (startup_provider.load(std::memory_order_acquire) == Provider::AMD_FSR) {
          output = fsr_generator.CreateSwapChain(factory.Get(), queue.Get(), description.OutputWindow, output_description);
          if (output != nullptr && reconstruction::providers::GetVendor() == reconstruction::providers::GpuVendor::AMD) {
            antilag2::UseD3D12(device12.Get());
          }
        } else if (startup_provider.load(std::memory_order_acquire) == Provider::INTEL_XESS) {
          output = xess_generator.CreateSwapChain(device12.Get(), factory.Get(), queue.Get(), description.OutputWindow, output_description);
        }
      } catch (const std::exception& error) {
        dlss_generator.Shutdown();
        unavailable_reason.store(NOT_STARTED, std::memory_order_release);
        reshade::log::message(reshade::log::level::warning, (std::string("MgsvPresent: no swap chain that generates frames: ") + error.what()).c_str());
      }
    }
    if (output == nullptr) {
      Microsoft::WRL::ComPtr<IDXGISwapChain1> created;
      Check(factory->CreateSwapChainForHwnd(presenter, description.OutputWindow, &output_description, nullptr, nullptr, &created),
            d3d12 ? "Create the D3D12 swap chain on the game's window" : "Create the D3D11 swap chain on the game's window");
      Check(created.As(&output), "Query the output swap chain");
    }
    output_d3d12 = d3d12;
    // RenoDX turns DXGI's window handling off once, on the factory GetParent
    // returns; DXGI keeps that per swap chain, so repeat it for each output.
    static_cast<void>(factory->MakeWindowAssociation(description.OutputWindow, DXGI_MWA_NO_WINDOW_CHANGES));
    static_cast<void>(output->SetColorSpace1(color_space));
    AcquireBuffers();
    const char* kind = "a D3D11";
    if (d3d12 && fsr_generator.swap_chain_context != nullptr) {
      kind = "AMD's FSR";
    } else if (d3d12 && dlss_generator.started) {
      kind = "Streamline's";
    } else if (d3d12 && xess_generator.started) {
      kind = "Intel's XeSS";
    } else if (d3d12) {
      kind = "a D3D12";
    }
    reshade::log::message(reshade::log::level::info,
                          (std::string("MgsvPresent: the game's frames are shown through ") + kind + " swap chain of "
                           + std::to_string(description.BufferDesc.Width) + " x " + std::to_string(description.BufferDesc.Height)
                           + ((output_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0u ? ", tearing allowed without vertical sync." : "."))
                              .c_str());
  }

  // Releases the output even when the queue or a generator's SDK fails.
  void ReleaseOutput() {
    try {
      WaitForQueue(last_use);
      fsr_generator.Release(output.Get());
    } catch (const std::exception& error) {
      reshade::log::message(reshade::log::level::warning, (std::string("MgsvPresent: ") + error.what() + " while the output swap chain was released.").c_str());
    }
    dlss_generator.Stop();
    xess_generator.Stop();
    antilag2::Stop();
    back_buffers.clear();
    back_buffer11.Reset();
    frame12.Reset();
    hud_less12.Reset();
    ui12.Reset();
    output.Reset();
    output_d3d12 = false;
    // Frame generation releases Streamline and XeSS-FG/XeLL after the swap
    // chain and before the device.
    dlss_generator.Shutdown();
    xess_generator.Shutdown();
    // D3D11 destroys its flip swap chain only at a flush, and the window takes
    // another swap chain only after that.
    context11->Flush();
  }

  std::atomic<ULONG> references = 1u;
  // Held for a whole Present, resize, release or color space change, before
  // `mutex`: a generator and those calls of its swap chain take one call at a
  // time. The calls that pass through go on to DXGI's swap chain.
  std::shared_mutex frame_mutex;
  std::shared_mutex mutex;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  Microsoft::WRL::ComPtr<ID3D11Device> device11;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context11;
  DXGI_SWAP_CHAIN_DESC description;
  std::vector<PrivateData> private_data;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  UINT presents = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> frame;
  std::shared_ptr<rendering::SharedTexture> frame_export;
  std::shared_ptr<rendering::SharedTexture> hud_less_export;
  std::shared_ptr<rendering::SharedTexture> ui_export;

  // The swap chain on the game's window, D3D12 or D3D11.
  Microsoft::WRL::ComPtr<IDXGISwapChain4> output;
  bool output_d3d12 = false;
  UINT output_flags = 0u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer11;

  Microsoft::WRL::ComPtr<ID3D12Device> device12;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
  std::array<Recording, 4> recordings;
  // D3D11 signals the first and waits on the second; D3D12 the reverse.
  std::unique_ptr<renodx::utils::gpu_fence::Fence> d3d11_fence;
  std::unique_ptr<renodx::utils::gpu_fence::Fence> d3d12_fence;
  std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> back_buffers;
  Microsoft::WRL::ComPtr<ID3D12Resource> frame12;
  Microsoft::WRL::ComPtr<ID3D12Resource> hud_less12;
  Microsoft::WRL::ComPtr<ID3D12Resource> ui12;
  // The queue's fence value after its last use of the textures D3D11 draws into.
  uint64_t last_use = renodx::utils::gpu_fence::NO_SIGNAL;
  // The one `startup_provider` names gets the output swap chain; the others idle.
  fsr::Generator fsr_generator;
  dlss::Generator dlss_generator;
  xess::Generator xess_generator;
};

struct Hook {
  std::shared_mutex mutex;
  CreateSwapChainFunction create_swap_chain = nullptr;
  bool installed = false;
  bool failed = false;
};
static Hook hook;
static std::atomic<uint32_t> calls_in_flight = 0u;

static HRESULT STDMETHODCALLTYPE HookCreateSwapChain(IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* description, IDXGISwapChain** swapchain) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  bool replaced = false;
  Microsoft::WRL::ComPtr<ID3D11Device> device11;
  if (startup_provider.load(std::memory_order_acquire) != Provider::OFF && device != nullptr && description != nullptr && swapchain != nullptr
      && description->Windowed != FALSE && (description->BufferUsage & DXGI_USAGE_RENDER_TARGET_OUTPUT) != 0u
      && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device11))) && !stand_in_exists.exchange(true, std::memory_order_acq_rel)) {
    try {
      *swapchain = new StandIn(factory, device11.Get(), *description);
      replaced = true;
    } catch (const std::exception& error) {
      stand_in_exists.store(false, std::memory_order_release);
      unavailable_reason.store(NOT_STARTED, std::memory_order_release);
      reshade::log::message(reshade::log::level::error, (std::string("MgsvPresent: the game keeps DXGI's swap chain and frame generation stays off: ") + error.what()).c_str());
    }
  }
  const HRESULT result = (replaced ? S_OK : hook.create_swap_chain(factory, device, description, swapchain));
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
  return result;
}

// ReShade fires this from inside the game's device creation, so before the
// game creates its swap chain and outside the loader lock.
static void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(hook.mutex);
  if (hook.installed || hook.failed) return;
  try {
    // The adapter is DXGI's object, so its parent is DXGI's factory, not ReShade's.
    Microsoft::WRL::ComPtr<IDXGIFactory> factory;
    Check(rendering::d3d12_bridge::GameAdapter(reinterpret_cast<ID3D11Device*>(device->get_native()))->GetParent(IID_PPV_ARGS(&factory)), "Get DXGI's factory");  // NOLINT(performance-no-int-to-ptr)
    // IDXGIFactory::CreateSwapChain is the interface's eleventh method. Another
    // hook may have replaced the pointer in memory, and the stand-in has to be
    // created below ReShade, so read the pointer from the DLL's file.
    const auto* const slot = reinterpret_cast<const uint8_t*>(*reinterpret_cast<void***>(factory.Get()) + 10);
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(slot), &module) == FALSE) {
      throw std::runtime_error("the factory's method table is in no module");
    }
    const auto* const base = reinterpret_cast<const uint8_t*>(module);
    const auto* const loaded = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto slot_offset = static_cast<uint64_t>(slot - base);
    std::wstring path(1024u, L'\0');
    path.resize(GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    IMAGE_DOS_HEADER file_dos = {};
    IMAGE_NT_HEADERS64 file_headers = {};
    file.read(reinterpret_cast<char*>(&file_dos), sizeof(file_dos));
    file.seekg(file_dos.e_lfanew);
    file.read(reinterpret_cast<char*>(&file_headers), sizeof(file_headers));
    if (!file || file_headers.FileHeader.TimeDateStamp != loaded->FileHeader.TimeDateStamp
        || file_headers.OptionalHeader.SizeOfImage != loaded->OptionalHeader.SizeOfImage) {
      throw std::runtime_error("the DXGI file on disk is not the loaded one");
    }
    const auto* const sections = IMAGE_FIRST_SECTION(loaded);
    const auto* const section = std::find_if(sections, sections + loaded->FileHeader.NumberOfSections, [slot_offset](const IMAGE_SECTION_HEADER& candidate) {
      return slot_offset >= candidate.VirtualAddress && slot_offset + sizeof(uint64_t) <= uint64_t{candidate.VirtualAddress} + candidate.SizeOfRawData;
    });
    if (section == sections + loaded->FileHeader.NumberOfSections) throw std::runtime_error("the factory's method table is in no section of the file");
    uint64_t stored = 0u;
    file.seekg(static_cast<std::streamoff>(slot_offset - section->VirtualAddress + section->PointerToRawData));
    file.read(reinterpret_cast<char*>(&stored), sizeof(stored));
    const uint64_t target_offset = stored - file_headers.OptionalHeader.ImageBase;
    if (!file || target_offset >= loaded->OptionalHeader.SizeOfImage) throw std::runtime_error("the method's address in the DXGI file is outside the module");
    hook.create_swap_chain = reinterpret_cast<CreateSwapChainFunction>(const_cast<uint8_t*>(base) + target_offset);  // NOLINT(cppcoreguidelines-pro-type-const-cast)
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&hook.create_swap_chain, HookCreateSwapChain)});
    hook.installed = true;
    reshade::log::message(reshade::log::level::info, "MgsvPresent: hooked DXGI's CreateSwapChain to give the game a stand-in swap chain.");
  } catch (const std::exception& error) {
    hook.create_swap_chain = nullptr;
    hook.failed = true;
    unavailable_reason.store(NOT_STARTED, std::memory_order_release);
    reshade::log::message(reshade::log::level::warning, (std::string("MgsvPresent: the CreateSwapChain hook failed to install; frame generation stays off: ") + error.what()).c_str());
  }
}

}  // namespace internal

inline void Use(DWORD fdw_reason) {
  static bool registered = false;
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (startup_provider.load(std::memory_order_acquire) == Provider::OFF) return;
      reshade::register_event<reshade::addon_event::init_device>(internal::OnInitDevice);
      registered = true;
      break;
    case DLL_PROCESS_DETACH:
      if (!registered) return;
      reshade::unregister_event<reshade::addon_event::init_device>(internal::OnInitDevice);
      registered = false;
      if (internal::hook.installed) {
        try {
          renodx::utils::detour::Uninstall(std::array{renodx::utils::detour::Function(&internal::hook.create_swap_chain, internal::HookCreateSwapChain)});
          internal::hook.installed = false;
        } catch (const std::exception&) {
          reshade::log::message(reshade::log::level::warning, "MgsvPresent: the CreateSwapChain hook's removal failed.");
        }
        while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
          SwitchToThread();
        }
      }
      break;
    default:
      break;
  }
}

}  // namespace mgsv::presentation

#endif  // RENODX_GAMES_MGSV_PRESENTATION_STAND_IN_HPP_
