#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "../../utils/detour.hpp"

// Runs Lua chunks on the game's script state, for reproducible test spots
// (warp, clock, weather). A chunk is queued from the control and runs at the
// next lua_pcall the game makes on the state that defines TppPlayer, before
// that call; its first result (or error) is kept for Status. The game's Lua
// (5.1) functions are found at fixed addresses of the current executable and
// checked against their first bytes before anything is hooked. The hook stays
// until the game exits: the probe pins itself when it installs it.
namespace mgsv_probe::game_lua {

using Json = nlohmann::json;

struct LuaState;
using Pcall = int (*)(LuaState*, int, int, int);
using GetField = void (*)(LuaState*, int, const char*);
using GetTop = int (*)(LuaState*);
using SetTop = void (*)(LuaState*, int);
using Type = int (*)(LuaState*, int);
using ToLString = const char* (*)(LuaState*, int, size_t*);
using LoadString = int (*)(LuaState*, const char*);

inline constexpr int GLOBALS_INDEX = -10002;
inline constexpr int TYPE_TABLE = 5;

struct Entry {
  uintptr_t rva;
  std::array<uint8_t, 10> prologue;
};

// RVAs and first bytes in mgsvtpp.exe (timestamp 0x6A4CB898).
inline constexpr Entry PCALL = {0x1A116C0, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x40}};
inline constexpr Entry GET_FIELD = {0x1A111E0, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30}};
inline constexpr Entry GET_TOP = {0x1A112E0, {0x48, 0x8B, 0x41, 0x10, 0x48, 0x2B, 0x41, 0x18, 0x48, 0xC1}};
inline constexpr Entry SET_TOP = {0x1A11F70, {0x85, 0xD2, 0x78, 0x42, 0x4C, 0x63, 0xC2, 0x48, 0x8B, 0x51}};
inline constexpr Entry TYPE = {0x1A12300, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x97, 0x13, 0x00, 0x00, 0x48}};
inline constexpr Entry TO_LSTRING = {0x1A12150, {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10}};
inline constexpr Entry LOAD_STRING = {0x1A17B30, {0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x54, 0x24, 0x20, 0x48}};

struct State {
  std::mutex mutex;
  bool installed = false;
  std::string pending;
  uint32_t queued = 0u;
  uint32_t completed = 0u;
  bool ok = false;
  std::string result;
};

inline State state;
inline Pcall original_pcall = nullptr;
inline GetField get_field = nullptr;
inline GetTop get_top = nullptr;
inline SetTop set_top = nullptr;
inline Type type = nullptr;
inline ToLString to_lstring = nullptr;
inline LoadString load_string = nullptr;

inline int HookPcall(LuaState* lua, int arguments, int results, int handler) {
  std::string chunk;
  {
    const std::lock_guard lock(state.mutex);
    if (!state.pending.empty()) {
      const int top = get_top(lua);
      get_field(lua, GLOBALS_INDEX, "TppPlayer");
      if (type(lua, -1) == TYPE_TABLE) chunk = std::exchange(state.pending, {});
      set_top(lua, top);
    }
  }
  if (!chunk.empty()) {
    const int top = get_top(lua);
    const bool ok = load_string(lua, chunk.c_str()) == 0 && original_pcall(lua, 0, 1, 0) == 0;
    size_t length = 0u;
    const char* text = to_lstring(lua, -1, &length);
    const std::lock_guard lock(state.mutex);
    state.ok = ok;
    state.result = text != nullptr ? std::string(text, length) : std::string("nil");
    ++state.completed;
    set_top(lua, top);
  }
  return original_pcall(lua, arguments, results, handler);
}

// Queues a chunk; Status reports its result once the game has run it.
inline void Queue(const std::string& chunk) {
  const std::lock_guard lock(state.mutex);
  if (!state.installed) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    for (const auto* entry : {&PCALL, &GET_FIELD, &GET_TOP, &SET_TOP, &TYPE, &TO_LSTRING, &LOAD_STRING}) {
      if (std::memcmp(base + entry->rva, entry->prologue.data(), entry->prologue.size()) != 0) {
        throw std::runtime_error("The game's Lua functions are not at the expected addresses; this executable differs");
      }
    }
    original_pcall = reinterpret_cast<Pcall>(base + PCALL.rva);
    get_field = reinterpret_cast<GetField>(base + GET_FIELD.rva);
    get_top = reinterpret_cast<GetTop>(base + GET_TOP.rva);
    set_top = reinterpret_cast<SetTop>(base + SET_TOP.rva);
    type = reinterpret_cast<Type>(base + TYPE.rva);
    to_lstring = reinterpret_cast<ToLString>(base + TO_LSTRING.rva);
    load_string = reinterpret_cast<LoadString>(base + LOAD_STRING.rva);
    HMODULE pinned = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(&HookPcall), &pinned)
        == FALSE) {
      throw std::runtime_error("The probe could not pin itself for the Lua hook");
    }
    renodx::utils::detour::Install(std::vector{renodx::utils::detour::Function{&original_pcall, HookPcall}});
    state.installed = true;
  }
  if (!state.pending.empty()) throw std::runtime_error("A Lua chunk is still waiting to run");
  state.pending = chunk;
  ++state.queued;
}

inline Json Status() {
  const std::lock_guard lock(state.mutex);
  return {{"installed", state.installed}, {"queued", state.queued}, {"completed", state.completed}, {"ok", state.ok}, {"result", state.result}};
}

}  // namespace mgsv_probe::game_lua
