// SPDX-License-Identifier: MIT
#ifndef RENODX_GAMES_MGSV_ATMOSPHERE_CLOUDS_RUNTIME_HPP_
#define RENODX_GAMES_MGSV_ATMOSPHERE_CLOUDS_RUNTIME_HPP_

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../engine/views.hpp"
#include "../../rendering/d3d11_resources.hpp"
#include "../../rendering/d3d11_state.hpp"
#include "../../rendering/live_shaders.hpp"
#include "../../rendering/scene_copy.hpp"
#include "../../rendering/submission.hpp"
#include "../fog/near_field.hpp"
#include "../sky/environment.hpp"

// The game draws its clouds with one forward draw after the sky
// (tpp3dfw_generativeClouds): a dome around the camera whose pixel shader
// takes eight samples of two noise textures along the view ray, and blends
// the result over the sky in sRGB-encoded values.
//
// With Sky set to Enhanced, the main view's draw runs a port of that shader
// that blends in linear light, with a copy of the scene target made just
// before the draw, and scales the clouds' light by the sky change map
// (atmosphere/sky/runtime.hpp). The painted cloud layers drawn before it
// (tpp3dfw_constant_sky) get the same. Other views keep the game's shaders.
//
// The clouds also shade the world. A compute pass in the draw's command list
// runs the same march along the sun draw's light into a map
// (cloud_shadow.cs_5_0.hlsl), with copies of both draws' constants. The sun
// shaders, the fog's visibility pass and water read it (cloud_shadow.hlsli).
//
// The same list fills the sky environment map (atmosphere/sky/environment.hpp).
// Fog and sandstorm weather draw no clouds; the list of the fog-only sky draw fills
// the map then, without clouds.
namespace mgsv::atmosphere::clouds {

// Present stores here whether Sky is Enhanced.
inline std::atomic<bool> enhanced = false;

// The pixel-stage constants kept from the cloud draw, by register: the scene
// down to its fog parameters, the cloud material, and the object down to its
// light (localParam[1]).
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 3> DRAW_RANGES = {{{.slot = 2u, .bytes = 416u}, {.slot = 4u, .bytes = 128u}, {.slot = 5u, .bytes = 176u}}};
// The cloud draw's pixel shader input slots with its two noise textures and
// the fog volume.
inline constexpr std::array<UINT, 3> DRAW_INPUT_SLOTS = {0u, 2u, 12u};
// The pixel shader input slot the port reads the scene copy at; the next hold
// the sky change map and near-field fog/depth (t22..t23, cloud_blend.hlsli).
inline constexpr UINT SCENE_COPY_SLOT = 20u;

// The pixel-stage constants kept from a sun draw: the scene's first three
// matrices, and the direction toward the light with the light's color.
inline constexpr std::array<rendering::d3d11_constants::ConstantRange, 2> SUN_DRAW_RANGES = {{{.slot = 2u, .bytes = 192u}, {.slot = 3u, .bytes = 32u}}};
// CLOUD_SHADOW_TEXELS in cloud_shadow.hlsli.
inline constexpr UINT SHADOW_TEXELS = 512u;
// The pixel shader input slot the sun shaders read the shadow map at.
inline constexpr UINT SHADOW_SLOT = 24u;
// How long the shadow map stays in use after its pass last ran. Long enough
// to outlast a hitch; the cloud draw going away ends the shadows.
inline constexpr std::chrono::seconds SHADOW_LIFETIME(5);

struct State {
  std::shared_mutex mutex;
  // Copies of the cloud draw's constants, made in the draw's command list
  // ahead of the shadow pass and the sky environment map, and the draw's
  // inputs. The fog-only sky draw keeps its scene in the first and its fog
  // volume in the last.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, DRAW_RANGES.size()> draw_constants;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, DRAW_INPUT_SLOTS.size()> draw_inputs;
  // Kept from the painted cloud layers' draw (tpp3dfw_constant_sky) so scenes
  // without generative clouds (the ACC) still fill the sky environment map.
  Microsoft::WRL::ComPtr<ID3D11Buffer> painted_scene;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> painted_fog;
  // The share of the sun's or moon's light those constants hold.
  float draw_sun_share = 1.f;
  // Copies of the sun draw's constants, made in that draw's command list,
  // which runs ahead of the cloud draw's.
  std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, SUN_DRAW_RANGES.size()> sun_constants;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_wrap;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> shadow_output;
  // The map with all its mips, which are made through it, and what readers get:
  // the same from the second mip on (cloud_shadow.hlsli).
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadow_mips;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadow_input;
  rendering::live_shaders::ComputeShader shadow_shader;
  // When the shadow pass last ran, if it has.
  std::optional<std::chrono::steady_clock::time_point> last_fill;
};
inline State state;

// The inputs that the cloud draw or sun draw in progress on this thread
// displaced. A draw and its callbacks run in sequence on the thread that
// records it.
inline thread_local rendering::d3d11_resources::DisplacedInputs<SCENE_COPY_SLOT, 4u> displaced_inputs;
inline thread_local rendering::d3d11_resources::DisplacedInputs<SHADOW_SLOT, 1u> displaced_shadow_input;
// Whether the shadow map took that sun draw's input.
inline thread_local bool shadow_bound = false;

// keep_shadow_map: Sky was set to Vanilla. Replayed sun draws can still read
// the shadow map, so it is kept until a replayed run of the shadow pass's job
// fills it with 1.
inline void Destroy(bool keep_shadow_map = false) {
  const std::unique_lock lock(state.mutex);
  state.draw_constants = {};
  state.draw_inputs = {};
  state.painted_scene.Reset();
  state.painted_fog.Reset();
  state.sun_constants = {};
  state.linear_wrap.Reset();
  if (!keep_shadow_map) {
    state.shadow_output.Reset();
    state.shadow_mips.Reset();
    state.shadow_input.Reset();
  }
  state.shadow_shader = {};
  state.last_fill.reset();
}

// Draw callbacks of the game's two cloud shaders, the painted layers and the
// generative clouds. With Sky on Enhanced, any RGBA16F view gets a copy of the
// scene target, the sky change map and the port that reads them; non-RGBA16F
// secondary views silently keep the game's shader.
inline void BindSceneCopy(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire)) return;
  const bool is_main = engine::views::IsPresentedMainView(engine::views::GetScope().owner);
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  const auto scene_copy = rendering::scene_copy::CopyTarget(context, is_main);
  if (scene_copy == nullptr) return;
  // The sky draw's list fills the map ahead of the clouds; null until that
  // draw has made it.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sky_change;
  {
    const std::unique_lock lock(sky::environment.mutex);
    sky_change = sky::environment.change.input;
  }
  const auto near_fog = (is_main ? fog::near_field::GetCompositeViews() : fog::near_field::CompositeViews{});
  displaced_inputs.Replace(context, {scene_copy.Get(), sky_change.Get(), near_fog.resolved.Get(), near_fog.depth.Get()});
}

// Draw callback of tpp3dfw_constant_sky: binds the scene copy for linear-light
// blending and, in the main view when no generative cloud fill has run
// recently (e.g. the ACC), fills the sky environment map without clouds.
inline void OnPaintedCloudDraw(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire)) return;
  const bool is_main = engine::views::IsPresentedMainView(engine::views::GetScope().owner);
  if (is_main) {
    rendering::submission::install_requested.store(true, std::memory_order_release);
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
    bool ready = false;
    {
      const std::unique_lock lock(state.mutex);
      if (enhanced.load(std::memory_order_acquire)) {
        if (state.linear_wrap == nullptr) {
          Microsoft::WRL::ComPtr<ID3D11Device> device;
          context->GetDevice(&device);
          rendering::d3d11_resources::CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, &state.linear_wrap);
        }
        std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 1> scene_dst = {state.painted_scene};
        if (rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, std::span(DRAW_RANGES).first(1u), scene_dst)) {
          state.painted_scene = scene_dst[0];
          context->PSGetShaderResources(DRAW_INPUT_SLOTS[2], 1u, state.painted_fog.ReleaseAndGetAddressOf());
          ready = true;
        }
      }
    }
    const auto fill = [](reshade::api::command_list* immediate, const rendering::submission::Execution& /*execution*/) {
      const std::unique_lock lock(state.mutex);
      if (!enhanced.load(std::memory_order_acquire) || state.painted_scene == nullptr || state.sun_constants[0] == nullptr || state.linear_wrap == nullptr) return;
      if (state.last_fill.has_value() && std::chrono::steady_clock::now() - *state.last_fill <= std::chrono::milliseconds(250)) return;
      const auto saved = rendering::d3d11_compute_state::Capture(immediate);
      sky::FillEnvironment(reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native()),  // NOLINT(performance-no-int-to-ptr)
                           std::array<ID3D11Buffer*, 5>{state.painted_scene.Get(), nullptr, nullptr, state.sun_constants[0].Get(), state.sun_constants[1].Get()},
                           std::array<ID3D11ShaderResourceView*, 4>{nullptr, nullptr, state.painted_fog.Get(), nullptr}, state.linear_wrap.Get(), 1.f);
      rendering::d3d11_compute_state::Restore(immediate, saved);
    };
    if (ready && rendering::submission::Device() != nullptr && !rendering::submission::Schedule(cmd_list, {.run = fill})) {
      static std::atomic_flag reported = {};
      if (!reported.test_and_set()) {
        reshade::log::message(reshade::log::level::warning, "MgsvClouds: could not insert the painted-sky environment map fill into a command list.");
      }
    }
  }
  BindSceneCopy(cmd_list);
}

// The generative clouds' draw also gets the shadow pass in its list, ahead of
// the draw.
inline void OnCloudDraw(reshade::api::command_list* cmd_list) {
  if (!enhanced.load(std::memory_order_acquire)) return;
  if (!engine::views::IsPresentedMainView(engine::views::GetScope().owner)) {
    BindSceneCopy(cmd_list);
    return;
  }
  // The shadow pass is cut into the draw's list, which needs the submission
  // bridge whatever else is on.
  rendering::submission::install_requested.store(true, std::memory_order_release);
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  bool shadow_ready = false;
  {
    const std::unique_lock lock(state.mutex);
    // Setting Sky to Vanilla since the check above has released the state.
    if (!enhanced.load(std::memory_order_acquire)) return;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (state.shadow_output == nullptr) {
      // The shadow map with its smaller copies, down to its mean, which the
      // device makes after each fill.
      const D3D11_TEXTURE2D_DESC shadow = {
          .Width = SHADOW_TEXELS,
          .Height = SHADOW_TEXELS,
          .MipLevels = 0u,
          .ArraySize = 1u,
          .Format = DXGI_FORMAT_R16_FLOAT,
          .SampleDesc = {.Count = 1u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
          .MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS,
      };
      const D3D11_SHADER_RESOURCE_VIEW_DESC shadow_input = {.Format = shadow.Format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 1u, .MipLevels = std::numeric_limits<UINT>::max()}};
      Microsoft::WRL::ComPtr<ID3D11Texture2D> shadow_image;
      if (FAILED(device->CreateTexture2D(&shadow, nullptr, &shadow_image))
          || FAILED(device->CreateShaderResourceView(shadow_image.Get(), nullptr, state.shadow_mips.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateShaderResourceView(shadow_image.Get(), &shadow_input, state.shadow_input.ReleaseAndGetAddressOf()))
          // Last, so its presence says the rest exists.
          || FAILED(device->CreateUnorderedAccessView(shadow_image.Get(), nullptr, state.shadow_output.ReleaseAndGetAddressOf()))) {
        static std::atomic_flag reported = {};
        if (!reported.test_and_set()) {
          reshade::log::message(reshade::log::level::error, "MgsvClouds: could not create the cloud shadow map; the clouds cast no shadows.");
        }
      }
    }
    if (state.linear_wrap == nullptr) {
      rendering::d3d11_resources::CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, &state.linear_wrap);
    }
    rendering::live_shaders::Update(device.Get(), "cloud_shadow", __cloud_shadow, &state.shadow_shader);
    if (state.shadow_output != nullptr && state.linear_wrap != nullptr && state.shadow_shader.shader != nullptr
        && rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, DRAW_RANGES, state.draw_constants)) {
      for (size_t index = 0u; index < DRAW_INPUT_SLOTS.size(); ++index) {
        context->PSGetShaderResources(DRAW_INPUT_SLOTS[index], 1u, state.draw_inputs[index].ReleaseAndGetAddressOf());
      }
      state.draw_sun_share = engine::sky_state::forward_beam_share.load(std::memory_order_relaxed);
      shadow_ready = true;
    }
  }

  // The game replays its lists for many frames, so the pass runs on each
  // execution, after the recorded copies of the draw's constants. The map is
  // small and filled whole.
  const auto fill = [](reshade::api::command_list* immediate, const rendering::submission::Execution& /*execution*/) {
    const std::unique_lock lock(state.mutex);
    if (state.shadow_output == nullptr) return;
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native());  // NOLINT(performance-no-int-to-ptr)
    if (!enhanced.load(std::memory_order_acquire)) {
      // Sky was set to Vanilla: no shadow for the replayed sun draws that
      // still read the map, which is then let go.
      const std::array<float, 4> lit = {1.f, 1.f, 1.f, 1.f};
      context->ClearUnorderedAccessViewFloat(state.shadow_output.Get(), lit.data());
      context->GenerateMips(state.shadow_mips.Get());
      state.shadow_output.Reset();
      state.shadow_mips.Reset();
      state.shadow_input.Reset();
      return;
    }
    // The light that shades the ground comes from a sun draw's constants.
    if (state.shadow_shader.shader == nullptr || state.sun_constants[0] == nullptr) return;
    const auto saved = rendering::d3d11_compute_state::Capture(immediate);
    const std::array<ID3D11Buffer*, 5> buffers = {
        state.draw_constants[0].Get(),
        state.draw_constants[1].Get(),
        state.draw_constants[2].Get(),
        state.sun_constants[0].Get(),
        state.sun_constants[1].Get(),
    };
    context->CSSetConstantBuffers(0u, static_cast<UINT>(buffers.size()), buffers.data());
    const std::array<ID3D11ShaderResourceView*, 2> noises = {state.draw_inputs[0].Get(), state.draw_inputs[1].Get()};
    context->CSSetShaderResources(0u, static_cast<UINT>(noises.size()), noises.data());
    context->CSSetSamplers(0u, 1u, state.linear_wrap.GetAddressOf());
    context->CSSetUnorderedAccessViews(0u, 1u, state.shadow_output.GetAddressOf(), nullptr);
    context->CSSetShader(state.shadow_shader.shader.Get(), nullptr, 0u);
    context->Dispatch(SHADOW_TEXELS / 8u, SHADOW_TEXELS / 8u, 1u);
    const std::array<ID3D11UnorderedAccessView*, 1> no_output = {};
    context->CSSetUnorderedAccessViews(0u, 1u, no_output.data(), nullptr);
    context->GenerateMips(state.shadow_mips.Get());
    state.last_fill = std::chrono::steady_clock::now();
    const float live_sun_share = std::max(engine::sky_state::forward_beam_share.load(std::memory_order_relaxed), engine::sky_state::DECK_BEAM_SHARE);
    sky::FillEnvironment(context, buffers, std::array{state.draw_inputs[0].Get(), state.draw_inputs[1].Get(), state.draw_inputs[2].Get(), state.shadow_input.Get()}, state.linear_wrap.Get(), live_sun_share);
    rendering::d3d11_compute_state::Restore(immediate, saved);
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::info, "MgsvClouds: the clouds are blended in linear light and cast shadows in the main view.");
    }
  };
  // Until the next Present installs the bridge, the shadows wait.
  if (shadow_ready && rendering::submission::Device() != nullptr && !rendering::submission::Schedule(cmd_list, {.run = fill})) {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::warning, "MgsvClouds: could not insert the cloud shadow pass into a command list; that list does not refresh the cloud shadows.");
    }
  }
  BindSceneCopy(cmd_list);
}

// Draw callback of Sky_Draw_TppNoSky, after the sky's
// (atmosphere/sky/runtime.hpp): the main view's list fills the sky environment
// map on each execution, without clouds, so its readers keep it through fog and
// sandstorm weather.
inline void OnFogSkyDraw(reshade::api::command_list* cmd_list) {
  if (!sky::enhanced.load(std::memory_order_acquire) || !engine::views::IsPresentedMainView(engine::views::GetScope().owner)) return;
  // The fill is cut into the draw's list, which needs the submission bridge
  // whatever else is on.
  rendering::submission::install_requested.store(true, std::memory_order_release);
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  {
    const std::unique_lock lock(state.mutex);
    // Setting Sky to Vanilla since the check above has released the state.
    if (!enhanced.load(std::memory_order_acquire)
        || !rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, std::span(DRAW_RANGES).first(1u),
                                                      std::span(state.draw_constants).first(1u))) {
      return;
    }
    if (state.linear_wrap == nullptr) {
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      rendering::d3d11_resources::CreateSampler(device.Get(), D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, &state.linear_wrap);
    }
    context->PSGetShaderResources(DRAW_INPUT_SLOTS[2], 1u, state.draw_inputs[2].ReleaseAndGetAddressOf());
  }
  const auto fill = [](reshade::api::command_list* immediate, const rendering::submission::Execution& /*execution*/) {
    const std::unique_lock lock(state.mutex);
    // The map's far fog and ground take their light from a sun draw's constants.
    if (!enhanced.load(std::memory_order_acquire) || state.draw_constants[0] == nullptr || state.sun_constants[0] == nullptr) return;
    const auto saved = rendering::d3d11_compute_state::Capture(immediate);
    sky::FillEnvironment(reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native()),  // NOLINT(performance-no-int-to-ptr)
                         std::array<ID3D11Buffer*, 5>{state.draw_constants[0].Get(), nullptr, nullptr, state.sun_constants[0].Get(), state.sun_constants[1].Get()},
                         std::array<ID3D11ShaderResourceView*, 4>{nullptr, nullptr, state.draw_inputs[2].Get(), nullptr}, state.linear_wrap.Get(), 1.f);
    rendering::d3d11_compute_state::Restore(immediate, saved);
  };
  // Until the next Present installs the bridge, the map waits.
  if (rendering::submission::Device() != nullptr && !rendering::submission::Schedule(cmd_list, {.run = fill})) {
    static std::atomic_flag reported = {};
    if (!reported.test_and_set()) {
      reshade::log::message(reshade::log::level::warning, "MgsvClouds: could not insert the sky environment map's fill into a command list; that list does not refresh the map.");
    }
  }
}

inline bool IsPortBound(reshade::api::command_list* /*cmd_list*/) {
  return displaced_inputs.active;
}

inline void OnCloudDrawn(reshade::api::command_list* cmd_list) {
  displaced_inputs.Restore(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
}

// The shadow map while the cloud draw keeps it filled, otherwise null.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetShadowMap() {
  const std::shared_lock lock(state.mutex);
  if (!state.last_fill.has_value() || std::chrono::steady_clock::now() - *state.last_fill > SHADOW_LIFETIME) return nullptr;
  return state.shadow_input;
}

// Draw callbacks of the game's sun shaders, with and without shadow maps (the
// second kind lights what lies past the cascades). The main view's draw gives
// the shadow pass its light, and gets the shadow map and the port that reads
// it. Every draw's SHADOW_SLOT holds the map or nothing, since a port can run
// for another reason and reads the slot. A draw with a third or fourth
// target keeps the game's shader, since the ports write extra outputs there.
inline void OnSunDraw(reshade::api::command_list* cmd_list) {
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  std::array<ID3D11RenderTargetView*, 4> targets = {};
  context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), nullptr);
  for (auto* target : targets) {
    if (target != nullptr) {
      target->Release();
    }
  }
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadow;
  if (targets[2] == nullptr && targets[3] == nullptr && enhanced.load(std::memory_order_acquire) && engine::views::IsPresentedMainView(engine::views::GetScope().owner)) {
    std::unique_lock lock(state.mutex);
    // Setting Sky to Vanilla since the check above has released the state.
    const bool copied = enhanced.load(std::memory_order_acquire)
                        && rendering::d3d11_constants::CopyConstants(context, &ID3D11DeviceContext1::PSGetConstantBuffers1, SUN_DRAW_RANGES, state.sun_constants);
    lock.unlock();
    if (copied) {
      shadow = GetShadowMap();
    }
  }
  displaced_shadow_input.Replace(context, {shadow.Get()});
  shadow_bound = shadow != nullptr;
}

inline void OnSunDrawn(reshade::api::command_list* cmd_list) {
  displaced_shadow_input.Restore(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  shadow_bound = false;
}

}  // namespace mgsv::atmosphere::clouds

#endif  // RENODX_GAMES_MGSV_ATMOSPHERE_CLOUDS_RUNTIME_HPP_
