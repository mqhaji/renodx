// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_NATIVE_OWNERSHIP_HPP_
#define MGSV_LIGHTING_PROBE_NATIVE_OWNERSHIP_HPP_
#include "../mgsv/engine/views.hpp"

namespace mgsv_probe::native_ownership {
using mgsv::engine::views::Branch;
using mgsv::engine::views::Event;
using mgsv::engine::views::GetScope;
using mgsv::engine::views::installation_status;
using mgsv::engine::views::Kind;
using mgsv::engine::views::KIND_NAMES;
using mgsv::engine::views::MAX_RECORDS;
using mgsv::engine::views::Owner;
using mgsv::engine::views::Renderer;
using mgsv::engine::views::SetObserver;
using mgsv::engine::views::SetPresentation;
using mgsv::engine::views::shared;
inline constexpr size_t MAX_EVENTS = 131072u;
struct Work {
  Owner owner;
  uint64_t node = 0u;
  uint64_t draws = 0u;
  uint64_t dispatches = 0u;
};

struct Recording {
  uint64_t serial = 0u;
  uintptr_t context = 0u;
  uint64_t list = 0u;
  bool node_known = false;
  bool finished = false;
  std::vector<Work> work;
};

// Copied native inputs for a bounded projection audit. Matrices keep their
// native memory order. The ownership report joins these to recorded GPU work.
struct ProjectionRecord {
  const char* stage = "";
  Owner owner;
  uint64_t sequence = 0u;
  uint64_t node = 0u;
  uint32_t thread = 0u;
  uintptr_t packet = 0u;
  uint32_t shape = 0u;
  uint32_t count = 0u;
  std::array<float, 16> projection = {};
  std::array<float, 16> view = {};
  std::array<float, 16> derived_projection = {};
  std::array<float, 16> derived_view = {};
  std::array<float, 72> vertices = {};
  std::array<float, 2> depth_bounds = {};
};

// These links are copied just before the renderer walks the native tree.
// The handle is the game's list wrapper. D3D11 reports a separate list ID.
struct TreeNode {
  uintptr_t address = 0u;
  uintptr_t sibling = 0u;
  uintptr_t child = 0u;
  uintptr_t handle = 0u;
  uint32_t flags = 0u;
};

struct CommandTree {
  uint64_t sequence = 0u;
  uint32_t thread = 0u;
  uintptr_t root = 0u;
  bool complete = false;
  std::vector<TreeNode> nodes;
};

struct TreeSubmission {
  uint64_t sequence = 0u;
  uint64_t tree = 0u;
  uintptr_t handle = 0u;
  uint64_t list = 0u;
};

struct TreeScope {
  uint64_t capture = 0u;
  uint64_t tree = 0u;
  uintptr_t handle = 0u;
};

static thread_local TreeScope tree_scope;

struct Session {
  // The maps below participate in one capture transaction and use this lock.
  // No native function or COM call is made while it is held.
  std::shared_mutex mutex;
  uint64_t id = 0u;
  uint64_t next_id = 0u;
  uint64_t dropped_events = 0u;
  uint64_t missing_workers = 0u;
  uint64_t unknown_executions = 0u;
  uint64_t unknown_work = 0u;
  uint64_t matrix_mismatches = 0u;
  uint64_t failed_finishes = 0u;
  uint64_t identity_failures = 0u;
  uint64_t immediate_work = 0u;
  uint64_t presentation_checks = 0u;
  uint64_t presentation_matches = 0u;
  uint64_t dof_invocations = 0u;
  uint64_t dof_view_matches = 0u;
  size_t tree_nodes = 0u;
  std::atomic<bool> failed = false;
  bool closed = false;
  std::vector<Event> events;
  std::vector<Recording> recordings;
  std::vector<ProjectionRecord> projections;
  std::vector<CommandTree> command_trees;
  std::vector<TreeSubmission> tree_submissions;
  renodx::utils::data::ParallelFlatHashMap<uintptr_t, Branch> branches;
  renodx::utils::data::ParallelFlatHashMap<uintptr_t, Renderer> renders;
  renodx::utils::data::ParallelFlatHashMap<uintptr_t, size_t> contexts;
  renodx::utils::data::ParallelFlatHashMap<uint64_t, size_t> lists;
  Microsoft::WRL::ComPtr<IDXGISwapChain> presentation;
};

static std::atomic<std::shared_ptr<Session>> current;
static std::atomic<uint64_t> next_capture = 1u;

// A diagnostic allocation failure must leave the game's original call intact.
// The probe retains the failed session and reports its incomplete coverage.
template <typename Callback>
inline void Observe(const std::shared_ptr<Session>& session, Callback&& callback) noexcept {
  if (session == nullptr || session->failed.load(std::memory_order_relaxed)) return;
  try {
    callback();
  } catch (...) {
    session->failed.store(true, std::memory_order_relaxed);
  }
}

// Called with the session lock held. Exhaustion stops detailed recording while
// keeping native rendering and explicit omission counters intact.
inline void Append(Session* session, Event event) {
  if (session->closed) return;
  if (session->events.size() >= MAX_EVENTS) {
    ++session->dropped_events;
    return;
  }
  event.sequence = ++session->next_id;
  event.thread = GetCurrentThreadId();
  session->events.push_back(event);
}

inline Recording* GetRecording(Session* session, uintptr_t context) {
  const auto found = session->contexts.find(context);
  if (found != session->contexts.end()) return &session->recordings[found->second];
  if (session->recordings.size() >= MAX_RECORDS) {
    ++session->dropped_events;
    return nullptr;
  }
  session->contexts.emplace(context, session->recordings.size());
  session->recordings.push_back({.serial = ++session->next_id, .context = context});
  return &session->recordings.back();
}

inline void OnNativeEvent(const Event& event) {
  const auto session = current.load(std::memory_order_relaxed);
  Observe(session, [&] {
    const std::unique_lock lock(session->mutex);
    if (session->closed) return;
    if (event.kind == Kind::BRANCH || event.kind == Kind::WORKER_BRANCH) {
      if (event.branch != nullptr) session->branches.insert_or_assign(event.subject, *event.branch);
    } else if (event.kind == Kind::WORKER) {
      if (event.result == 1) ++session->missing_workers;
      if (event.result == 2) ++session->matrix_mismatches;
    } else if (event.kind == Kind::PRESENTATION) {
      ++session->presentation_checks;
      if (event.owner.presentation_matches) ++session->presentation_matches;
    } else if (event.kind == Kind::DOF) {
      ++session->dof_invocations;
      if (event.result == 1) {
        ++session->dof_view_matches;
      }
    } else if (event.kind == Kind::MEMBERSHIP) {
      session->renders.insert_or_assign(event.subject, Renderer{.serial = event.owner.render_id, .membership = event.owner.membership, .views = {event.members.begin(), event.members.end()}});
    }
    auto copied = event;
    copied.branch = nullptr;
    copied.members = {};
    Append(session.get(), copied);
  });
}

inline std::shared_ptr<Session> Start(IDXGISwapChain* presentation) {
  auto session = std::make_shared<Session>();
  session->id = next_capture.fetch_add(1u, std::memory_order_relaxed);
  session->presentation = presentation;
  session->events.reserve(4096u);
  session->recordings.reserve(256u);
  std::shared_ptr<Session> expected;
  if (!current.compare_exchange_strong(expected, session)) return nullptr;
  SetPresentation(presentation);
  if (!SetObserver(nullptr, OnNativeEvent)) {
    current.store(nullptr);
    return nullptr;
  }
  return session;
}

// Closing under the same lock used by callbacks makes a stopped report stable,
// including when a worker still holds its own shared_ptr to the session.
inline std::shared_ptr<Session> Stop() {
  SetObserver(OnNativeEvent, nullptr);
  auto session = current.exchange(nullptr);
  if (session != nullptr) {
    const std::unique_lock lock(session->mutex);
    session->closed = true;
  }
  return session;
}

inline void WorkRecorded(ID3D11DeviceContext* context, bool dispatch) {
  const auto session = current.load(std::memory_order_relaxed);
  if (session == nullptr) return;
  Observe(session, [&] {
    const bool immediate = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    const std::unique_lock lock(session->mutex);
    if (session->closed) return;
    if (immediate) {
      ++session->immediate_work;
      return;
    }
    auto* recording = GetRecording(session.get(), reinterpret_cast<uintptr_t>(context));
    if (recording == nullptr) return;
    const auto scope = GetScope();
    const auto& selected = scope.owner;
    const auto selected_node = scope.node;
    recording->node_known = recording->node_known || selected_node != 0u;
    if (selected.render_id == 0u) {
      ++session->unknown_work;
    }
    if (recording->work.empty() || recording->work.back().owner != selected || recording->work.back().node != selected_node) {
      if (recording->work.size() >= MAX_RECORDS) {
        ++session->dropped_events;
        return;
      }
      recording->work.push_back({.owner = selected, .node = selected_node});
    }
    auto& work = recording->work.back();
    if (dispatch) {
      ++work.dispatches;
    } else {
      ++work.draws;
    }
  });
}

inline void Finished(ID3D11DeviceContext* context, HRESULT status, uint64_t list_id, bool restore) {
  // A successful Finish seals this stream. A failed Finish leaves it open.
  // List identities come from copied COM private data, so pointer reuse is safe.
  const auto session = current.load(std::memory_order_relaxed);
  if (session == nullptr) return;
  Observe(session, [&] {
    const auto address = reinterpret_cast<uintptr_t>(context);
    const std::unique_lock lock(session->mutex);
    if (session->closed) return;
    auto* recording = GetRecording(session.get(), address);
    if (recording == nullptr) return;
    const auto selected = (GetScope().owner);
    Append(session.get(), {.kind = Kind::FINISH, .owner = selected, .subject = address, .node = GetScope().node, .recording = recording->serial, .list = list_id, .result = status, .restore = restore});
    if (FAILED(status)) {
      ++session->failed_finishes;
      return;
    }
    recording->finished = true;
    recording->list = list_id;
    if (list_id != 0u) {
      session->lists.insert_or_assign(list_id, session->contexts.at(address));
    } else {
      ++session->identity_failures;
    }
    session->contexts.erase(address);
  });
}

inline void Executed(ID3D11DeviceContext* context, uint64_t list_id, bool restore) {
  const auto session = current.load(std::memory_order_relaxed);
  if (session == nullptr) return;
  Observe(session, [&] {
    const bool immediate = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    const auto address = reinterpret_cast<uintptr_t>(context);
    const std::unique_lock lock(session->mutex);
    if (session->closed) return;
    const auto found = session->lists.find(list_id);
    const uint64_t recording = (found != session->lists.end() ? session->recordings[found->second].serial : 0u);
    const auto previous_sequence = session->next_id;
    Append(session.get(), {.kind = (immediate ? Kind::EXECUTE : Kind::MERGE), .subject = address, .recording = recording, .list = list_id, .restore = restore});
    if (immediate && session->next_id != previous_sequence && tree_scope.capture == session->id
        && tree_scope.tree != 0u && tree_scope.handle != 0u) {
      session->tree_submissions.push_back({.sequence = session->next_id, .tree = tree_scope.tree, .handle = tree_scope.handle, .list = list_id});
    }
    if (found == session->lists.end()) {
      ++session->unknown_executions;
      return;
    }
    if (!immediate) {
      // A source list can execute again. Copy its immutable work into this stream.
      const size_t source = found->second;
      if (auto* destination = GetRecording(session.get(), address); destination != nullptr) {
        const auto& work = session->recordings[source].work;
        destination->node_known = destination->node_known || session->recordings[source].node_known;
        if (destination->work.size() + work.size() <= MAX_RECORDS) {
          destination->work.insert(destination->work.end(), work.begin(), work.end());
        } else {
          ++session->dropped_events;
        }
      }
    }
  });
}

}  // namespace mgsv_probe::native_ownership
#endif  // MGSV_LIGHTING_PROBE_NATIVE_OWNERSHIP_HPP_
