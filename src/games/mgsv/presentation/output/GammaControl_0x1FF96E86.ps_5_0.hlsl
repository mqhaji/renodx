// Port of the native gamma control pass that writes the final image. Under RenoDX, the mod
// tetrahedrally samples the display-encoded 64x64x64 tonemap LUT (HDR: BT.2020 PQ at Game
// Brightness; SDR: BT.709 gamma 2.2), applying film grain only when enabled. Under Vanilla, the
// native gamma curve and swap-chain encode run as before. The UI layer goes to two more outputs,
// its color and the share of the scene it leaves, which the blend at Present puts over the scene
// after ReShade's effects (presentation/output/ui_compose.hpp).
#include "../../rendering/game_shader_common.hlsli"
#include "swap_chain_encoding.hlsli"

Texture2D<float4> inImage : register(t0);
// The UI layer (presentation/output/ui_layer.hpp): the UI's color, and in alpha
// how much of the scene shows through it. Without UI it holds color 0 and alpha
// 1. An image without a layer has none bound.
Texture2D<float4> ui_layer : register(t1);
// The layer's tint: per-channel factors from UI that multiplies the scene. 1 without such UI;
// bound with the layer.
Texture2D<float4> ui_tint : register(t2);
// Shared 128x128x32 two-channel IS-FAST blue noise array for 10-bit output dithering.
Texture2DArray<float2> dither_noise : register(t3);
// Baked 64x64x64 display-encoded tonemap LUT (tonemap/lut.hpp).
Texture3D<float4> tonemap_lut : register(t4);

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 image : SV_Target0,
    out float4 ui_color : SV_Target1,
    out float4 ui_share : SV_Target2) {
  const float2 uv = ViewToTextureCoordinate(texcoord);
  float4 scene = inImage.Sample(g_samplerLinear_Clamp, uv);

  // The image holds the scene sRGB-encoded and not yet tone mapped, with what the game draws into it
  // after post-processing (target markers, overlay models), so those are tone mapped with it.
  float3 encoded_scene;
  [branch]
  if (RENODX_TONE_MAP_TYPE != 0.f) {
    const float3 exposed = max(renodx::color::srgb::DecodeSafe(scene.rgb) * RENODX_TONE_MAP_EXPOSURE, 0.f);
    const float3 pq_in = renodx::color::pq::EncodeSafe(exposed, TONEMAP_LUT_PQ_REF_NITS);
    encoded_scene = renodx::lut::SampleTetrahedral(tonemap_lut, pq_in, TONEMAP_LUT_SIZE);
    // Film grain lives here and not in FXAA, which some engine modifications turn off.
    [branch]
    if (CUSTOM_FILM_GRAIN_STRENGTH != 0.f) {
      if (RENODX_SWAP_CHAIN_OUTPUT_PRESET == renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_SDR) {
        float3 linear_scene = renodx::color::gamma::DecodeSafe(encoded_scene, 2.2f);
        linear_scene = renodx::effects::ApplyFilmGrain(linear_scene, uv, CUSTOM_FILM_GRAIN_RANDOM, CUSTOM_FILM_GRAIN_STRENGTH * 0.03f, 1.f);
        encoded_scene = renodx::color::gamma::EncodeSafe(linear_scene, 2.2f);
      } else {
        float3 linear_scene = renodx::color::bt709::from::BT2020(renodx::color::pq::DecodeSafe(encoded_scene, RENODX_DIFFUSE_WHITE_NITS));
        linear_scene = renodx::effects::ApplyFilmGrain(linear_scene, uv, CUSTOM_FILM_GRAIN_RANDOM, CUSTOM_FILM_GRAIN_STRENGTH * 0.03f, 1.f);
        encoded_scene = renodx::color::pq::EncodeSafe(renodx::color::bt2020::from::BT709(linear_scene), RENODX_DIFFUSE_WHITE_NITS);
      }
    }
  } else {
    float3 linear_scene = renodx::color::srgb::DecodeSafe(scene.rgb);
    linear_scene = (RENODX_GAMMA_CORRECTION != 0.f)
                       ? saturate(renodx::color::correct::GammaSafe(linear_scene))
                       : saturate(linear_scene);
    if (CUSTOM_FILM_GRAIN_STRENGTH != 0.f) {
      linear_scene = renodx::effects::ApplyFilmGrain(linear_scene, uv, CUSTOM_FILM_GRAIN_RANDOM, CUSTOM_FILM_GRAIN_STRENGTH * 0.03f, 1.f);
    }
    // The encode below takes UI Brightness as white.
    linear_scene *= RENODX_DIFFUSE_WHITE_NITS / RENODX_GRAPHICS_WHITE_NITS;
    // Encoded again as the game's image was, for the UI blend.
    if (RENODX_GAMMA_CORRECTION) {
      scene.rgb = renodx::color::gamma::EncodeSafe(linear_scene);
    } else {
      scene.rgb = renodx::color::srgb::EncodeSafe(linear_scene);
    }
    encoded_scene = EncodeForSwapChain(scene.rgb);
  }

  image = float4(DitherForSwapChain10Bit(encoded_scene, position.xy, dither_noise, CUSTOM_DITHER_STRENGTH), saturate(scene.a));

  // The blend at Present computes ui_color + ui_share x scene on the scene's values above, which are
  // encoded as the game's were when it blended its UI. An unbound layer reads as alpha 0, which would
  // hide the scene, so without one the outputs leave the scene as it is.
  ui_color = float4(0.f, 0.f, 0.f, 1.f);
  ui_share = 1.f;
  float2 ui_size;
  ui_layer.GetDimensions(ui_size.x, ui_size.y);
  if (ui_size.x != 0.f) {
    const float4 ui = ui_layer.SampleLevel(g_samplerLinear_Clamp, uv, 0.f);
    ui_color.rgb = ui.rgb;
    ui_share.rgb = ui.a * ui_tint.SampleLevel(g_samplerLinear_Clamp, uv, 0.f).rgb;
  }
}
