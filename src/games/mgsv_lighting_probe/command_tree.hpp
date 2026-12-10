// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_COMMAND_TREE_HPP_
#define MGSV_LIGHTING_PROBE_COMMAND_TREE_HPP_

#include <intrin.h>
#include <libloaderapi.h>
#include <memoryapi.h>
#include <processthreadsapi.h>
#include <winnt.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../utils/detour.hpp"
#include "../mgsv/engine/views.hpp"
#include "native_ownership.hpp"

namespace mgsv_probe::command_tree {

namespace native = native_ownership;
namespace views = mgsv::engine::views;
inline constexpr uintptr_t ROOT_RVA = 0x2C7E70u;
inline constexpr uintptr_t SUBMIT_RVA = 0x19F60A0u;
// Return addresses of the calls made by the root and recursive walkers.
inline constexpr uintptr_t ROOT_CALL_RETURN = 0x24A333u;
inline constexpr std::array<uintptr_t, 3> SUBMIT_CALL_RETURNS = {0x24A365u, 0x248406u, 0x248416u};
inline constexpr uint32_t LIST_READY = 1u;
using GetRoot = uintptr_t(__fastcall*)();
using Submit = uint64_t(__fastcall*)(uintptr_t, uint8_t, uint64_t);
static GetRoot get_root = nullptr;
static Submit submit = nullptr;
static uintptr_t module_base = 0u;
static std::shared_mutex install_mutex;
static std::string status = "Command tree hooks unavailable";
static bool installed = false;

inline uintptr_t __fastcall GetRootHook() {
  const auto root = get_root();
  if (reinterpret_cast<uintptr_t>(_ReturnAddress()) - module_base != ROOT_CALL_RETURN) return root;
  native::tree_scope = {};
  const auto session = native::current.load(std::memory_order_relaxed);
  if (root == 0u || session == nullptr) return root;
  native::Observe(session, [&] {
    // Native workers have finished the tree by this call. Copy its links while
    // the submitter owns them. Views can reuse the same node addresses later.
    struct Links {
      uintptr_t sibling;
      uintptr_t child;
      uintptr_t handle;
      uint32_t flags;
    };
    static_assert(offsetof(Links, flags) == 0x18u);
    native::CommandTree tree{.thread = GetCurrentThreadId(), .root = root};
    std::vector<uintptr_t> pending = {root};
    std::unordered_set<uintptr_t> seen;
    bool links_valid = true;
    while (!pending.empty() && tree.nodes.size() < native::MAX_RECORDS) {
      const auto address = pending.back();
      pending.pop_back();
      Links links = {};
      SIZE_T read = 0u;
      if (!seen.insert(address).second
          || ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &links, sizeof(links), &read) == FALSE  // NOLINT(performance-no-int-to-ptr)
          || read != sizeof(links)) {
        links_valid = false;
        break;
      }
      tree.nodes.push_back({.address = address, .sibling = links.sibling, .child = links.child, .handle = (links.flags & LIST_READY) != 0u ? links.handle : 0u, .flags = links.flags});
      if (links.sibling != 0u) pending.push_back(links.sibling);
      if (links.child != 0u) pending.push_back(links.child);
    }
    tree.complete = links_valid && pending.empty();
    const std::unique_lock lock(session->mutex);
    if (session->closed) return;
    if (session->tree_nodes + tree.nodes.size() > native::MAX_RECORDS) {
      ++session->dropped_events;
      return;
    }
    tree.sequence = ++session->next_id;
    native::tree_scope = {.capture = session->id, .tree = tree.sequence};
    session->tree_nodes += tree.nodes.size();
    session->command_trees.push_back(std::move(tree));
  });
  return root;
}

inline uint64_t __fastcall SubmitHook(uintptr_t handle, uint8_t restore, uint64_t flags) {
  if (native::tree_scope.tree == 0u || native::current.load(std::memory_order_relaxed) == nullptr) {
    return submit(handle, restore, flags);
  }
  const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - module_base;
  struct RestoreScope {
    native::TreeScope previous = native::tree_scope;
    ~RestoreScope() { native::tree_scope = previous; }
  };
  const RestoreScope scope;
  native::tree_scope.handle = (std::ranges::find(SUBMIT_CALL_RETURNS, caller) != SUBMIT_CALL_RETURNS.end() ? handle : 0u);
  // The D3D11 interceptor records each list issued by this call, including
  // the native prefix and remainder when the addon inserts work between them.
  return submit(handle, restore, flags);
}

inline bool Install() {
  const std::unique_lock lock(install_mutex);
  if (installed) return true;
  const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  if (base == nullptr) return false;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  constexpr std::array<uint8_t, 16> root_bytes = {0x8b, 0x05, 0x9a, 0x53, 0x8d, 0x02, 0x48, 0x8d, 0x0d, 0x9b, 0x53, 0x8d, 0x02, 0x48, 0x8b, 0x04};
  constexpr std::array<uint8_t, 16> submit_bytes = {0x48, 0x89, 0x5c, 0x24, 0x18, 0x48, 0x89, 0x6c, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xec, 0x20};
  if (pe->FileHeader.TimeDateStamp != mgsv::engine::IMAGE_TIMESTAMP || pe->OptionalHeader.SizeOfImage != mgsv::engine::IMAGE_SIZE
      || std::memcmp(base + ROOT_RVA, root_bytes.data(), root_bytes.size()) != 0
      || std::memcmp(base + SUBMIT_RVA, submit_bytes.data(), submit_bytes.size()) != 0) {
    status = "Command tree layout could not be verified";
    return false;
  }
  HMODULE pinned = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&Install), &pinned)
      == FALSE) return false;
  module_base = reinterpret_cast<uintptr_t>(base);
  get_root = reinterpret_cast<GetRoot>(module_base + ROOT_RVA);  // NOLINT(performance-no-int-to-ptr)
  submit = reinterpret_cast<Submit>(module_base + SUBMIT_RVA);  // NOLINT(performance-no-int-to-ptr)
  const std::vector<renodx::utils::detour::Function> hooks = {{&get_root, GetRootHook}, {&submit, SubmitHook}};
  try {
    renodx::utils::detour::Install(hooks);
    installed = true;
    status = "Command tree hooks ready";
    return true;
  } catch (const std::exception& error) {
    status = error.what();
    return false;
  }
}

inline std::string ReadStatus() {
  const std::shared_lock lock(install_mutex);
  return status;
}

}  // namespace mgsv_probe::command_tree
#endif
