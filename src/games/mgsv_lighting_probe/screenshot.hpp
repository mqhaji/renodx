#pragma once

#include <atomic>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include <nlohmann/json.hpp>

// Saves the presented frame, HUD and menus included, through ReShade's
// screenshot copy, so game state can be checked without the window in front.
// The back buffer's bytes go to <path>.bin unconverted, with <path>.json
// giving size, format and color space.
namespace mgsv_probe::screenshot {

using Json = nlohmann::json;

inline constexpr uint32_t NOT_SEEN = UINT32_MAX;

struct State {
  std::mutex mutex;
  std::atomic<bool> requested = false;
  // The effect runtime has no color space query; the swapchain's arrives
  // with the present event, in either order with the runtime's.
  std::atomic<uint32_t> color_space = NOT_SEEN;
  std::filesystem::path pending;
  std::filesystem::path saved;
  std::string error;
  uint64_t taken = 0u;
};

inline State state;

inline void Request(const std::filesystem::path& path) {
  const std::lock_guard lock(state.mutex);
  if (state.requested.load(std::memory_order_relaxed)) throw std::runtime_error("A screenshot is still waiting for the next frame");
  state.pending = path;
  state.color_space.store(NOT_SEEN, std::memory_order_relaxed);
  state.requested.store(true, std::memory_order_release);
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* swapchain, const reshade::api::rect* /*source*/,
                      const reshade::api::rect* /*dest*/, uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (!state.requested.load(std::memory_order_acquire)) return;
  state.color_space.store(static_cast<uint32_t>(swapchain->get_color_space()), std::memory_order_release);
}

inline void OnReshadePresent(reshade::api::effect_runtime* runtime) {
  if (!state.requested.load(std::memory_order_acquire) || state.color_space.load(std::memory_order_acquire) == NOT_SEEN) return;
  const std::lock_guard lock(state.mutex);
  state.requested.store(false, std::memory_order_relaxed);
  state.error.clear();
  try {
    uint32_t width = 0u;
    uint32_t height = 0u;
    runtime->get_screenshot_width_and_height(&width, &height);
    const auto desc = runtime->get_device()->get_resource_desc(runtime->get_back_buffer(runtime->get_current_back_buffer_index()));
    const auto format = reshade::api::format_to_default_typed(desc.texture.format);
    const uint32_t row_bytes = reshade::api::format_row_pitch(format, width);
    if (row_bytes == 0u || height == 0u) throw std::runtime_error("The back buffer format has no per-pixel size");
    std::vector<uint8_t> pixels(static_cast<size_t>(row_bytes) * height);
    if (!runtime->capture_screenshot(pixels.data())) throw std::runtime_error("ReShade could not copy the back buffer");
    std::filesystem::create_directories(state.pending.parent_path());
    std::ofstream(std::filesystem::path(state.pending).replace_extension(".bin"), std::ios::binary).write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    std::ofstream(std::filesystem::path(state.pending).replace_extension(".json"))
        << Json{{"width", width}, {"height", height}, {"format", static_cast<uint32_t>(format)}, {"color_space", state.color_space.load(std::memory_order_relaxed)}}.dump();
    state.saved = state.pending;
    ++state.taken;
  } catch (const std::exception& error) {
    state.error = error.what();
    ++state.taken;
  }
}

inline Json Status() {
  const std::lock_guard lock(state.mutex);
  return {{"taken", state.taken}, {"path", state.saved.string()}, {"error", state.error}};
}

}  // namespace mgsv_probe::screenshot
