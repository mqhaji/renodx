// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_OWNERSHIP_HPP_
#define MGSV_LIGHTING_PROBE_OWNERSHIP_HPP_

#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>

#include <include/reshade.hpp>
#include <nlohmann/json.hpp>

#include "command_tree.hpp"
#include "native_ownership.hpp"
#include "plugin_scope.hpp"
#include "projection_capture.hpp"

namespace mgsv_probe::ownership {

namespace native = mgsv_probe::native_ownership;
using Json = nlohmann::json;

struct State {
  std::shared_mutex mutex;
  uintptr_t presentation = 0u;
  std::shared_ptr<native::Session> session;
  std::filesystem::path directory;
  Json provenance;
  std::string status = "Idle";
  uint32_t frame = 0u;
  uint32_t frames = 0u;
  bool active = false;
};
static State state;

inline Json DescribeOwner(const native::Owner& owner) {
  Json result;
  result["generation"] = owner.generation;
  result["renderer_id"] = owner.render_id;
  result["viewport_id"] = owner.view_id;
  result["scene"] = owner.scene;
  result["presentation_scene"] = owner.presentation_scene;
  result["membership"] = owner.membership;
  result["backend"] = owner.backend;
  result["renderer"] = owner.renderer;
  result["render_info"] = owner.render_info;
  result["viewport"] = owner.viewport;
  result["camera"] = owner.camera;
  result["render_size"] = owner.render_size;
  result["view_rectangle"] = owner.rectangle;
  result["main_view"] = owner.main_view;
  result["active_member"] = owner.active_member;
  result["presentation_matches"] = owner.presentation_matches;
  result["presentation_unwrapped"] = owner.presentation_unwrapped;
  result["presentation_by_buffer"] = owner.presentation_by_buffer;
  return result;
}

inline Json Status() {
  const std::shared_lock lock(state.mutex);
  const bool supported = native::shared.data != nullptr && native::shared.data->read.load(std::memory_order_acquire) != nullptr;
  return {{"supported", supported}, {"tracking_healthy", supported && native::shared.data->healthy != nullptr && native::shared.data->healthy()}, {"hooks", supported ? "Native ownership hooks ready" : "Native ownership hooks unavailable"}, {"tree_hooks", command_tree::ReadStatus()}, {"plugin_hooks", plugin_scope::ReadStatus()}, {"plugin_timing", plugin_scope::TimingStatus()}, {"active", state.active}, {"status", state.status}, {"frame", state.frame}, {"frames", state.frames}, {"path", state.directory.string()}};
}

inline bool Request(const Json& command, const std::filesystem::path& root) {
  const std::unique_lock lock(state.mutex);
  const bool supported = native::shared.data != nullptr && native::shared.data->read.load(std::memory_order_acquire) != nullptr;
  if (state.active) return false;
  if (!supported) throw std::runtime_error(native::installation_status);
  if (state.presentation == 0u) throw std::runtime_error("Wait for the game's first presentation before capturing ownership");
  const auto frames = command.value("frames", 3u);
  if (frames == 0u || frames > 30u) throw std::runtime_error("Ownership captures support 1 to 30 frames");
  state.directory = root / (std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
  std::filesystem::create_directories(state.directory);
  state.provenance = command.value("provenance", Json::object());
  state.provenance["label"] = command.value("label", std::string());
  state.session.reset();
  state.frame = 0u;
  state.frames = frames;
  state.active = true;
  state.status = "Recording native ownership and command-list submission";
  return true;
}

inline void Complete(const std::string& reason) {
  // Stop first, then serialize the closed capture. Workers retaining this session
  // see closed under its lock and leave the final report unchanged.
  const std::unique_lock lock(state.mutex);
  if (!state.active) return;
  auto session = native::Stop();
  state.active = false;
  state.status = reason;
  if (session == nullptr) return;
  const std::shared_lock session_lock(session->mutex);
  Json report = {{"capture", session->id}, {"frames", state.frame}, {"requested_frames", state.frames}, {"status", reason}, {"provenance", state.provenance}, {"events", Json::array()}, {"recordings", Json::array()}, {"memberships", Json::array()}, {"capture_failed", session->failed.load()}, {"dropped_events", session->dropped_events}, {"missing_workers", session->missing_workers}, {"unknown_executions", session->unknown_executions}, {"unknown_work", session->unknown_work}, {"matrix_mismatches", session->matrix_mismatches}, {"failed_finishes", session->failed_finishes}, {"identity_failures", session->identity_failures}, {"immediate_work", session->immediate_work}, {"presentation_checks", session->presentation_checks}, {"presentation_matches", session->presentation_matches}, {"dof_invocations", session->dof_invocations}, {"dof_view_matches", session->dof_view_matches}, {"scope", "CPU recording and submission. GPU completion and future output leases require their own evidence."}};
  report["branches_at_stop"] = Json::array();
  report["projections"] = Json::array();
  report["projection_hooks"] = projection_capture::status;
  report["tree_hooks"] = command_tree::ReadStatus();
  // Plugin enter and exit marks share the event sequence, so any build-thread
  // event falls inside the plugins whose marks enclose it on that thread.
  report["plugin_hooks"] = plugin_scope::ReadStatus();
  report["plugins"] = Json::array();
  LARGE_INTEGER frequency = {};
  QueryPerformanceFrequency(&frequency);
  int64_t first_tick = 0;
  for (const auto& mark : plugin_scope::Take(session->id)) {
    if (first_tick == 0) first_tick = mark.tick;
    // Microseconds from the first mark; the inventory's bookkeeping inflates them.
    report["plugins"].push_back({{"kind", mark.enter ? "enter" : "exit"}, {"sequence", mark.sequence}, {"thread", mark.thread}, {"name", mark.name}, {"depth", mark.depth}, {"plugin", mark.plugin}, {"viewport", mark.viewport},
                                 {"time_us", frequency.QuadPart != 0 ? static_cast<double>(mark.tick - first_tick) * 1e6 / static_cast<double>(frequency.QuadPart) : 0.0}});
  }
  report["command_trees"] = Json::array();
  report["tree_submissions"] = Json::array();
  for (const auto& tree : session->command_trees) {
    Json nodes = Json::array();
    for (const auto& node : tree.nodes) {
      nodes.push_back({{"address", node.address}, {"sibling", node.sibling}, {"child", node.child}, {"handle", node.handle}, {"flags", node.flags}});
    }
    report["command_trees"].push_back({{"sequence", tree.sequence}, {"thread", tree.thread}, {"root", tree.root}, {"complete", tree.complete}, {"nodes", std::move(nodes)}});
  }
  for (const auto& submitted : session->tree_submissions) {
    report["tree_submissions"].push_back({{"sequence", submitted.sequence}, {"tree", submitted.tree}, {"handle", submitted.handle}, {"list", submitted.list}});
  }
  for (const auto& record : session->projections) {
    report["projections"].push_back({{"stage", record.stage}, {"sequence", record.sequence}, {"thread", record.thread}, {"owner", DescribeOwner(record.owner)}, {"node", record.node}, {"packet", record.packet}, {"projection", record.projection}, {"view", record.view}, {"derived_projection", record.derived_projection}, {"derived_view", record.derived_view}, {"shape", record.shape}, {"vertex_count", record.count}, {"vertices", record.vertices}, {"depth_bounds", record.depth_bounds}});
  }
  for (const auto& [address, branch] : session->branches) {
    report["branches_at_stop"].push_back({{"subcontext", address}, {"node_address", branch.node_address}, {"node", branch.node.serial}, {"owner", DescribeOwner(branch.node.owner)}, {"target", branch.target}, {"matrices", branch.matrices}});
  }
  for (const auto& event : session->events) {
    report["events"].push_back({{"kind", native::KIND_NAMES[static_cast<size_t>(event.kind)]}, {"sequence", event.sequence}, {"thread", event.thread}, {"owner", DescribeOwner(event.owner)}, {"subject", event.subject}, {"related", event.related}, {"node", event.node}, {"recording", event.recording}, {"list", event.list}, {"result", event.result}, {"restore", event.restore}});
  }
  for (const auto& record : session->recordings) {
    Json work = Json::array();
    for (const auto& group : record.work) {
      work.push_back({{"owner", DescribeOwner(group.owner)}, {"node", group.node}, {"draws", group.draws}, {"dispatches", group.dispatches}});
    }
    report["recordings"].push_back({{"id", record.serial}, {"context", record.context}, {"list", record.list}, {"node_known", record.node_known}, {"finished", record.finished}, {"work", std::move(work)}});
  }
  for (const auto& [address, renderer] : session->renders) {
    report["memberships"].push_back({{"renderer", address}, {"id", renderer.serial}, {"generation", renderer.membership}, {"views", renderer.views}});
  }
  std::ofstream output(state.directory / "ownership.json");
  output << report.dump(2);
  if (!output) throw std::runtime_error("Cannot save the ownership capture");
  state.session.reset();
}

inline void Present(IDXGISwapChain* presentation) {
  bool complete = false;
  bool changed = false;
  {
    const std::unique_lock lock(state.mutex);
    changed = state.active && state.presentation != reinterpret_cast<uintptr_t>(presentation);
    state.presentation = reinterpret_cast<uintptr_t>(presentation);
    if (state.active && !changed) {
      if (state.session == nullptr) {
        state.session = native::Start(presentation);
        if (state.session == nullptr) throw std::runtime_error("Native ownership capture is already active");
      } else {
        complete = ++state.frame >= state.frames;
      }
    }
  }
  if (changed) {
    Complete("Presentation changed during capture");
  } else if (complete) {
    Complete("Capture complete");
  }
}

inline void OnDestroySwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  bool selected = false;
  {
    const std::shared_lock lock(state.mutex);
    selected = state.presentation == swapchain->get_native();
  }
  if (!selected) return;
  try {
    Complete("Presentation resized or was destroyed");
  } catch (const std::exception& error) {
    reshade::log::message(reshade::log::level::warning, error.what());
  }
  const std::unique_lock lock(state.mutex);
  state.presentation = 0u;
  state.session.reset();
}

}  // namespace mgsv_probe::ownership
#endif  // MGSV_LIGHTING_PROBE_OWNERSHIP_HPP_
