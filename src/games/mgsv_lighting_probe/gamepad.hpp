#pragma once

#include <Windows.h>
#include <Xinput.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include "../../utils/detour.hpp"

// A scripted controller for unattended tests: aiming, shooting and walking
// without the window in front, the mouse or the keyboard. It answers the game's
// XInput calls for the first controller while a script runs. Once the script
// finishes, calls pass through to a connected first controller; if none is
// connected, it stays idle so the game does not pause for a disconnect.
namespace mgsv_probe::gamepad {

using Json = nlohmann::json;
using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using GetCapabilities = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);

// XInputGetStateEx, which reports the guide button too, has no name.
inline constexpr WORD GET_STATE_EX_ORDINAL = 100u;

struct Step {
  XINPUT_GAMEPAD pad = {};
  std::chrono::milliseconds length = {};
};

struct State {
  std::mutex mutex;
  bool installed = false;
  std::vector<Step> steps;
  std::chrono::steady_clock::time_point start;
  uint32_t reads = 0u;
};

inline State state;
inline GetState original_get_state = nullptr;
inline GetState original_get_state_ex = nullptr;
inline GetCapabilities original_get_capabilities = nullptr;

// Writes the active scripted step and returns true; returns false once idle.
inline bool ReadActiveStep(XINPUT_STATE* result) {
  const std::lock_guard lock(state.mutex);
  auto elapsed = std::chrono::steady_clock::now() - state.start;
  for (const auto& step : state.steps) {
    if (elapsed < step.length) {
      *result = {.dwPacketNumber = ++state.reads, .Gamepad = step.pad};
      return true;
    }
    elapsed -= step.length;
  }
  return false;
}

inline DWORD WINAPI HookGetState(DWORD user, XINPUT_STATE* result) {
  if (user != 0u || result == nullptr) return original_get_state(user, result);
  if (ReadActiveStep(result)) return ERROR_SUCCESS;
  if (original_get_state(user, result) == ERROR_SUCCESS) return ERROR_SUCCESS;
  const std::lock_guard lock(state.mutex);
  *result = {.dwPacketNumber = ++state.reads};
  return ERROR_SUCCESS;
}

inline DWORD WINAPI HookGetStateEx(DWORD user, XINPUT_STATE* result) {
  if (user != 0u || result == nullptr) return original_get_state_ex(user, result);
  if (ReadActiveStep(result)) return ERROR_SUCCESS;
  if (original_get_state_ex(user, result) == ERROR_SUCCESS) return ERROR_SUCCESS;
  const std::lock_guard lock(state.mutex);
  *result = {.dwPacketNumber = ++state.reads};
  return ERROR_SUCCESS;
}

inline DWORD WINAPI HookGetCapabilities(DWORD user, DWORD flags, XINPUT_CAPABILITIES* result) {
  if (user != 0u || result == nullptr) return original_get_capabilities(user, flags, result);
  if (original_get_capabilities(user, flags, result) == ERROR_SUCCESS) return ERROR_SUCCESS;
  *result = {
      .Type = XINPUT_DEVTYPE_GAMEPAD,
      .SubType = XINPUT_DEVSUBTYPE_GAMEPAD,
      .Gamepad = {.wButtons = 0xF3FFu, .bLeftTrigger = 0xFFu, .bRightTrigger = 0xFFu, .sThumbLX = -1, .sThumbLY = -1, .sThumbRX = -1, .sThumbRY = -1},
      .Vibration = {.wLeftMotorSpeed = 0xFFu, .wRightMotorSpeed = 0xFFu},
  };
  return ERROR_SUCCESS;
}

// Replaces the running script. Each step holds its buttons (XINPUT_GAMEPAD_*
// bits), triggers (0 to 255) and sticks (-32768 to 32767) for "ms".
inline void Play(const Json& script) {
  std::vector<Step> steps;
  for (const auto& step : script) {
    steps.push_back({
        .pad = {
            .wButtons = step.value("buttons", WORD{0u}),
            .bLeftTrigger = step.value("left_trigger", BYTE{0u}),
            .bRightTrigger = step.value("right_trigger", BYTE{0u}),
            .sThumbLX = step.value("left_x", SHORT{0}),
            .sThumbLY = step.value("left_y", SHORT{0}),
            .sThumbRX = step.value("right_x", SHORT{0}),
            .sThumbRY = step.value("right_y", SHORT{0}),
        },
        .length = std::chrono::milliseconds(std::clamp(step.at("ms").get<int>(), 1, 60000)),
    });
  }
  const std::lock_guard lock(state.mutex);
  if (!state.installed) {
    auto* module = GetModuleHandleW(L"XINPUT1_3.dll");
    if (module == nullptr) throw std::runtime_error("The game has not loaded XINPUT1_3.dll");
    original_get_state = reinterpret_cast<GetState>(GetProcAddress(module, "XInputGetState"));
    original_get_state_ex = reinterpret_cast<GetState>(GetProcAddress(module, MAKEINTRESOURCEA(GET_STATE_EX_ORDINAL)));
    original_get_capabilities = reinterpret_cast<GetCapabilities>(GetProcAddress(module, "XInputGetCapabilities"));
    if (original_get_state == nullptr || original_get_state_ex == nullptr || original_get_capabilities == nullptr) {
      throw std::runtime_error("XINPUT1_3.dll lacks a function the controller answers");
    }
    HMODULE pinned = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(&HookGetState), &pinned)
        == FALSE) {
      throw std::runtime_error("The probe could not pin itself for the controller hook");
    }
    renodx::utils::detour::Install(std::vector{
        renodx::utils::detour::Function{&original_get_state, HookGetState},
        renodx::utils::detour::Function{&original_get_state_ex, HookGetStateEx},
        renodx::utils::detour::Function{&original_get_capabilities, HookGetCapabilities},
    });
    state.installed = true;
  }
  state.steps = std::move(steps);
  state.start = std::chrono::steady_clock::now();
}

inline Json Status() {
  const std::lock_guard lock(state.mutex);
  return {{"installed", state.installed}, {"reads", state.reads}};
}

}  // namespace mgsv_probe::gamepad
