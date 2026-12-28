// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_FIRE_MATERIALS_HPP_
#define RENODX_GAMES_MGSV_ENGINE_FIRE_MATERIALS_HPP_

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <system_error>
#include <utility>

#include <include/reshade.hpp>

#include "../../../utils/detour.hpp"
#include "../shared.h"
#include "build.hpp"
#include "image.hpp"

// Tells the self-lit particle shaders which particles are flames. The engine
// sets up a particle's material when its effect loads. Two kinds of node give
// off light: FxDynamicLuminanceMaterialNode has a brightness on the screen and
// is the only user of the _DL shaders, FxConstantMaterialNode has a luminance in
// cd/m2. The hooks recognize fire by the material's texture and bind what the
// shaders need as one more material constant. Other materials share the shaders
// of the second kind and would not set that constant, so its flames get the _DL
// shaders.
namespace mgsv::engine::fire_materials {

inline constexpr std::array REQUIRED_ENTRIES = {
    engine::Entry::FX_SELF_LIT_SETUP_MATERIAL,
    engine::Entry::FX_CONSTANT_SETUP_MATERIAL,
    engine::Entry::FX_GET_SHADER_POOL,
    engine::Entry::FX_CREATE_TEXTURE_OBJECT,
    engine::Entry::FX_MATERIAL_BIND_SHADER,
    engine::Entry::FX_MATERIAL_BIND_PARAMETER,
};
inline constexpr std::array REQUIRED_FIELDS = {
    engine::Field::FX_SETUP_INFO_NODE,
    engine::Field::FX_NODE_DATA,
    engine::Field::FX_NODE_FLAGS,
    engine::Field::FX_NODE_FLAG_STORES_DATA,
    engine::Field::FX_CONSTANT_BLEND_TYPE,
    engine::Field::FX_SHADER_POOL_TABLE,
    engine::Field::FX_SHADER_FAST_DRAW,
    engine::Field::FX_SHADER_SOFTBLEND,
    engine::Field::FX_SHADER_TEXTURE_BLEND,
    engine::Field::FX_SHADER_TRAIL,
    engine::Field::FX_SHADER_FAST_DRAW_DL,
    engine::Field::FX_SHADER_SOFTBLEND_DL,
    engine::Field::FX_SHADER_TEXTURE_BLEND_DL,
    engine::Field::FX_SHADER_TRAIL_DL,
    engine::Field::FX_SHADER_FAST_DRAW_DL_VF,
    engine::Field::FX_SHADER_SOFTBLEND_DL_VF,
    engine::Field::FX_SHADER_TEXTURE_BLEND_DL_VF,
    engine::Field::FX_SHADER_TRAIL_DL_VF,
};
inline constexpr engine::Requirement REQUIREMENT = {.feature = "Enhanced fire", .entries = REQUIRED_ENTRIES, .fields = REQUIRED_FIELDS};

// Path codes are compared without the bits of their file type.
inline constexpr uint64_t PATH_MASK = 0x3FFFFFFFFFFFFu;

// The textures the game paints flames and fireballs with, in
// /Assets/tpp/effect/vfx_pic/. Muzzle flashes, sparks, embers and the flashes
// of bullet hits are not listed.
struct FlameTexture {
  enum class Use : uint8_t {
    FLAME,
    // FxDynamicLuminanceMaterialNodes that add it are bullet hits and sparks.
    FLAME_OR_SPARK,
    // White smoke. FxDynamicLuminanceMaterialNodes that cover what is behind
    // also paint fire with it, which the shader tells from smoke by its color and
    // brightness. Those that add it are the glow of muzzle flashes and bullet hits.
    SMOKE,
  };
  uint64_t path = 0u;
  // The luminance of its brightest texels (99.9th percentile), decoded.
  float brightest = 1.f;
  Use use = Use::FLAME;
};
inline constexpr std::array FLAME_TEXTURES = {
    FlameTexture{.path = 0x06B5C5D8C582Au, .brightest = 0.986f},                                            // explosion/fx_expanm01_ks_alp_clp
    FlameTexture{.path = 0x2DA1365D71143u, .brightest = 0.952f, .use = FlameTexture::Use::FLAME_OR_SPARK},  // explosion/fx_expanm02_iy_alp_clp
    FlameTexture{.path = 0x314DDF74A03D6u, .brightest = 0.604f},                                            // explosion/fx_expanm02_ks_alp_clp
    FlameTexture{.path = 0x3A0F9308B462Fu, .brightest = 0.986f},                                            // explosion/fx_expanm06_ks_alp_clp
    FlameTexture{.path = 0x0FB8FF987DC5Cu, .brightest = 0.653f, .use = FlameTexture::Use::FLAME_OR_SPARK},  // fire/fx_fir01_iy_alp_clp
    FlameTexture{.path = 0x1686642E6006Fu, .brightest = 0.544f},                                            // fire/fx_fir01_mk_alp_clp
    FlameTexture{.path = 0x062BC3E3F0092u, .brightest = 1.000f},                                            // fire/fx_fir02_iy_alp_clp
    FlameTexture{.path = 0x13ED6BB41C24Au, .brightest = 0.952f},                                            // fire/fx_firanm01_mk_alp_clp
    FlameTexture{.path = 0x12B3C3962334Au, .brightest = 0.521f},                                            // fire/fx_firanm01_st_alp_clp
    FlameTexture{.path = 0x067948EBCC4BBu, .brightest = 0.298f},                                            // fire/fx_firanm02_iy_alp_clp
    FlameTexture{.path = 0x27C28EE9F05CFu, .brightest = 0.925f, .use = FlameTexture::Use::FLAME_OR_SPARK},  // fire/fx_firanm02_mk_alp_clp
    FlameTexture{.path = 0x19F125EA5B338u, .brightest = 0.959f},                                            // fire/fx_firanm03_mk_alp_clp
    FlameTexture{.path = 0x2B28664222F91u, .brightest = 0.956f},                                            // fire/fx_firanm04_mk_alp_clp
    FlameTexture{.path = 0x02495E83BC1ACu, .brightest = 0.864f},                                            // fire/fx_firanm05_mk_alp_clp
    FlameTexture{.path = 0x0BE61D04A57E8u, .brightest = 0.447f},                                            // fire/fx_firanm07_ks_alp_clp
    FlameTexture{.path = 0x37E7D596680DDu, .brightest = 0.698f},                                            // fire/fx_firanm07i_mk_alp_clp
    FlameTexture{.path = 0x085960CCDB03Au, .brightest = 0.780f},                                            // fire/fx_firanm08i_mk_alp_clp
    FlameTexture{.path = 0x0017B3BDDF675u, .brightest = 0.810f},                                            // fire/fx_firanm10_mk_alp_clp
    FlameTexture{.path = 0x005EB4C62A4ACu, .brightest = 0.826f},                                            // fire/fx_firanm11_mk_alp_clp
    FlameTexture{.path = 0x2EA067A0B6E03u, .brightest = 0.484f},                                            // fire/fx_firanm17_ks_alp_clp
    FlameTexture{.path = 0x137321F98A230u, .brightest = 0.801f},                                            // fire/fx_firanm18_ks_alp_clp
    FlameTexture{.path = 0x0B1F1D75A1C01u, .brightest = 0.303f},                                            // fire/fx_firanm19b_ks_alp_clp
    FlameTexture{.path = 0x1DFA4E861819Cu, .brightest = 0.952f},                                            // fire/fx_firanmobj01_iy_alp_clp
    FlameTexture{.path = 0x17468C10C44AFu, .brightest = 1.000f},                                            // fire/fx_tpp_firanm04_st_alp_clp
    FlameTexture{.path = 0x20BC19D503E48u, .brightest = 0.981f},                                            // fire/fx_tpp_firanmobj01_iy_alp_clp
    FlameTexture{.path = 0x1EEB8FD39D1A3u, .brightest = 1.000f, .use = FlameTexture::Use::SMOKE},           // smoke/fx_smkcom09_ks_alp_clp
    FlameTexture{.path = 0x2725DDDFC7E2Au, .brightest = 1.000f, .use = FlameTexture::Use::SMOKE},           // smoke/fx_smkcom10_ks_alp_clp
    FlameTexture{.path = 0x0FB2FAB17C890u, .brightest = 0.932f, .use = FlameTexture::Use::SMOKE},           // smoke/fx_smkplr06_ks_alp_clp
};

// A shader of FxConstantMaterialNode and its _DL versions, without and with the
// fog volume. They take the same vertices and have the same pixel shader.
struct ShaderVersions {
  engine::Field constant = engine::Field::COUNT;
  engine::Field dl = engine::Field::COUNT;
  engine::Field dl_fogged = engine::Field::COUNT;
};
inline constexpr std::array SHADERS = {
    ShaderVersions{.constant = engine::Field::FX_SHADER_FAST_DRAW, .dl = engine::Field::FX_SHADER_FAST_DRAW_DL, .dl_fogged = engine::Field::FX_SHADER_FAST_DRAW_DL_VF},
    ShaderVersions{.constant = engine::Field::FX_SHADER_SOFTBLEND, .dl = engine::Field::FX_SHADER_SOFTBLEND_DL, .dl_fogged = engine::Field::FX_SHADER_SOFTBLEND_DL_VF},
    ShaderVersions{.constant = engine::Field::FX_SHADER_TEXTURE_BLEND, .dl = engine::Field::FX_SHADER_TEXTURE_BLEND_DL, .dl_fogged = engine::Field::FX_SHADER_TEXTURE_BLEND_DL_VF},
    ShaderVersions{.constant = engine::Field::FX_SHADER_TRAIL, .dl = engine::Field::FX_SHADER_TRAIL_DL, .dl_fogged = engine::Field::FX_SHADER_TRAIL_DL_VF},
};

namespace internal {

using SetupMaterial = void(__fastcall*)(uint8_t* setup_info, void* properties);
using CreateTextureObject = bool(__fastcall*)(void* manager, void* texture, const uint64_t* path);
using GetShaderPool = const uint8_t*(__fastcall*)();
using BindShader = int(__fastcall*)(void* material, void* shader, void* fogged_shader, uint16_t parameters, uint16_t textures);
using BindParameter = int(__fastcall*)(void* material, int slot, const float* value);

struct HookState {
  std::shared_mutex mutex;
  SetupMaterial setup_self_lit = nullptr;
  SetupMaterial setup_constant = nullptr;
  GetShaderPool get_shader_pool = nullptr;
  CreateTextureObject create_texture_object = nullptr;
  BindShader bind_shader = nullptr;
  BindParameter bind_parameter = nullptr;
  bool installed = false;
};
static HookState hooks;

static std::atomic<uint32_t> calls_in_flight = 0u;
struct CallScope {
  CallScope() { calls_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
  ~CallScope() { calls_in_flight.fetch_sub(1u, std::memory_order_acq_rel); }
  CallScope(const CallScope&) = delete;
  CallScope& operator=(const CallScope&) = delete;
};

// What a set-up running on this thread has asked for so far.
struct Setup {
  bool running = false;
  bool constant = false;  // An FxConstantMaterialNode.
  const FlameTexture* flame = nullptr;
  void* material = nullptr;  // Set if it draws with a _DL shader.
};
static thread_local Setup current_setup;

// The game's _DL shaders read constants 0, the brightness, and 1, the frames of
// an animated texture.
inline constexpr int BRIGHTNESS_SLOT = 0;
inline constexpr int FLAME_SLOT = 2;

static bool __fastcall HookCreateTextureObject(void* manager, void* texture, const uint64_t* path) {
  const CallScope scope;
  if (current_setup.running) {
    const auto flame = std::ranges::find(FLAME_TEXTURES, *path & PATH_MASK, &FlameTexture::path);
    const bool burns = flame != FLAME_TEXTURES.end() && (!current_setup.constant || flame->use != FlameTexture::Use::SMOKE);
    current_setup.flame = (burns ? &*flame : nullptr);
  }
  return hooks.create_texture_object(manager, texture, path);
}

static int __fastcall HookBindShader(void* material, void* shader, void* fogged_shader, uint16_t parameters, uint16_t textures) {
  const CallScope scope;
  if (current_setup.running && !current_setup.constant) {
    current_setup.material = material;
  } else if (current_setup.running && current_setup.flame != nullptr) {
    const uint8_t* table = *reinterpret_cast<const uint8_t* const*>(hooks.get_shader_pool() + engine::Value(engine::Field::FX_SHADER_POOL_TABLE));
    const auto read_shader = [table](engine::Field field) { return *reinterpret_cast<void* const*>(table + engine::Value(field)); };
    const auto versions = std::ranges::find_if(SHADERS, [&](const ShaderVersions& candidate) { return read_shader(candidate.constant) == shader; });
    if (versions != SHADERS.end()) {
      current_setup.material = material;
      shader = read_shader(versions->dl);
      fogged_shader = read_shader(versions->dl_fogged);
    }
  }
  if (current_setup.material != nullptr) {
    parameters = static_cast<uint16_t>(FLAME_SLOT + 1);
  }
  return hooks.bind_shader(material, shader, fogged_shader, parameters, textures);
}

static int __fastcall HookBindParameter(void* material, int slot, const float* value) {
  const CallScope scope;
  // An FxConstantMaterialNode has the texture's frames in constant 0.
  if (current_setup.constant && current_setup.material != nullptr) {
    ++slot;
  }
  return hooks.bind_parameter(material, slot, value);
}

static void SetUpMaterial(SetupMaterial setup_material, bool constant, uint8_t* setup_info, void* properties) {
  current_setup = {.running = true, .constant = constant};
  setup_material(setup_info, properties);
  const Setup setup = std::exchange(current_setup, {});
  if (setup.material == nullptr) return;

  // A draw uploads only its material's own constants, and the ones after them
  // keep an earlier material's values, so every material sets the slot.
  std::array<float, 4> flame = {};
  if (setup.flame != nullptr) {
    // Blend type 0 covers what is behind by the particle's alpha, anything else
    // adds to it. A flame does both, so all of them get 0. With an alpha of 0 it
    // equals adding.
    uint32_t* blend_type = nullptr;
    const uint8_t* node = setup_info + engine::Value(engine::Field::FX_SETUP_INFO_NODE);
    if ((node[engine::Value(engine::Field::FX_NODE_FLAGS)] & engine::Value(engine::Field::FX_NODE_FLAG_STORES_DATA)) != 0u) {
      auto* data = *reinterpret_cast<uint8_t* const*>(node + engine::Value(engine::Field::FX_NODE_DATA));
      blend_type = reinterpret_cast<uint32_t*>(data + (constant ? engine::Value(engine::Field::FX_CONSTANT_BLEND_TYPE) : 0u));
    }
    const bool added = blend_type != nullptr && *blend_type != 0u;
    if (constant || !added || setup.flame->use == FlameTexture::Use::FLAME) {
      if (added) {
        *blend_type = 0u;
      }
      flame = {1.f / setup.flame->brightest, added ? 1.f : 0.f, setup.flame->use == FlameTexture::Use::SMOKE ? -1.f : static_cast<float>(constant), FLAME_MATERIAL_MARK};
    }
  }
  hooks.bind_parameter(setup.material, FLAME_SLOT, flame.data());
  if (constant) {
    // A brightness of 1 at any exposure: the pixel shader applies the cd/m2.
    constexpr std::array brightness = {0.f, 1.f, 1.f, 1.f};
    hooks.bind_parameter(setup.material, BRIGHTNESS_SLOT, brightness.data());
  }
}

static void __fastcall HookSetupSelfLit(uint8_t* setup_info, void* properties) {
  const CallScope scope;
  SetUpMaterial(hooks.setup_self_lit, false, setup_info, properties);
}

static void __fastcall HookSetupConstant(uint8_t* setup_info, void* properties) {
  const CallScope scope;
  SetUpMaterial(hooks.setup_constant, true, setup_info, properties);
}

inline auto GetFunctions() {
  return std::array{
      renodx::utils::detour::Function(&hooks.setup_self_lit, HookSetupSelfLit),
      renodx::utils::detour::Function(&hooks.setup_constant, HookSetupConstant),
      renodx::utils::detour::Function(&hooks.create_texture_object, HookCreateTextureObject),
      renodx::utils::detour::Function(&hooks.bind_shader, HookBindShader),
      renodx::utils::detour::Function(&hooks.bind_parameter, HookBindParameter),
  };
}

}  // namespace internal

// Effects load after the game creates its device.
inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(internal::hooks.mutex);
  if (internal::hooks.installed) return;
  if (!engine::Verified(REQUIREMENT)) {
    reshade::log::message(reshade::log::level::warning, "MgsvFire: the effect material entries did not verify; fire keeps the game's brightness.");
    return;
  }
  internal::hooks.setup_self_lit = reinterpret_cast<internal::SetupMaterial>(engine::Address(engine::Entry::FX_SELF_LIT_SETUP_MATERIAL));
  internal::hooks.setup_constant = reinterpret_cast<internal::SetupMaterial>(engine::Address(engine::Entry::FX_CONSTANT_SETUP_MATERIAL));
  internal::hooks.get_shader_pool = reinterpret_cast<internal::GetShaderPool>(engine::Address(engine::Entry::FX_GET_SHADER_POOL));
  internal::hooks.create_texture_object = reinterpret_cast<internal::CreateTextureObject>(engine::Address(engine::Entry::FX_CREATE_TEXTURE_OBJECT));
  internal::hooks.bind_shader = reinterpret_cast<internal::BindShader>(engine::Address(engine::Entry::FX_MATERIAL_BIND_SHADER));
  internal::hooks.bind_parameter = reinterpret_cast<internal::BindParameter>(engine::Address(engine::Entry::FX_MATERIAL_BIND_PARAMETER));
  try {
    renodx::utils::detour::Install(internal::GetFunctions());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvFire: effect material hook installation failed; fire keeps the game's brightness.");
    return;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvFire: installed the effect material hooks.");
}

inline void Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return;
  try {
    renodx::utils::detour::Uninstall(internal::GetFunctions());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvFire: effect material hook removal failed.");
    return;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
}

}  // namespace mgsv::engine::fire_materials

#endif  // RENODX_GAMES_MGSV_ENGINE_FIRE_MATERIALS_HPP_
