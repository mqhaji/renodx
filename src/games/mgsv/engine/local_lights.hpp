// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_LOCAL_LIGHTS_HPP_
#define RENODX_GAMES_MGSV_ENGINE_LOCAL_LIGHTS_HPP_

#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <system_error>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "build.hpp"
#include "image.hpp"
#include "views.hpp"

// The engine side of contact shadows: where local lighting begins on the build
// thread, the CPU constants a worker has prepared for the light it is about to
// draw, and that light's clipping box.
namespace mgsv::engine::local_lights {

// The scene and light constant banks of one light draw, as shader b2 and b3,
// and the last vector of its material bank (b4, m_materials[7]): the least
// distance the light's falloff is evaluated at (x) and the most the falloff
// can reach (w). Zeros when the material bank could not be read.
struct Constants {
  std::array<float, 120> scene = {};
  std::array<float, 44> light = {};
  std::array<float, 4> falloff_limits = {};
};

// A light's clipping box in world space: the engine lights nothing outside it.
// The size is in full lengths along the box's axes, which the rotation, a
// quaternion (x, y, z, w), turns from the world's.
struct ClippingBox {
  std::array<float, 4> center = {};
  std::array<float, 4> size = {};
  std::array<float, 4> rotation = {};
};

// Runs on the build thread when PluginLocalLight::MainExec begins, before that
// plugin branches its light jobs. It must not throw.
using LocalLightsCallback = void (*)();

// The hook, and the engine's CPU constant banks the batch reads light records from.
inline constexpr std::array REQUIRED_ENTRIES = {
    engine::Entry::LOCAL_LIGHT_MAIN_EXEC,
    engine::Entry::COMMAND_BUFFER_SET_VECTOR,
    engine::Entry::SHADOW_CONSTANT_REGISTER_SET_VECTOR,
    engine::Entry::SHADOW_CONSTANT_REGISTER_FLUSH,
};
inline constexpr std::array REQUIRED_FIELDS = {
    Field::COMMAND_BUFFER_CONTEXT,
    Field::CONTEXT_D3D_CONTEXT,
    Field::COMMAND_BUFFER_CONSTANTS,
    Field::CONSTANT_BANK_COUNT,
    Field::CONSTANT_BANKS_ACTIVE,
    Field::CONSTANT_BANK_SHIFT,
    Field::CONSTANT_BANK_VECTORS,
    Field::CONSTANT_BANK_DATA,
};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Contact shadows", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// The light draws, and the light fields that hold the clipping box.
inline constexpr std::array BOX_REQUIRED_ENTRIES = {
    engine::Entry::POINT_LIGHT_DRAW,
    engine::Entry::SPOT_LIGHT_DRAW,
};
inline constexpr std::array BOX_REQUIRED_FIELDS = {
    Field::LIGHT_PARAMETERS,
    Field::LIGHT_PARAMETER_FLAGS,
    Field::LIGHT_FLAG_CLIPPING_SHIFT,
    Field::LIGHT_BOX_SIZE,
    Field::LIGHT_BOX_ROTATION,
};
inline constexpr engine::Requirement BOX_REQUIREMENT = {.feature = "Clipping boxes of the fog's local lights", .entries = BOX_REQUIRED_ENTRIES, .fields = BOX_REQUIRED_FIELDS};

namespace internal {

using MainExec = void(__fastcall*)(void*, void*, void*);
// A renderer, the light it draws, and the draw's parameters.
using LightDraw = void(__fastcall*)(void*, void*, void*);

struct HookState {
  std::shared_mutex mutex;
  MainExec main_exec = nullptr;
  LightDraw point_draw = nullptr;
  LightDraw spot_draw = nullptr;
  size_t registrations = 0u;
  bool logged_failure = false;
};
static HookState hooks;
static std::atomic<LocalLightsCallback> local_lights_callback = nullptr;
static std::atomic<uint32_t> calls_in_flight = 0u;
// The light whose draw this thread is recording.
inline thread_local const std::byte* drawing_light = nullptr;

static void __fastcall HookMainExec(void* plugin, void* render, void* viewport) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  if (const auto callback = local_lights_callback.load(std::memory_order_acquire); callback != nullptr) {
    callback();
  }
  hooks.main_exec(plugin, render, viewport);
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

template <LightDraw HookState::* ORIGINAL>
static void __fastcall HookLightDraw(void* renderer, void* light, void* parameters) {
  calls_in_flight.fetch_add(1u, std::memory_order_acq_rel);
  drawing_light = static_cast<const std::byte*>(light);
  (hooks.*ORIGINAL)(renderer, light, parameters);
  drawing_light = nullptr;
  calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel);
}

}  // namespace internal

// Call at the light's draw. The engine's Flush has already uploaded these CPU
// constant banks without clearing them, and the next light can overwrite them as
// soon as the draw returns, so copy them now. The CommandBuffer must be the one
// recording into the draw's context.
inline bool ReadConstants(uintptr_t command_buffer, ID3D11DeviceContext* context, Constants* output) {
  if (command_buffer == 0u || context == nullptr) return false;
  // The command buffer's render context holds the D3D11 context, and its
  // constant registers hold eight bank records followed by the bank count and a
  // mask of active banks. Banks 2 and 3 match shader b2/b3.
  const auto* buffer = reinterpret_cast<const std::byte*>(command_buffer);  // NOLINT(performance-no-int-to-ptr)
  const auto* native_context = *reinterpret_cast<const std::byte* const*>(buffer + Value(Field::COMMAND_BUFFER_CONTEXT));
  if (native_context == nullptr || engine::views::Unwrap(*reinterpret_cast<const uintptr_t*>(native_context + Value(Field::CONTEXT_D3D_CONTEXT))).Get() != context) return false;
  const auto* banks = *reinterpret_cast<const std::byte* const*>(buffer + Value(Field::COMMAND_BUFFER_CONSTANTS));
  if (banks == nullptr) return false;
  const auto bank_count = *reinterpret_cast<const uint32_t*>(banks + Value(Field::CONSTANT_BANK_COUNT));
  const auto active_banks = *reinterpret_cast<const uint32_t*>(banks + Value(Field::CONSTANT_BANKS_ACTIVE));
  if (bank_count != 8u || (active_banks & 0xCu) != 0xCu) return false;
  const auto copy_bank = [banks](uint32_t bank, std::span<float> destination) {
    const auto* entry = banks + (size_t{bank} << Value(Field::CONSTANT_BANK_SHIFT));
    const auto count = *reinterpret_cast<const uint32_t*>(entry + Value(Field::CONSTANT_BANK_VECTORS));
    const auto* data = *reinterpret_cast<const float* const*>(entry + Value(Field::CONSTANT_BANK_DATA));
    if (data == nullptr || count != destination.size() / 4u) return false;
    std::memcpy(destination.data(), data, destination.size_bytes());
    return true;
  };
  if (!copy_bank(2u, output->scene) || !copy_bank(3u, output->light)) return false;
  if ((active_banks & 0x10u) != 0u) {
    const auto* entry = banks + (size_t{4u} << Value(Field::CONSTANT_BANK_SHIFT));
    const auto* data = *reinterpret_cast<const float* const*>(entry + Value(Field::CONSTANT_BANK_DATA));
    if (data != nullptr && *reinterpret_cast<const uint32_t*>(entry + Value(Field::CONSTANT_BANK_VECTORS)) >= 8u) {
      std::memcpy(output->falloff_limits.data(), data + (7u * 4u), sizeof(output->falloff_limits));
    }
  }
  return true;
}

// Call at the light's draw. False when the light has no clipping box, or its
// draw was not recorded through the hooked light renderers.
inline bool ReadClippingBox(ClippingBox* output) {
  const auto* light = internal::drawing_light;
  if (light == nullptr) return false;
  const auto* parameters = *reinterpret_cast<const std::byte* const*>(light + Value(Field::LIGHT_PARAMETERS));
  if (parameters == nullptr) return false;
  const auto flags = *reinterpret_cast<const uint32_t*>(parameters + Value(Field::LIGHT_PARAMETER_FLAGS));
  if (((flags >> Value(Field::LIGHT_FLAG_CLIPPING_SHIFT)) & 1u) == 0u) return false;
  std::memcpy(output->center.data(), parameters, sizeof(output->center));
  std::memcpy(output->size.data(), parameters + Value(Field::LIGHT_BOX_SIZE), sizeof(output->size));
  std::memcpy(output->rotation.data(), parameters + Value(Field::LIGHT_BOX_ROTATION), sizeof(output->rotation));
  return true;
}

// Register each device once and balance successful calls with Detach.
inline bool Install(LocalLightsCallback on_local_lights) {
  const std::unique_lock lock(internal::hooks.mutex);
  internal::local_lights_callback.store(on_local_lights, std::memory_order_release);
  if (internal::hooks.registrations != 0u) {
    ++internal::hooks.registrations;
    return true;
  }
  const auto fail = [](const char* message) {
    if (!internal::hooks.logged_failure) {
      reshade::log::message(reshade::log::level::warning, message);
      internal::hooks.logged_failure = true;
    }
    return false;
  };
  if (!engine::Verified(REQUIREMENT)) {
    return fail("MgsvShadows: the local-light entries or structure fields did not verify; contact shadows are off.");
  }
  internal::hooks.main_exec = reinterpret_cast<internal::MainExec>(engine::Address(engine::Entry::LOCAL_LIGHT_MAIN_EXEC));
  try {
    renodx::utils::detour::Install(std::array{renodx::utils::detour::Function(&internal::hooks.main_exec, internal::HookMainExec)});
  } catch (const std::system_error&) {
    internal::hooks.main_exec = nullptr;
    return fail("MgsvShadows: native local-light hook installation failed; contact shadows are off.");
  }
  internal::hooks.registrations = 1u;
  internal::hooks.logged_failure = false;
  reshade::log::message(reshade::log::level::info, "MgsvShadows: installed the native local-light hook.");
  // Without the light draw hooks, the fog's local lights have no boxes.
  if (!engine::Verified(BOX_REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: the light draw entries or light fields did not verify; the fog's local lights ignore their clipping boxes.");
    return true;
  }
  internal::hooks.point_draw = reinterpret_cast<internal::LightDraw>(engine::Address(engine::Entry::POINT_LIGHT_DRAW));
  internal::hooks.spot_draw = reinterpret_cast<internal::LightDraw>(engine::Address(engine::Entry::SPOT_LIGHT_DRAW));
  try {
    renodx::utils::detour::Install(std::array{
        renodx::utils::detour::Function(&internal::hooks.point_draw, internal::HookLightDraw<&internal::HookState::point_draw>),
        renodx::utils::detour::Function(&internal::hooks.spot_draw, internal::HookLightDraw<&internal::HookState::spot_draw>),
    });
  } catch (const std::system_error&) {
    internal::hooks.point_draw = nullptr;
    internal::hooks.spot_draw = nullptr;
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: native light draw hook installation failed; the fog's local lights ignore their clipping boxes.");
    return true;
  }
  reshade::log::message(reshade::log::level::info, "MgsvShadows: installed the light draw hooks.");
  return true;
}

inline bool Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.registrations == 0u) return true;
  if (internal::hooks.registrations > 1u) {
    --internal::hooks.registrations;
    return true;
  }
  std::vector<renodx::utils::detour::Function> functions = {renodx::utils::detour::Function(&internal::hooks.main_exec, internal::HookMainExec)};
  if (internal::hooks.point_draw != nullptr) {
    functions.emplace_back(&internal::hooks.point_draw, internal::HookLightDraw<&internal::HookState::point_draw>);
    functions.emplace_back(&internal::hooks.spot_draw, internal::HookLightDraw<&internal::HookState::spot_draw>);
  }
  try {
    renodx::utils::detour::Uninstall(functions);
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvShadows: native local-light hook removal failed.");
    return false;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.registrations = 0u;
  internal::hooks.main_exec = nullptr;
  internal::hooks.point_draw = nullptr;
  internal::hooks.spot_draw = nullptr;
  internal::local_lights_callback.store(nullptr, std::memory_order_release);
  return true;
}

}  // namespace mgsv::engine::local_lights

#endif  // RENODX_GAMES_MGSV_ENGINE_LOCAL_LIGHTS_HPP_
