// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ENGINE_PARTICLE_MATERIALS_HPP_
#define RENODX_GAMES_MGSV_ENGINE_PARTICLE_MATERIALS_HPP_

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

// Tells the particle shaders which particles are flames, embers and shards of glass. The
// engine sets up a particle's material when its effect loads. Two kinds of node
// give off light: FxDynamicLuminanceMaterialNode has a brightness on the screen
// and is the only user of the _DL shaders, FxConstantMaterialNode has a luminance
// in cd/m2. The hooks recognize fire by the material's texture and bind what the
// shaders need as one more material constant. Other materials share the shaders
// of the second kind and would not set that constant, so its flames get the _DL
// shaders. TppLiquidMaterial2Node draws shards as it draws splashes, and leaves a
// value of its fourth constant at 0. Shards are marked there.
namespace mgsv::engine::particle_materials {

inline constexpr std::array REQUIRED_ENTRIES = {
    engine::Entry::FX_SELF_LIT_SETUP_MATERIAL,
    engine::Entry::FX_CONSTANT_SETUP_MATERIAL,
    engine::Entry::FX_LIQUID_SETUP_MATERIAL,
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
// /Assets/tpp/effect/vfx_pic/. All that is drawn with them is fire, except for
// NON_FIRE_USES.
struct FlameTexture {
  uint64_t path = 0u;
  // The luminance of its brightest texels (99.9th percentile), decoded.
  float brightest = 1.f;
  // How deep its flame is where it is deepest, over the texture's size (the square
  // root of its area). Flames are taken as round, so as deep as they are wide.
  float depth = 0.f;
  // How much of the light behind it a flame that covers hides at most. A candle's
  // reaches 16,000 cd/m2 (amper.ped.muni.cz/light/luminance/candle), against 34,000
  // for soot that hides everything.
  float opacity = 1.f;
  // White smoke, which the game also paints fire with.
  bool smoke = false;
};
inline constexpr std::array FLAME_TEXTURES = {
    FlameTexture{.path = 0x06B5C5D8C582Au, .brightest = 0.986f, .depth = 0.0542f},                    // explosion/fx_expanm01_ks_alp_clp
    FlameTexture{.path = 0x2DA1365D71143u, .brightest = 0.952f, .depth = 0.1012f},                    // explosion/fx_expanm02_iy_alp_clp
    FlameTexture{.path = 0x314DDF74A03D6u, .brightest = 0.604f, .depth = 0.0092f},                    // explosion/fx_expanm02_ks_alp_clp
    FlameTexture{.path = 0x3A0F9308B462Fu, .brightest = 0.986f, .depth = 0.0591f},                    // explosion/fx_expanm06_ks_alp_clp
    FlameTexture{.path = 0x0FB8FF987DC5Cu, .brightest = 0.653f, .depth = 0.1170f},                    // fire/fx_fir01_iy_alp_clp
    FlameTexture{.path = 0x1686642E6006Fu, .brightest = 0.544f, .depth = 0.2101f},                    // fire/fx_fir01_mk_alp_clp
    FlameTexture{.path = 0x062BC3E3F0092u, .brightest = 1.000f, .depth = 0.1951f, .opacity = 0.47f},  // fire/fx_fir02_iy_alp_clp
    FlameTexture{.path = 0x13ED6BB41C24Au, .brightest = 0.952f, .depth = 0.0220f},                    // fire/fx_firanm01_mk_alp_clp
    FlameTexture{.path = 0x12B3C3962334Au, .brightest = 0.521f, .depth = 0.0660f},                    // fire/fx_firanm01_st_alp_clp
    FlameTexture{.path = 0x067948EBCC4BBu, .brightest = 0.298f, .depth = 0.0083f},                    // fire/fx_firanm02_iy_alp_clp
    FlameTexture{.path = 0x27C28EE9F05CFu, .brightest = 0.925f, .depth = 0.0371f},                    // fire/fx_firanm02_mk_alp_clp
    FlameTexture{.path = 0x19F125EA5B338u, .brightest = 0.959f, .depth = 0.0465f},                    // fire/fx_firanm03_mk_alp_clp
    FlameTexture{.path = 0x2B28664222F91u, .brightest = 0.956f, .depth = 0.0423f},                    // fire/fx_firanm04_mk_alp_clp
    FlameTexture{.path = 0x02495E83BC1ACu, .brightest = 0.864f, .depth = 0.0354f},                    // fire/fx_firanm05_mk_alp_clp
    FlameTexture{.path = 0x0BE61D04A57E8u, .brightest = 0.447f, .depth = 0.0304f},                    // fire/fx_firanm07_ks_alp_clp
    FlameTexture{.path = 0x37E7D596680DDu, .brightest = 0.698f, .depth = 0.0486f},                    // fire/fx_firanm07i_mk_alp_clp
    FlameTexture{.path = 0x085960CCDB03Au, .brightest = 0.780f, .depth = 0.0299f},                    // fire/fx_firanm08i_mk_alp_clp
    FlameTexture{.path = 0x0017B3BDDF675u, .brightest = 0.810f, .depth = 0.0541f},                    // fire/fx_firanm10_mk_alp_clp
    FlameTexture{.path = 0x005EB4C62A4ACu, .brightest = 0.826f, .depth = 0.0298f},                    // fire/fx_firanm11_mk_alp_clp
    FlameTexture{.path = 0x2EA067A0B6E03u, .brightest = 0.484f, .depth = 0.0531f},                    // fire/fx_firanm17_ks_alp_clp
    FlameTexture{.path = 0x137321F98A230u, .brightest = 0.801f, .depth = 0.1311f},                    // fire/fx_firanm18_ks_alp_clp
    FlameTexture{.path = 0x0B1F1D75A1C01u, .brightest = 0.303f, .depth = 0.0648f},                    // fire/fx_firanm19b_ks_alp_clp
    FlameTexture{.path = 0x1DFA4E861819Cu, .brightest = 0.952f, .depth = 0.0146f},                    // fire/fx_firanmobj01_iy_alp_clp
    FlameTexture{.path = 0x17468C10C44AFu, .brightest = 1.000f, .depth = 0.0225f},                    // fire/fx_tpp_firanm04_st_alp_clp
    FlameTexture{.path = 0x20BC19D503E48u, .brightest = 0.981f, .depth = 0.0318f},                    // fire/fx_tpp_firanmobj01_iy_alp_clp
    FlameTexture{.path = 0x1EEB8FD39D1A3u, .brightest = 1.000f, .depth = 0.0395f, .smoke = true},     // smoke/fx_smkcom09_ks_alp_clp
    FlameTexture{.path = 0x2725DDDFC7E2Au, .brightest = 1.000f, .depth = 0.0477f, .smoke = true},     // smoke/fx_smkcom10_ks_alp_clp
    FlameTexture{.path = 0x0FB2FAB17C890u, .brightest = 0.932f, .depth = 0.0160f, .smoke = true},     // smoke/fx_smkplr06_ks_alp_clp
};
// Of the FxDynamicLuminanceMaterialNodes with the smoke textures above, those that
// reach this brightness on the screen are fire. The rest is smoke that glows faintly.
inline constexpr float FIRE_BRIGHTNESS_MIN = 2.f;

// The least red a fire's tint has, in times its blue. The rest, such as blue
// flames, has no soot and keeps the game's light. Flame textures are about 10
// times as red as blue themselves, so that a weaker tint only makes them yellower.
inline constexpr float FLAME_TINT_REDNESS_MIN = 0.2f;
inline constexpr float SMOKE_TINT_REDNESS_MIN = 3.f;

// What the game adds to the scene with a flame's or smoke's texture and is not
// fire: muzzle flashes, bullet hits, sparks, and the spent smoke of explosions.
// Their brightness on the screen, in dark and in light scenes, tells them apart.
struct NonFireUse {
  uint64_t path = 0u;
  float in_dark = 0.f;
  float in_light = 0.f;
};
inline constexpr std::array NON_FIRE_USES = {
    NonFireUse{.path = 0x2DA1365D71143u, .in_dark = 1.f, .in_light = 1.f},      // fx_expanm02_iy: expsmk05_s2, an electric explosion
    NonFireUse{.path = 0x3A0F9308B462Fu, .in_dark = 0.1f, .in_light = -2.f},    // fx_expanm06_ks: expcom01_s2LD
    NonFireUse{.path = 0x3A0F9308B462Fu, .in_dark = 0.1f, .in_light = 0.1f},    // fx_expanm06_ks: expcom02_s4
    NonFireUse{.path = 0x3A0F9308B462Fu, .in_dark = 0.5f, .in_light = 0.5f},    // fx_expanm06_ks: expfir13_s5
    NonFireUse{.path = 0x3A0F9308B462Fu, .in_dark = 0.9f, .in_light = 0.5f},    // fx_expanm06_ks: smkbrk06_s5, smkmchbrk05_m2, smkmchbrk08_m1
    NonFireUse{.path = 0x0FB8FF987DC5Cu, .in_dark = 0.3f, .in_light = 0.3f},    // fx_fir01_iy: rctcnc02_s1LG
    NonFireUse{.path = 0x0FB8FF987DC5Cu, .in_dark = 1.5f, .in_light = 1.5f},    // fx_fir01_iy: rctroc01S_s0LG, spkcnc01_s1
    NonFireUse{.path = 0x0FB8FF987DC5Cu, .in_dark = 2.5f, .in_light = 1.5f},    // fx_fir01_iy: rctirn01S_s0LG, spkirn01_s1
    NonFireUse{.path = 0x0FB8FF987DC5Cu, .in_dark = 10.f, .in_light = 10.f},    // fx_fir01_iy: rctirn01L_s0LG, rctirn02LL_s2
    NonFireUse{.path = 0x0FB8FF987DC5Cu, .in_dark = 15.f, .in_light = 15.f},    // fx_fir01_iy: rctexp01L_s0, rctexp01LL_s2
    NonFireUse{.path = 0x0FB8FF987DC5Cu, .in_dark = 100.f, .in_light = 100.f},  // fx_fir01_iy: mchmgswep06_m2
    NonFireUse{.path = 0x27C28EE9F05CFu, .in_dark = 1.f, .in_light = 1.5f},     // fx_firanm02_mk: rctsol01LL_s0LG
    NonFireUse{.path = 0x27C28EE9F05CFu, .in_dark = 5.f, .in_light = 5.f},      // fx_firanm02_mk: rctexp01LL_s2
    NonFireUse{.path = 0x27C28EE9F05CFu, .in_dark = 20.f, .in_light = -7.f},    // fx_firanm02_mk: hitbltcnc00d_s1, rctexp01L_s0
    NonFireUse{.path = 0x1EEB8FD39D1A3u, .in_dark = 10.f, .in_light = 5.f},     // fx_smkcom09_ks: mchstrmzlbls01_s8MG
    NonFireUse{.path = 0x1EEB8FD39D1A3u, .in_dark = 13.f, .in_light = 1.f},     // fx_smkcom09_ks: mzf00_s0, mzfak74_s0FG, mzfasr10l_s0FG, mzfasr10m_s0FG, mzfgrl01_s0LG, mzfhag_s0FG
    NonFireUse{.path = 0x1EEB8FD39D1A3u, .in_dark = 20.f, .in_light = 3.f},     // fx_smkcom09_ks: mzfM2_s0FG, mzfgg01_s0FG, mzfhli_s0FG
    NonFireUse{.path = 0x1EEB8FD39D1A3u, .in_dark = 20.f, .in_light = 28.f},    // fx_smkcom09_ks: mzfasr00sup_s0FG, mzfhag00sup_s0FG
    NonFireUse{.path = 0x1EEB8FD39D1A3u, .in_dark = 70.f, .in_light = 40.f},    // fx_smkcom09_ks: mzf00_s0 and 14 more
    NonFireUse{.path = 0x1EEB8FD39D1A3u, .in_dark = 150.f, .in_light = 100.f},  // fx_smkcom09_ks: rctarmene01M_s0, rctcnc01M_s0LG, rctirn01M_s0LG, rctwmuroc01M_s1
    NonFireUse{.path = 0x2725DDDFC7E2Au, .in_dark = 150.f, .in_light = 30.f},   // fx_smkcom10_ks: mzf00_s0
};

// The textures of embers and glowing debris. Those whose light the game states in
// cd/m2 keep it, since it is close to a real ember's.
struct EmberTexture {
  uint64_t path = 0u;
  float brightest = 1.f;
  // The least red an ember's tint has, in times its green.
  float redness = 0.f;
};
// The gray fragments of fx_dstrocblr02 are also hot metal, in yellower tints. Steel
// sparks start at 1500 to 1700 degrees Celsius (Liu et al. 2019, Temperature and
// Motion Tracking of Metal Spark Sprays); at 1500 a black body is 4.7 times as red
// as green.
inline constexpr std::array EMBER_TEXTURES = {
    EmberTexture{.path = 0x1CBADA656FFCAu, .brightest = 0.475f, .redness = 4.7f},  // dust/fx_dstrocblr02_ks_alp_clp
    EmberTexture{.path = 0x358C3A0D41B1Au, .brightest = 0.872f},                   // spark/fx_spk02_st_alp_clp
    EmberTexture{.path = 0x10F41D7436508u, .brightest = 0.925f},                   // splash/fx_splfir01_iy_alp
};

// The textures of all 24 liquid materials that are shards of glass.
inline constexpr std::array<uint64_t, 2> SHARD_TEXTURES = {
    0x29D169C677B44u,  // dust/fx_dstgls06n_ks_alp_clp
    0x2B01C666376E9u,  // dust/fx_dstgls06n_ts_alp_clp
};

// Path hash (masked with PATH_MASK) of the painted canopy light shaft texture
// (0x156a2f9f5bd8f512) bound by Prim_Poly_Softblend_DL_VF (0x94C2F79B).
inline constexpr uint64_t CANOPY_SHAFT_TEXTURE = 0x22F9F5BD8F512u;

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
  SetupMaterial setup_liquid = nullptr;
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
  const EmberTexture* ember = nullptr;
  bool shaft = false;
  void* material = nullptr;  // Set if it draws with a _DL shader.
  // Of an FxDynamicLuminanceMaterialNode, on the screen.
  float brightness_in_dark = 0.f;
  float brightness_in_light = 0.f;
};
static thread_local Setup current_setup;

// Likewise a TppLiquidMaterial2Node's set-up.
struct LiquidSetup {
  bool running = false;
  bool glass = false;
};
static thread_local LiquidSetup current_liquid_setup;

// The game's _DL shaders read constants 0, two exposure values and the brightness
// at each, and 1, the frames of an animated texture.
inline constexpr int BRIGHTNESS_SLOT = 0;
inline constexpr int FIRE_SLOT = 2;
// A liquid's fourth constant: the bias, power and scale of its reflection, and 0.
inline constexpr int LIQUID_REFLECTION_SLOT = 3;

static bool __fastcall HookCreateTextureObject(void* manager, void* texture, const uint64_t* path) {
  const CallScope scope;
  if (current_setup.running) {
    const uint64_t masked_path = *path & PATH_MASK;
    const auto flame = std::ranges::find(FLAME_TEXTURES, masked_path, &FlameTexture::path);
    current_setup.flame = (flame != FLAME_TEXTURES.end() ? &*flame : nullptr);
    const auto ember = std::ranges::find(EMBER_TEXTURES, masked_path, &EmberTexture::path);
    current_setup.ember = (ember != EMBER_TEXTURES.end() ? &*ember : nullptr);
    if (!current_setup.constant && masked_path == CANOPY_SHAFT_TEXTURE) {
      current_setup.shaft = true;
      static std::atomic_flag reported_shaft = {};
      if (!reported_shaft.test_and_set()) {
        reshade::log::message(reshade::log::level::info, "MgsvParticles: canopy light shaft material detected.");
      }
    }
  } else if (current_liquid_setup.running && std::ranges::find(SHARD_TEXTURES, *path & PATH_MASK) != SHARD_TEXTURES.end()) {
    current_liquid_setup.glass = true;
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
    parameters = static_cast<uint16_t>(FIRE_SLOT + 1);
  }
  return hooks.bind_shader(material, shader, fogged_shader, parameters, textures);
}

static int __fastcall HookBindParameter(void* material, int slot, const float* value) {
  const CallScope scope;
  if (current_liquid_setup.glass && slot == LIQUID_REFLECTION_SLOT) {
    alignas(16) const std::array reflection = {value[0], value[1], value[2], GLASS_MATERIAL_MARK};
    return hooks.bind_parameter(material, slot, reflection.data());
  }
  if (current_setup.constant && current_setup.material != nullptr) {
    // An FxConstantMaterialNode has the texture's frames in constant 0.
    ++slot;
  } else if (current_setup.running && !current_setup.constant && slot == BRIGHTNESS_SLOT) {
    current_setup.brightness_in_dark = value[2];
    current_setup.brightness_in_light = value[3];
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
  // The game copies a constant with an aligned load.
  alignas(16) std::array<float, 4> fire = {};
  if (setup.flame != nullptr || setup.ember != nullptr) {
    // Blend type 0 covers what is behind by the particle's alpha, anything else
    // adds to it. Fire does both, so all of it gets 0. With an alpha of 0 it
    // equals adding.
    uint32_t* blend_type = nullptr;
    const uint8_t* node = setup_info + engine::Value(engine::Field::FX_SETUP_INFO_NODE);
    if ((node[engine::Value(engine::Field::FX_NODE_FLAGS)] & engine::Value(engine::Field::FX_NODE_FLAG_STORES_DATA)) != 0u) {
      auto* data = *reinterpret_cast<uint8_t* const*>(node + engine::Value(engine::Field::FX_NODE_DATA));
      blend_type = reinterpret_cast<uint32_t*>(data + (constant ? engine::Value(engine::Field::FX_CONSTANT_BLEND_TYPE) : 0u));
    }
    const bool added = blend_type != nullptr && *blend_type != 0u;
    if (setup.ember != nullptr) {
      fire = {1.f / setup.ember->brightest, added ? 1.f : -1.f, setup.ember->redness, EMBER_MATERIAL_MARK};
    } else {
      const bool smolders = setup.flame->smoke && std::max(setup.brightness_in_dark, setup.brightness_in_light) < FIRE_BRIGHTNESS_MIN;
      const bool listed = added && std::ranges::any_of(NON_FIRE_USES, [&](const NonFireUse& use) {
                            return use.path == setup.flame->path && use.in_dark == setup.brightness_in_dark && use.in_light == setup.brightness_in_light;
                          });
      if (constant || (!smolders && !listed)) {
        fire = {
            1.f / setup.flame->brightest,
            added ? setup.flame->depth : -setup.flame->opacity,
            setup.flame->smoke ? SMOKE_TINT_REDNESS_MIN : FLAME_TINT_REDNESS_MIN,
            constant ? -FLAME_MATERIAL_MARK : FLAME_MATERIAL_MARK,
        };
      }
    }
    if (added && fire[3] != 0.f) {
      *blend_type = 0u;
    }
  } else if (setup.shaft) {
    fire = {0.f, 0.f, 0.f, SHAFT_MATERIAL_MARK};
  }
  hooks.bind_parameter(setup.material, FIRE_SLOT, fire.data());
  if (constant) {
    // A brightness of 1 at any exposure: the pixel shader applies the cd/m2.
    alignas(16) constexpr std::array brightness = {0.f, 1.f, 1.f, 1.f};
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

static void __fastcall HookSetupLiquid(uint8_t* setup_info, void* properties) {
  const CallScope scope;
  current_liquid_setup = {.running = true};
  hooks.setup_liquid(setup_info, properties);
  current_liquid_setup = {};
}

inline auto GetFunctions() {
  return std::array{
      renodx::utils::detour::Function(&hooks.setup_self_lit, HookSetupSelfLit),
      renodx::utils::detour::Function(&hooks.setup_constant, HookSetupConstant),
      renodx::utils::detour::Function(&hooks.setup_liquid, HookSetupLiquid),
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
    reshade::log::message(reshade::log::level::warning, "MgsvParticles: the effect material entries did not verify; fire keeps the game's brightness.");
    return;
  }
  internal::hooks.setup_self_lit = reinterpret_cast<internal::SetupMaterial>(engine::Address(engine::Entry::FX_SELF_LIT_SETUP_MATERIAL));
  internal::hooks.setup_constant = reinterpret_cast<internal::SetupMaterial>(engine::Address(engine::Entry::FX_CONSTANT_SETUP_MATERIAL));
  internal::hooks.setup_liquid = reinterpret_cast<internal::SetupMaterial>(engine::Address(engine::Entry::FX_LIQUID_SETUP_MATERIAL));
  internal::hooks.get_shader_pool = reinterpret_cast<internal::GetShaderPool>(engine::Address(engine::Entry::FX_GET_SHADER_POOL));
  internal::hooks.create_texture_object = reinterpret_cast<internal::CreateTextureObject>(engine::Address(engine::Entry::FX_CREATE_TEXTURE_OBJECT));
  internal::hooks.bind_shader = reinterpret_cast<internal::BindShader>(engine::Address(engine::Entry::FX_MATERIAL_BIND_SHADER));
  internal::hooks.bind_parameter = reinterpret_cast<internal::BindParameter>(engine::Address(engine::Entry::FX_MATERIAL_BIND_PARAMETER));
  try {
    renodx::utils::detour::Install(internal::GetFunctions());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvParticles: effect material hook installation failed; fire keeps the game's brightness.");
    return;
  }
  internal::hooks.installed = true;
  reshade::log::message(reshade::log::level::info, "MgsvParticles: installed the effect material hooks.");
}

inline void Detach() {
  const std::unique_lock lock(internal::hooks.mutex);
  if (!internal::hooks.installed) return;
  try {
    renodx::utils::detour::Uninstall(internal::GetFunctions());
  } catch (const std::system_error&) {
    reshade::log::message(reshade::log::level::warning, "MgsvParticles: effect material hook removal failed.");
    return;
  }
  while (internal::calls_in_flight.load(std::memory_order_acquire) != 0u) {
    SwitchToThread();
  }
  internal::hooks.installed = false;
}

}  // namespace mgsv::engine::particle_materials

#endif  // RENODX_GAMES_MGSV_ENGINE_PARTICLE_MATERIALS_HPP_
