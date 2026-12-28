// SPDX-License-Identifier: MIT
// Local diagnostic code. Keep this directory out of commits.
#ifndef MGSV_LIGHTING_PROBE_SCENE_CENSUS_HPP_
#define MGSV_LIGHTING_PROBE_SCENE_CENSUS_HPP_

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "../../utils/detour.hpp"
#include "../mgsv/engine/build.hpp"
#include "stability.hpp"

// Counts and describes the engine's scene objects once per built frame, without
// changing anything. EndBuildRenderingWin::Do posts the semaphore that keeps
// objects on their type lists, after the model setup jobs have written the
// frame's bones, so the lists are read as it is entered.
namespace mgsv_probe::scene_census {

using Json = nlohmann::json;

inline constexpr uintptr_t END_BUILD_RVA = 0x311D70u;
inline constexpr std::array<uint8_t, 12> END_BUILD_BYTES = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x54, 0x24, 0x38, 0x48, 0x8D, 0x0D};
// The first scene, whose first field is the next one.
inline constexpr uintptr_t SCENE_TOP_RVA = 0x2B73298u;
inline constexpr uintptr_t FRAME_INDEX_RVA = 0x2C6C7BCu;
inline constexpr uintptr_t MODEL_RESOURCES_RVA = 0x2B743A0u;
inline constexpr uintptr_t TERRAIN_HOLES_RVA = 0x2B77060u;

// The scene's lists, by the global that holds each type's number.
enum List : uint8_t { MODELS,
                      MODEL_ARRAYS,
                      LIGHTS,
                      CLONES,
                      CLONE_DECALS,
                      CLONE_STREAMS,
                      TERRAIN,
                      TERRAIN_2,
                      TERRAIN_DEPTH,
                      TEXTURE_REQUESTS,
                      OCCLUDERS,
                      AMBIENT_LIGHTS,
                      SKY_AMBIENT_LIGHTS,
                      LIST_COUNT };
inline constexpr std::array<std::pair<const char*, uintptr_t>, LIST_COUNT> LISTS = {{
    {"models", 0x29E51B4u},
    {"model_arrays", 0x29E5B7Cu},
    {"lights", 0x29E6230u},
    {"clones", 0x29FED14u},
    {"clone_decals", 0x29FED18u},
    {"clone_streams", 0x29FED38u},
    {"terrain", 0x29E5614u},
    {"terrain_2", 0x29E5618u},
    {"terrain_depth", 0x29E5654u},
    {"texture_requests", 0x29E55F4u},
    {"occluders", 0x2B75D60u},
    {"ambient_lights", 0x29E55B4u},
    {"sky_ambient_lights", 0x29E55B8u},
}};

inline constexpr uint32_t MAX_FRAMES = 600u;
inline constexpr uint32_t MAX_OBJECTS = 65536u;
// Model +0x1ac: the model has not moved since its bones were last written.
inline constexpr uint32_t MODEL_SETTLED = 0x8u;
// CloneDataStream +0x80: the transform mode only tree streams use. Some tree
// streams do without it, so the tree counts are a lower bound.
inline constexpr uint32_t TREE_TRANSFORM = 3u;
inline constexpr size_t BONE_BYTES = 0x30u;
inline constexpr size_t PALETTE_BUDGET = size_t{64u} << 20u;

struct State {
  std::mutex mutex;
  bool installed = false;
  uint32_t frames = 0u;
  uint32_t presents = 0u;
  // The stability capture's frame between the same two Presents, to match its draws.
  uint32_t capture_frame = 0u;
  uint32_t failed_reads = 0u;
  bool palettes = false;
  Json records;
  Json detail;
  std::vector<uint8_t> palette_bytes;
  std::filesystem::path directory;
  std::string status = "Idle";
  std::string path;
};
static State state;
static std::atomic<bool> active = false;
using EndBuild = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t);
static EndBuild end_build = nullptr;

// Game code can free what a stale pointer names, so every read may fail.
inline bool Read(uintptr_t address, void* output, size_t bytes) {
  SIZE_T read = 0u;
  if (address != 0u && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), output, bytes, &read) != FALSE && read == bytes) return true;  // NOLINT(performance-no-int-to-ptr)
  ++state.failed_reads;
  return false;
}

template <typename T>
inline T Read(uintptr_t address) {
  T value = {};
  Read(address, &value, sizeof(value));
  return value;
}

template <typename T>
inline T Field(std::span<const uint8_t> object, size_t offset) {
  T value = {};
  std::memcpy(&value, object.data() + offset, sizeof(value));
  return value;
}

template <size_t COUNT>
inline std::array<float, COUNT> Floats(std::span<const uint8_t> object, size_t offset) {
  return Field<std::array<float, COUNT>>(object, offset);
}

inline std::string Hex(uint64_t value) { return std::format("{:#x}", value); }

// Calls visit(address, object) with the first BYTES of every object on a list
// and returns how many there were.
template <size_t BYTES, typename Visit>
inline uint32_t VisitList(uintptr_t list, const Visit& visit) {
  uint32_t count = 0u;
  std::array<uint8_t, BYTES> object = {};
  for (auto address = Read<uintptr_t>(list); address != 0u && count < MAX_OBJECTS; address = Field<uintptr_t>(object, 0x18u)) {
    if (!Read(address, object.data(), object.size())) break;
    visit(address, std::span<const uint8_t>(object));
    ++count;
  }
  return count;
}

// The model files in memory: what a handle and a file's data name.
struct ModelFiles {
  struct File {
    uint64_t path_hash = 0u;
    uintptr_t data = 0u;
  };
  std::vector<File> files;
  std::unordered_map<uintptr_t, uint32_t> by_data;

  explicit ModelFiles(uintptr_t base) {
    const auto manager = Read<uintptr_t>(base + MODEL_RESOURCES_RVA);
    const auto slots = Read<uintptr_t>(manager + 0x8u);
    const uint32_t capacity = std::min(Read<uint32_t>(manager + 0x10u), 0x8000u);
    std::vector<uint8_t> bytes(size_t{capacity} * 0x40u);
    if (bytes.empty() || !Read(slots, bytes.data(), bytes.size())) return;
    files.resize(capacity);
    for (uint32_t index = 0u; index < capacity; ++index) {
      const auto slot = std::span<const uint8_t>(bytes).subspan(size_t{index} * 0x40u, 0x40u);
      files[index] = {.path_hash = Field<uint64_t>(slot, 0x8u), .data = Field<uintptr_t>(slot, 0x30u)};
      if (files[index].data != 0u) by_data.emplace(files[index].data, index);
    }
  }

  [[nodiscard]] std::string PathHash(uint32_t handle) const {
    const uint32_t index = handle >> 17u;
    return (handle & 0x7Fu) == 3u && index < files.size() ? Hex(files[index].path_hash) : std::string();
  }
};

inline Json DescribeModel(uintptr_t address, std::span<const uint8_t> model, const ModelFiles& files) {
  std::array<uint8_t, 0xC8> draw = {};
  Read(Field<uintptr_t>(model, 0x188u), draw.data(), draw.size());
  return {{"object", Hex(address)}, {"file", files.PathHash(Field<uint32_t>(model, 0x1B4u))}, {"world", Floats<16>(model, 0x40u)}, {"bounds", Floats<8>(model, 0x80u)}, {"bones", Field<uint16_t>(model, 0xF8u)}, {"bone_flags", Field<uint8_t>(model, 0xFAu)}, {"hidden_views", Field<uint32_t>(model, 0x1A4u)}, {"view_groups", Field<uint32_t>(model, 0x1A8u)}, {"flags", Field<uint32_t>(model, 0x1ACu)}, {"mesh_groups", Field<uint16_t>(model, 0x1E8u)}, {"slot", Field<uint8_t>(draw, 0xC3u)}, {"previous_slot", Field<uint8_t>(draw, 0xC4u)}, {"slots", Field<uint8_t>(draw, 0xC5u)}, {"levels", Field<uint8_t>(draw, 0xC2u)}};
}

struct Totals {
  std::array<uint32_t, LIST_COUNT> objects = {};
  uint32_t scenes = 0u;
  uint32_t skinned = 0u;
  uint32_t skinned_moving = 0u;
  uint32_t models_hidden = 0u;
  uint32_t array_instances = 0u;
  uint32_t array_skipped = 0u;
  uint32_t array_faded = 0u;
  uint32_t stream_instances = 0u;
  uint32_t stream_hidden = 0u;
  uint32_t tree_streams = 0u;
  uint32_t tree_streams_hidden = 0u;
  uint32_t tree_instances = 0u;
  uint32_t tree_instances_hidden = 0u;
};

// Keeps the bones that a moving model's draws should upload this frame.
inline void KeepPalette(uintptr_t address, std::span<const uint8_t> model, Json* palettes) {
  const auto draw = Field<uintptr_t>(model, 0x188u);
  const auto slot = Read<uint8_t>(draw + 0xC3u);
  const size_t bytes = Field<uint16_t>(model, 0xF8u) * BONE_BYTES;
  const size_t offset = state.palette_bytes.size();
  if (draw == 0u || offset + bytes > PALETTE_BUDGET) return;
  state.palette_bytes.resize(offset + bytes);
  if (!Read(Read<uintptr_t>(draw + 0x78u + (size_t{slot} * 8u)), state.palette_bytes.data() + offset, bytes)) {
    state.palette_bytes.resize(offset);
    return;
  }
  palettes->push_back({{"object", Hex(address)}, {"slot", slot}, {"offset", offset}, {"bones", bytes / BONE_BYTES}, {"world", Floats<16>(model, 0x40u)}});
}

inline void VisitScene(uintptr_t base, uintptr_t lists, const ModelFiles* files, Totals* totals, Json* detail, Json* palettes) {
  const auto list_of = [&](List list) {
    const auto number = Read<uint32_t>(base + LISTS[list].second);
    return number == 0u ? 0u : Read<uintptr_t>(lists + ((number - 1u) * 8u));
  };
  totals->objects[MODELS] += VisitList<0x1F0>(list_of(MODELS), [&](uintptr_t address, std::span<const uint8_t> model) {
    const auto flags = Field<uint32_t>(model, 0x1ACu);
    const bool skinned = Field<uint16_t>(model, 0xF8u) != 0u;
    const bool moving = skinned && (flags & MODEL_SETTLED) == 0u;
    totals->skinned += skinned ? 1u : 0u;
    totals->skinned_moving += moving ? 1u : 0u;
    totals->models_hidden += Field<uint32_t>(model, 0x1A4u) == UINT32_MAX ? 1u : 0u;
    if (moving && palettes != nullptr) KeepPalette(address, model, palettes);
    if (detail != nullptr) (*detail)["models"].push_back(DescribeModel(address, model, *files));
  });
  totals->objects[MODEL_ARRAYS] += VisitList<0x70>(list_of(MODEL_ARRAYS), [&](uintptr_t address, std::span<const uint8_t> array) {
    // One 0x60-byte transform per instance; +0x1e bit 1 skips it, +0x1f is its alpha.
    std::vector<uint8_t> transforms(size_t{std::min(Field<uint32_t>(array, 0x4Cu), MAX_OBJECTS)} * 0x60u);
    const uint32_t count = Read(Read<uintptr_t>(Field<uintptr_t>(array, 0x60u) + 0x18u), transforms.data(), transforms.size()) ? static_cast<uint32_t>(transforms.size() / 0x60u) : 0u;
    uint32_t skipped = 0u;
    uint32_t faded = 0u;
    for (uint32_t index = 0u; index < count; ++index) {
      const auto* transform = transforms.data() + (size_t{index} * 0x60u);
      skipped += (transform[0x1E] & 2u) != 0u ? 1u : 0u;
      faded += transform[0x1F] != 255u ? 1u : 0u;
    }
    totals->array_instances += count;
    totals->array_skipped += skipped;
    totals->array_faded += faded;
    if (detail != nullptr) (*detail)["model_arrays"].push_back({{"object", Hex(address)}, {"file", files->PathHash(Read<uint32_t>(Field<uintptr_t>(array, 0x40u) + 0x1B4u))}, {"instances", count}, {"skipped", skipped}, {"faded", faded}});
  });
  totals->objects[CLONE_STREAMS] += VisitList<0x120>(list_of(CLONE_STREAMS), [&](uintptr_t address, std::span<const uint8_t> stream) {
    // One 16-byte state per instance: byte 0 bit 0 hides it, byte 1 is its alpha.
    std::vector<uint8_t> states(size_t{std::min(Field<uint32_t>(stream, 0xBCu), MAX_OBJECTS)} * 16u);
    const uint32_t count = !states.empty() && Read(Field<uintptr_t>(stream, 0xB0u), states.data(), states.size()) ? static_cast<uint32_t>(states.size() / 16u) : 0u;
    uint32_t hidden = 0u;
    uint32_t faded = 0u;
    for (uint32_t index = 0u; index < count; ++index) {
      const bool is_hidden = (states[size_t{index} * 16u] & 1u) != 0u;
      hidden += is_hidden ? 1u : 0u;
      faded += !is_hidden && states[(size_t{index} * 16u) + 1u] != 255u ? 1u : 0u;
    }
    const auto mode = Field<uint32_t>(stream, 0x80u);
    totals->stream_instances += count;
    totals->stream_hidden += hidden;
    if (mode == TREE_TRANSFORM) {
      ++totals->tree_streams;
      totals->tree_streams_hidden += count != 0u && hidden == count ? 1u : 0u;
      totals->tree_instances += count;
      totals->tree_instances_hidden += hidden;
    }
    if (detail != nullptr) {
      const auto file = files->by_data.find(Read<uintptr_t>(Field<uintptr_t>(stream, 0x50u)));
      (*detail)["clone_streams"].push_back({{"object", Hex(address)}, {"file", file == files->by_data.end() ? std::string() : Hex(files->files[file->second].path_hash)}, {"hidden_views", Field<uint32_t>(stream, 0x40u)}, {"mode", mode}, {"instances", count}, {"hidden", hidden}, {"faded", faded}, {"bounds", Floats<8>(stream, 0x90u)}, {"origin", Floats<4>(stream, 0xF0u)}, {"patterns", Field<uint32_t>(stream, 0xC8u)}});
    }
  });
  totals->objects[LIGHTS] += VisitList<0xA0>(list_of(LIGHTS), [&](uintptr_t address, std::span<const uint8_t> light) {
    if (detail == nullptr) return;
    std::array<uint8_t, 0x60> shared = {};
    Read(Field<uintptr_t>(light, 0x40u), shared.data(), shared.size());
    (*detail)["lights"].push_back({{"object", Hex(address)}, {"class", Hex(Field<uintptr_t>(light, 0u) - base)}, {"position", Floats<4>(light, 0x80u)}, {"views", Field<uint32_t>(light, 0x98u)}, {"dimmer_half", Field<uint16_t>(light, 0x9Cu)}, {"fade", Floats<4>(shared, 0x40u)}, {"flags", Field<uint32_t>(shared, 0x54u)}});
  });
  for (const auto list : {CLONES, CLONE_DECALS, TERRAIN, TERRAIN_2, TERRAIN_DEPTH, TEXTURE_REQUESTS, OCCLUDERS, AMBIENT_LIGHTS, SKY_AMBIENT_LIGHTS}) {
    totals->objects[list] += Read<uint32_t>(list_of(list) + 0x10u);
  }
}

inline void RecordFrame() {
  const std::scoped_lock lock(state.mutex);
  if (state.records.size() >= state.frames) return;
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  LARGE_INTEGER start = {};
  QueryPerformanceCounter(&start);
  Totals totals;
  Json palettes = Json::array();
  // The first frame also describes every object.
  const bool describe = state.records.empty();
  std::optional<ModelFiles> files;
  if (describe) {
    files.emplace(base);
    state.detail = {{"models", Json::array()}, {"model_arrays", Json::array()}, {"clone_streams", Json::array()}, {"lights", Json::array()}, {"terrain_holes", Json::array()}};
    const uint32_t holes = std::min(Read<uint32_t>(base + TERRAIN_HOLES_RVA), 1024u);
    const auto boxes = Read<uintptr_t>(base + TERRAIN_HOLES_RVA + 8u);
    for (uint32_t index = 0u; index < holes; ++index) state.detail["terrain_holes"].push_back(Read<std::array<float, 8>>(Read<uintptr_t>(boxes + (size_t{index} * 8u))));
  }
  for (auto scene = Read<uintptr_t>(base + SCENE_TOP_RVA); scene != 0u && totals.scenes < 16u; scene = Read<uintptr_t>(scene)) {
    ++totals.scenes;
    VisitScene(base, Read<uintptr_t>(scene + 0x30u), describe ? &*files : nullptr, &totals, describe ? &state.detail : nullptr, state.palettes ? &palettes : nullptr);
  }
  Json lists;
  for (size_t index = 0u; index < LISTS.size(); ++index) lists[LISTS[index].first] = totals.objects[index];
  LARGE_INTEGER end = {};
  LARGE_INTEGER frequency = {};
  QueryPerformanceCounter(&end);
  QueryPerformanceFrequency(&frequency);
  state.records.push_back({{"frame_index", Read<uint32_t>(base + FRAME_INDEX_RVA)}, {"present", state.presents}, {"capture_frame", state.capture_frame}, {"tick_ms", GetTickCount64()}, {"thread", GetCurrentThreadId()}, {"census_ms", static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart)}, {"scenes", totals.scenes}, {"lists", std::move(lists)}, {"models", {{"skinned", totals.skinned}, {"skinned_moving", totals.skinned_moving}, {"hidden", totals.models_hidden}}}, {"model_arrays", {{"instances", totals.array_instances}, {"skipped", totals.array_skipped}, {"faded", totals.array_faded}}}, {"clone_streams", {{"instances", totals.stream_instances}, {"hidden", totals.stream_hidden}, {"tree_streams", totals.tree_streams}, {"tree_streams_hidden", totals.tree_streams_hidden}, {"tree_instances", totals.tree_instances}, {"tree_instances_hidden", totals.tree_instances_hidden}}}, {"palettes", std::move(palettes)}});
}

inline void __fastcall EndBuildHook(uintptr_t job, uintptr_t argument, uintptr_t context) {
  if (active.load(std::memory_order_acquire)) RecordFrame();
  end_build(job, argument, context);
}

inline void Request(uint32_t frames, bool palettes, const std::filesystem::path& directory) {
  const std::scoped_lock lock(state.mutex);
  if (active.load(std::memory_order_relaxed)) throw std::runtime_error("A scene census is already active");
  if (frames == 0u || frames > MAX_FRAMES) throw std::runtime_error("A scene census supports 1 to 600 frames");
  if (!state.installed) {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (pe->FileHeader.TimeDateStamp != mgsv::engine::IMAGE_TIMESTAMP || std::memcmp(base + END_BUILD_RVA, END_BUILD_BYTES.data(), END_BUILD_BYTES.size()) != 0) {
      throw std::runtime_error("EndBuildRenderingWin::Do could not be verified; this executable differs");
    }
    HMODULE pinned = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&EndBuildHook), &pinned) == FALSE) {
      throw std::runtime_error("The probe could not pin itself for the scene census");
    }
    end_build = reinterpret_cast<EndBuild>(reinterpret_cast<uintptr_t>(base) + END_BUILD_RVA);  // NOLINT(performance-no-int-to-ptr)
    renodx::utils::detour::Install(std::vector{renodx::utils::detour::Function{&end_build, EndBuildHook}});
    state.installed = true;
  }
  state.frames = frames;
  state.presents = 0u;
  state.capture_frame = 0u;
  state.failed_reads = 0u;
  state.palettes = palettes;
  state.records = Json::array();
  state.palette_bytes.clear();
  state.directory = directory;
  state.path.clear();
  state.status = "Recording";
  active.store(true, std::memory_order_release);
}

// Writes the report after the last frame, away from the engine's locks.
inline void Present() {
  if (!active.load(std::memory_order_acquire)) return;
  const std::scoped_lock lock(state.mutex);
  ++state.presents;
  state.capture_frame = stability::Status().value("frame", 0u);
  if (state.records.size() < state.frames) return;
  active.store(false, std::memory_order_release);
  std::error_code error;
  std::filesystem::create_directories(state.directory, error);
  const auto name = std::format("census_{}_{}", GetCurrentProcessId(), GetTickCount64());
  const auto path = state.directory / (name + ".json");
  std::ofstream(state.directory / (name + ".palettes"), std::ios::binary).write(reinterpret_cast<const char*>(state.palette_bytes.data()), static_cast<std::streamsize>(state.palette_bytes.size()));
  std::ofstream file(path);
  file << Json{{"process", GetCurrentProcessId()}, {"failed_reads", state.failed_reads}, {"frames", std::exchange(state.records, Json::array())}, {"detail", std::exchange(state.detail, {})}}.dump();
  state.path = path.string();
  state.status = file.good() ? "Complete" : "Cannot write the scene census";
}

inline Json Status() {
  const std::scoped_lock lock(state.mutex);
  return {{"active", active.load(std::memory_order_relaxed)}, {"status", state.status}, {"path", state.path}};
}

}  // namespace mgsv_probe::scene_census

#endif  // MGSV_LIGHTING_PROBE_SCENE_CENSUS_HPP_
