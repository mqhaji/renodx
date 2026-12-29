# Render Targets, View Formats, and Color Domains

This note describes how unmodified *Metal Gear Solid V: The Phantom Pain* (retail build 1.0.15.4) defines, aliases, tracks, and interprets render targets, DXGI view formats, and color transfer functions across the frame. Every statement applies to the unmodified game unless flagged as a code cross-check note.

## `RenderTargetParameter` Layout

The engine creates every render target—on initial creation and on every resize—in `fox::gr::dg::RenderTargetDx11::Initialize` (`0x1402B2F90`, RVA `0x2B2F90`) from a `0x40`-byte `fox::gr::dg::RenderTargetParameter` struct. `[decompile]`

| Offset | Type / Size | Field / Meaning |
|---|---|---|
| `+0x00` | `uint64_t` | Name (`StringId`); low 48 bits (`& 0xFFFFFFFFFFFF`) are the StrCode64 hash of the target name. `[decompile]` |
| `+0x08` | `uint32_t` | Unknown metadata field. `[decompile]` |
| `+0x0C` | `uint32_t` | Width in pixels. `[decompile]` |
| `+0x10` | `uint32_t` | Height in pixels. `[decompile]` |
| `+0x14` | `uint32_t` | Format code (verified as `PARAMETER_FORMAT_CODE = 0x14` in `src/games/mgsv/engine/build.hpp`). `[decompile]` |
| `+0x18` | `uint32_t` | MSAA setting: `0` = 1 sample, `1` = 2 samples, `2` = 4 samples. `[decompile]` |
| `+0x1C` | `uint32_t` | Kind: `1` = render target with shader view, `2` = extra CPU readback texture, `3` = read-only depth. `[decompile]` |
| `+0x20` | `uint32_t` | Render-target/depth view sRGB flag (`1` selects the sRGB view format). `[decompile]` |
| `+0x28` | `uint32_t` | Shader-resource view sRGB flag (`1` selects the sRGB view format). `[decompile]` |
| `+0x2C` | `uint32_t` | Comparison-sampler flag. `[decompile]` |
| `+0x30` | `uint32_t` | Alias handle (points to the plain target handle for `_SRGB` entries). `[decompile]` |
| `+0x38` | `uint32_t` | Flags (bit `0` adds `D3D11_BIND_UNORDERED_ACCESS`). `[decompile]` |

Note that callers reuse a single stack or static `RenderTargetParameter` across multiple targets, and the resource manager compares its stored copy when a target name is created more than once. `[decompile]`

## Format Codes and DXGI View Selection

Three switch functions in `DgRenderBufferDx11` map `RenderTargetParameter+0x14` to DXGI formats: `[decompile]`

| Retail Address | Function | Output |
|---|---|---|
| `0x1402B29D0` (RVA `0x2B29D0`) | `fox::gr::dg::GetBufferFormatFromParameter` | Texture creation format (typeless for 8-bit color and depth; prologue checks `format_code <= 0x0D` via `cmp eax, 0x0D; ja`). `[decompile]` |
| `0x1402B2B80` | `GetTargetFormatFromParameter` | Render-target view (RTV) or depth-stencil view (DSV) format; `+0x20 == 1` picks the sRGB RTV view. `[decompile]` |
| `0x1402B2CB0` | `GetTextureFormatFromParameter` | Shader-resource view (SRV) format; `+0x28 == 1` picks the sRGB SRV view. `[decompile]` |

Key format-code invariants in `RenderTargetDx11::Initialize` (`0x1402B2F90`): `[decompile]`

- Format codes `10`, `11`, and `12` are treated as depth-stencil targets. `[decompile]`
- Format code `1` creates a typeless `B8G8R8A8` texture (`B8G8R8A8_TYPELESS`) paired with either `B8G8R8A8_UNORM` or `B8G8R8A8_UNORM_SRGB` views depending on `+0x20` and `+0x28`. `[decompile]`
- Format code `6` creates an `R16G16B16A16` typeless texture with `R16G16B16A16_FLOAT` views; float formats ignore the sRGB flags. `[decompile]`
- Every format code without an explicit case—including `1` and `5`—falls back to a `B8G8R8A8` target. `[decompile]`
- Nineteen functions call `RenderTargetManager::CreateResource` (`0x140242620`, RVA `0x242620`) to allocate named targets. `[decompile]`

## `_SRGB` Aliases Sharing One Texture

In the unmodified game, every `_SRGB` resident name is a separate entry in the render-target manager table created by `createRenderBuffer` (`0x14027B550`). Its parameter sets `alias` (`+0x30`) to the plain entry's handle and sets both view flags (`+0x20` and `+0x28`) to `1`. The plain entry and the `_SRGB` entry therefore wrap the exact same underlying `ID3D11Resource`; the renderer chooses hardware sRGB conversion simply by looking up the `_SRGB` handle or the plain handle. `[decompile]` `[capture]`

- `PRIMARY_COLOR_BUFFER` (`0x90EBFD910903`) and its `_SRGB` alias (`0x93E5B5BF4BF3`) share one `B8G8R8A8_TYPELESS` texture. Deferred composition writes through the `_SRGB` RTV (`B8G8R8A8_UNORM_SRGB`), while nearly every later pass writes through the plain `UNORM` RTV and encodes sRGB in shader code. `[decompile]` `[capture]`
- `TEMPORARY_OUTPUT` (`0x7D7461002EB9`) and its `_SRGB` alias (`0x072BA1800391`) share one `B8G8R8A8_TYPELESS` texture holding copies of scene color. `[decompile]` `[capture]`
- `BLOOM_TEXTURE_LINEAR` (`0x291B12D22FD6`) and `BLOOM_TEXTURE` (`0xE72182C2F7FC`) share the first bloom working texture; a second bloom working texture (`0x95727B067FAB`, reused by depth of field for control data) has `_SRGB` alias `0x084C86FE904E`. `[decompile]` `[capture]`
- `DEPTH_BUFFER` (`0x5DD84A404FCB`) also has a read-only alias that omits a shader-resource view. `[decompile]`

## Render-Target Resource Manager Table

All resident and runtime-named render targets live in `fox::gr::ResourceManagerBase<RenderTargetResource>::m_instance` at `0x142B73428` (RVA `0x2B73428`, verified as `RENDER_TARGET_MANAGER` in `src/games/mgsv/engine/build.hpp`). `[decompile]`

| Structure | Offset | Field / Meaning |
|---|---|---|
| Manager singleton | `+0x08` | Pointer to entry array (`RESOURCE_MANAGER_ENTRIES`). `[decompile]` |
| Manager singleton | `+0x14` | Number of entries in use (`RESOURCE_MANAGER_USED`). `[decompile]` |
| Table entry (stride `0x70`) | `+0x08` | Target name (`StringId`, StrCode64 in low 48 bits). `[decompile]` |
| Table entry | `+0x20` | Embedded `RenderTargetDx11` object. `[decompile]` |
| Table entry | `+0x28` | Copy of `RenderTargetParameter` (`RESOURCE_ENTRY_PARAMETER`). `[decompile]` |
| `RenderTargetDx11` | `+0x40` | Pointer to `gn` texture wrapper (`RENDER_TARGET_TEXTURE`). `[decompile]` |
| `RenderTargetDx11` | `+0x50` | Pointer to `gn` shader-resource view wrapper (`RENDER_TARGET_SHADER_VIEW`). `[decompile]` |
| `gn` texture wrapper | `+0x10` | `ID3D11Resource*` (`TEXTURE_RESOURCE`). `[decompile]` |
| `gn` shader-view wrapper | `+0x08` | `ID3D11ShaderResourceView*` (`SHADER_VIEW_OBJECT`). `[decompile]` |

Handle decoding in `RenderTargetManager::RestoreHandleWithResize` (`0x140242AC0`, RVA `0x242AC0`): `(handle & 0x7F) == 0x0B` identifies a render-target handle (`HANDLE_TYPE_MASK = 0x7F`, `HANDLE_TYPE_RENDER_TARGET = 0x0B`), and `index = handle >> 17` (`HANDLE_INDEX_SHIFT = 0x11`) indexes into the `0x70`-byte entry array. `[decompile]`

`src/games/mgsv/engine/build.hpp` verifies `RESOURCE_MANAGER_USED` at `+0x14`. `src/games/mgsv/engine/render_targets.hpp` tracks 16 entries in `FLOAT_TARGETS`: the 13 upgraded engine targets plus 3 private replacement targets (`RENODX_MOTION_BLUR_0` `0x5DB5220066ED`, `RENODX_MOTION_BLUR_1` `0x67B86CEA6100`, and `RENODX_SCENE_COPY` `0x1DDB85A4EE59`). `[decompile]`

## Key Named Targets and the `GBUFFER_VELOCITY` Misnaming

The table below collects the target hashes verified by StrCode64 and runtime inspection. Runtime scenes such as the ACC contain roughly 126 entries in the manager table, of which 53 resolve to static strings in the executable and the remainder are named dynamically from text not present in the executable. `[capture]` `[decompile]`

| StrCode64 (48-bit) | Runtime Role / Notes |
|---|---|
| `0x90EBFD910903` / `0x93E5B5BF4BF3` | `PRIMARY_COLOR_BUFFER` and `_SRGB` alias (main scene color, `B8G8R8A8_TYPELESS` natively). `[decompile]` `[capture]` |
| `0x7D7461002EB9` / `0x072BA1800391` | `TEMPORARY_OUTPUT` and `_SRGB` alias (copy of scene color for SSR, refractions, droplets, late tonemap). `[decompile]` `[capture]` |
| `0x5DD84A404FCB` | `DEPTH_BUFFER` (G-buffer depth). `[decompile]` `[capture]` |
| `0xFE772C3902FD` | `GBUFFER_MATERIAL` — target written by G-buffer velocity passes (`0x9815404F`, `0x58C10658`) for object motion. `[capture]` |
| `0x803A4617E25D` | Unnamed target written by `MotionBlurCameraVelocity` (`0xA13321B6`) for combined camera/object motion. `[capture]` |
| `0x49478BB4864F` / `0x56D9DC1D8044` | Two 256×16 color-grading LUTs created from the same parameter; `ColorCorrection` blends into them. `[capture]` |
| `0x291B12D22FD6` / `0xE72182C2F7FC` | `BLOOM_TEXTURE_LINEAR` and `BLOOM_TEXTURE` (`_SRGB`). `[capture]` |
| `0x95727B067FAB` / `0x084C86FE904E` | Second bloom working image and its `_SRGB` alias (shared with DoF control data). `[capture]` |
| `0x2B60105D25B4` | Final bloom result sampled by late `Tonemap` (`0xE04D1471`). `[capture]` |
| `0x80726D23BE27` | Exposure meter source image (already float natively). `[capture]` |
| `0xD65871AB6B08` | Fog volume atlas: 128 depth slices arranged as a `32 × 4` tile grid, `16 × 64` cells per slice (`512 × 256` total). `[decompile]` `[capture]` |
| `0xB170EE7402F8` / `0x9609073845A4` | `TEMPORARY_HALF_RGBA32_0` / `_1` (shared between 8-bit SSAO packed depth, DoF parameters, and motion blur). `[capture]` |
| `0x2E6254704542` | `TEMPORARY_FULL_RGBA32_0` (shared between raw 8-bit rain G-buffer copies, DoF final composite, and full-size motion blur). `[capture]` |

The community decompile database misnames global `0x1429E6B30` as `GBUFFER_VELOCITY`. Checking StrCode64 against runtime captures proves it is not `GBUFFER_VELOCITY` at runtime: the G-buffer velocity passes write `GBUFFER_MATERIAL` (`0xFE772C3902FD`), and `MotionBlurCameraVelocity` writes unnamed target `0x803A4617E25D`. `[capture]` `[decompile]`

Because `TEMPORARY_FULL_RGBA32_0` and `TEMPORARY_HALF_RGBA32_0/_1` are shared across both 8-bit data writes (rain G-buffer copies, SSAO packed depth, DoF parameters) and color writes (motion blur, DoF final composite), they cannot safely be upgraded to float globally without breaking byte-packed data users. `[capture]`

## Where the Unmodified Scene Leaves Linear Light

Before deferred composition (stage 9), all lighting data is linear, pre-exposed floating-point radiance stored in `RGBA16F` targets. The composition shader names its inputs `NFetchExposuredLAccDiffuse` and `NFetchExposuredLAccSpecular`. G-buffer albedo holds sRGB-encoded reflectance as material data, not light, and every lighting reader decodes it through a `B8G8R8A8_UNORM_SRGB` view. `[shader]` `[capture]`

The exact boundary where scene color leaves linear light is deferred composition (stage 9): `DR_VolFog_TppTonemap` (`0x2EA8F13F`), `DR_TonemapRainFilter` (`0xBDE1F4CD`), `DeferredRenderingFilmic` (`0x410AE8C5`), and their sibling variants multiply albedo by light, apply AO and volumetric fog in linear light, apply the game's tone curve (`TppTonemap` or Uncharted 2 filmic), and write `PRIMARY_COLOR_BUFFER` through a `B8G8R8A8_UNORM_SRGB` view. Hardware applies the linear-to-sRGB transfer on write. `[shader]` `[capture]`

From stage 9 onward, *every* writer of `PRIMARY_COLOR_BUFFER` binds a `B8G8R8A8_UNORM` view and performs explicit sRGB encoding inside its own pixel shader (`GammaCorrection` / `outColorSRGB`). The scene stays sRGB-encoded until `GammaControl` (`0x1FF96E86`, stage 14) decodes it through a `B8G8R8A8_UNORM_SRGB` view and writes the display-encoded `R8G8B8A8_UNORM_SRGB` back buffer. `[shader]` `[capture]`

Note on `Tonemap_0xE04D1471`: the unmodified `Tonemap` shader reads `TEMPORARY_OUTPUT` through a `UNORM` view and *squares* it (a gamma-2.0 approximation, not an sRGB decode). `src/games/mgsv/tonemap/Tonemap_0xE04D1471.ps_5_0.hlsl` contains no `FIX_UNORM_SRGB` block. `[shader]`

## Color-Domain Transitions Across the Unmodified Frame

Domain labels used below: **linear** (no transfer function), **sRGB** (encoded values passed through `UNORM` views or hardware-converted through `_SRGB` views), **tone-mapped** (post-curve values), **display** (swap-chain output), **data** (non-color packed quantities), or **mixed**.

### Rain View (Before Main View)

- **Rain shelter depth capture** (`TppRainFilterDepthCapture` `0x7F9904C8`): writes depth-like shelter values into `PRIMARY_COLOR_BUFFER` through a `UNORM` view; `CopyRenderBuffer` copies them into the 8-bit rain occlusion texture. **Data**, no sRGB conversion. `[capture]` `[shader]`

### Stage 1: Fog Atlas and G-Buffer

- **Fog atlas** (`VolFog_TppVolFog` `0x99BEE81F`): writes in-scattered light and transmittance to `RGBA16F` with no gamma encode/decode annotations. RGB is stored divided by `m_fogParam[1].y`; whether pre-exposure is already applied is unproven. **Linear**. `[shader]` `[capture]`
- **Model/clone material layers** (68 observed `fox3ddf` / `tpp3ddf` G-buffer shaders in the audit): sample BC textures through `UNORM` views, decode with `GammaDecode` (`inSRGB`), blend layers in linear space, and re-encode with `GammaCorrection` before writing `GBUFFER_ALBEDO` through a `B8G8R8A8_UNORM` view. Composition and `CopyBuffer` read albedo through `B8G8R8A8_UNORM_SRGB`. **Data (sRGB-encoded material)**. `[shader]` `[capture]`
- **Terrain materials and decals** (`NewTerrain_*`, `TppSkidmarksDecal`, `DecalOnModel`): carry no gamma annotations in their disassembly, indicating they likely write sRGB-encoded texels directly into `GBUFFER_ALBEDO` through a `UNORM` view. Any albedo blending on decals therefore runs on sRGB-encoded reflectance (blend states unverified in that pass). **Data (sRGB-encoded)**. `[shader]` `[inferred]`

### Stage 2: Half-Resolution Depth, Rain Wetness, Object Motion

- **Rain wetness G-buffer pass** (`TppRainFilterGBufferMaterial` `0x2C230875`): reads an albedo copy through `TEMPORARY_FULL_RGBA32_0_SRGB` (hardware decode to linear), processes it in linear, and re-encodes via `GammaCorrection` (`outColorSRGB`) back into `GBUFFER_ALBEDO` through a `UNORM` view. (In the unmodified game, the authored albedo ratio is `1.0` everywhere, so albedo is unchanged while roughness drops.) **Data with linear math**. `[shader]` `[capture]`
- **Object velocity passes** (`GBufferVelocity` `0x9815404F`, `GBufferMaskedVelocity` `0x58C10658`): write `GBUFFER_MATERIAL` (`0xFE772C3902FD`). **Data**. `[capture]`

### Stages 3–8: AO, Spherical Harmonics, Local Lights, Shadows

- **Camera velocity and native AO**: **Data**. `[capture]`
- **SH sphere maps and ambient lighting** (`SH_SphereMap` `0x0E691525`, `SSLighting2_SH_MultiBlend` `0x4C4D58DA`, `SSLighting2_SH_SkyLight_Encode` `0x4FBDBB39`, `BilateralUpscale2x2` `0x844CE327`): `RGBA16F` targets, no gamma annotations. **Linear**. `[shader]` `[capture]`
- **SH occlusion** (`SSLighting2_SH_Occlusion` `0xCF257ADB`): 8-bit occlusion mask. **Data**. `[capture]`
- **Local lights and shadows**: `SSLighting2_*` and `Lighting_*` accumulate additively into `LIGHTACC_DIFFUSE` and `LIGHTACC_SPECULAR` (`RGBA16F`, **linear, pre-exposed**). Note that `Lighting_*_NA` variants label their outputs `...AccumulationWithoutExposure` in embedded comments; where their exposure factor enters has not been traced. Shadow maps are **data**. `[shader]` `[capture]`

### Stage 9: Sun, Diffuse Hand-Off, Composition, Sky, Forward Models

- **Sun light, diffuse copy (`CopyBuffer` `0xD71E843E`), and skin scatter (`0x6DAF0C4A`, `0xB2601810`)**: `RGBA16F`. **Linear**. `[capture]` `[shader]`
- **Deferred composition** (`DR_VolFog_TppTonemap` `0x2EA8F13F`, `DR_TonemapRainFilter` `0xBDE1F4CD`, `DR_TonemapRainFilter_NoIR` `0x6E29F0AB`, `DR_VolFog_TppTonemap_MD` `0x59B44963`, `DeferredRenderingFilmic` `0x410AE8C5`, `DeferredRenderingFilmic_VolFog` `0xC973024D`): linear in (including linear fog application), tone curve (`TppTonemap` or Uncharted 2 filmic), hardware sRGB out via `B8G8R8A8_UNORM_SRGB`. Note also four unobserved/unverified variants (`0xEF64DAEB` `DeferredRendering`, `0xCAE40369` `DeferredRendering_VolFog`, `0x4B10100E` `DeferredRenderingTone`, `0xB42DC0EF` `DeferredRenderingTone_GVFog`) listed in `src/games/mgsv/shaders.hpp`. **Linear → tone-mapped sRGB**. `[shader]` `[capture]`
- **Sky** (`Sky_Draw_TppBaked` `0x9EC71292`, `Sky_Draw_Tpp` `0x1BCEA8E0`, `Sky_Draw_TppNoSky` `0x75B74D23`): linear sky light, `TppTonemap`, shader `GammaCorrection` sRGB encode, written through a `UNORM` view. **Linear → tone-mapped sRGB**. `[shader]` `[capture]`
- **Forward-shaded models** (`fox3dfw_*`, `tpp3dfw_*`, e.g. `fox3dfw_lambert` `0x6E13C5A5`): shade in linear using `GetCurrentExposureValue`, apply fog in linear, encode with `GammaCorrection`, premultiply alpha against the encoded RGB, and blend into `B8G8R8A8_UNORM` with *no* tone curve (clipping at `1.0` while composition and sky shoulder-compress). **Gamma-domain blend**. `[shader]` `[capture]`

### Stage 10: Reflections and First Primitive Pass

- **Native SSR chain**: `LocalReflection` (`0xD6714838`) and `LocalReflectionTPP` (`0xA621C684`) sample `TEMPORARY_OUTPUT_SRGB` (hardware decode to linear) and write SSR level 0 through an sRGB view; the five-level `blur_Gaussian1D_X` (`0x7B69DE2B`) / `blur_Gaussian1D_Y` (`0xE135BBD1`) / `HalfDownSample` (`0x051711F2`) pyramid reads and writes 8-bit sRGB views; `LocalReflectionAddBuffer` (`0xDC3A84C3`) samples both through sRGB views, composes in linear, encodes with `GammaCorrection`, and writes `PRIMARY_COLOR_BUFFER` through a `UNORM` view. All SSR *math* is linear, even though storage is 8-bit sRGB. `[shader]` `[capture]`
- **First primitive pass**: lit particles (`Prim_Poly_LitDP*`), Fourier ocean, and cloud dome (`tpp3dfw_constant_sky` `0x5333C257`, `tpp3dfw_generativeClouds` `0x22DC672A`). Shaders decode textures (`GammaDecode`), evaluate lighting/fog (plus `TppTonemap` on the ocean and clouds), encode sRGB (`GammaCorrection`), and write through `UNORM` views. Particles soft-blend in sRGB (**gamma-domain blend**); ocean draws are inferred opaque. `[shader]` `[capture]` `[inferred]`

### Stage 11: Scene Copy and Transparent Effects

- **Scene copy into `TEMPORARY_OUTPUT`**: straight sRGB-to-sRGB copy with no math. `[capture]`
- **Second primitive pass**: rivers, liquids, rain, smoke, fire, footprints, scorch decals, and sorted forward models (`Primitive_TppFx*`, `Prim_Poly_*`, `Prim_Trail_*`, `Primitive_Liquid*`). Every shader encodes sRGB (`outColorSRGB` / `GammaCorrection`) and blends through a `UNORM` view; refracting shaders sample `TEMPORARY_OUTPUT` through a `UNORM` view (encoded color). **Gamma-domain blend and refraction**. `[shader]` `[capture]`
- **Thermography markers**: write `outColorSRGB` into the scene (blend state not read). **Gamma-domain blend**. `[shader]` `[inferred]`

### Stage 12: Exposure, Bloom, Depth of Field, 2D Shrink

- **Exposure**: `CopyRenderBuffer` copies linear `LIGHTACC_DIFFUSE` into the exposure source (`0x80726D23BE27`), and `Tonemap_Lum_Lacc` (`0x96BE4659`) meters it. **Linear**; never touches encoded scene color. `[shader]` `[capture]`
- **Bloom and lens flares**: the two `CopyReductionX4` (`0x72C1D157`) reductions read and write `UNORM` views, averaging **sRGB-encoded** values (**gamma-domain averaging**). `TonemapBrightpass` (`0x463195C2`), `blur_kawase` (`0x9BE51873`), `SSLensFlarePass1` (`0x1AC1A5EF`), `SSLensFlarePass2` (`0x265053A6`), and the final bloom `CopyRenderBuffer` (`0x83272BCB`) all bind sRGB views, so everything *after* the two reductions executes in **linear**. `[shader]` `[capture]`
- **Depth of field**: `DOF_ScatterBakeFirst` (`0xFE1DC3F8`) decodes all four scene taps (`inSRGB` / `GammaDecode`); sprites, gather, and near/far composites run on float buffers; `DOF_ScatterCompositeFinal` (`0xFC5542BB`) decodes the sharp copy, composites in linear, and re-encodes sRGB. **Linear math** (operating on tone-mapped values when the early curve ran). `[shader]` `[capture]`
- **2D shrink** (`DRAW2D_SHRINK`): `ColorDownsample` (`0xDCC53B84`) reads `TEMPORARY_OUTPUT` through a `UNORM` view into an 8-bit quarter buffer, and `Primitive_TppDroplets` (`0x9DCDE1E2`, no gamma annotations) refracts it into `SHRINK_HALF_COLOR` through a `UNORM` view. **Gamma-domain downsample and refraction**. `[shader]` `[capture]`

### Stage 13: Motion Blur, Color Grading, Late Tonemap, FXAA, UI

- **2D shrink composite**: `CopyRenderBuffer` reads `SHRINK_HALF_COLOR` through a `UNORM` view into `PRIMARY_COLOR_BUFFER`. **sRGB** (blend state inferred `One/SrcAlpha` from captures). `[capture]` `[inferred]`
- **Motion blur**: `MotionBlurMcGuire` (`0xBFC7D3C2`) reads and writes `TEMPORARY_HALF_RGBA32_*` through `UNORM` views with no gamma annotations. **Gamma-domain blur**. `[shader]` `[capture]`
- **LUT blending** (`ColorCorrection_BlndLut_Tex_Tex` `0xCA7F0E3D`): interpolates 256×16 lookup tables containing gamma-encoded output colors. **Data**. `[shader]` `[capture]`
- **Late tonemap** (`Tonemap` `0xE04D1471`): reads `TEMPORARY_OUTPUT` through a `UNORM` view, squares it (gamma-2.0 decode), blends bloom (sampled through an sRGB view, thus linear) via `lerp(scene, 1, min(0.5, bloom))` in that squared domain, indexes the grading LUT by `sqrt(...)`, and writes the LUT's gamma-encoded output through a `UNORM` view. **Squared-domain bloom blend + LUT encode**. `[shader]` `[capture]`
- **FXAA** (`0x900968FF`): reads and writes `PRIMARY_COLOR_BUFFER` through `UNORM` views. **Gamma-domain filter**. `[capture]` `[shader]`
- **Target markers (`OVERLAY_MODEL`), HUD, and menus (`DRAW2D`)**: alpha-over (`SrcAlpha/InvSrcAlpha`) and additive (`SrcAlpha/One`) blends into `B8G8R8A8_UNORM`. **Gamma-domain blend**. `[capture]`

### Stage 14: Display Encode

- **`GammaControl`** (`0x1FF96E86`): reads `PRIMARY_COLOR_BUFFER` through `B8G8R8A8_UNORM_SRGB` (hardware decode to linear), applies the game's display gamma curve, and writes the `R8G8B8A8_UNORM_SRGB` back buffer with no blending. **Linear → display**. `[capture]` `[shader]`

## Summary: Gamma-Domain vs. Linear-Domain Math

Passes that perform color math (blending, filtering, or averaging) directly on sRGB-encoded (or squared) values in the unmodified game: `[shader]` `[capture]`

1. Forward-shaded models (stage 9): glass, water covers, emissive models.
2. First primitive pass (stage 10): lit particles.
3. Second primitive pass (stage 11): rivers, liquids, rain, smoke, fire, decals, sorted forward models, and scene-copy refraction.
4. Thermography markers (stage 11).
5. Bloom's first two `CopyReductionX4` downsamples (stage 12).
6. 2D shrink downsample, droplet refraction, and composite (stages 12–13).
7. `MotionBlurMcGuire` gather (stage 13).
8. Late `Tonemap`'s bloom blend (stage 13, gamma-2.0 squared domain).
9. `FXAA` (stage 13).
10. Target markers, HUD, and menus (stage 13).

Passes that already execute their math in linear light (even when storing encoded sRGB between stages): deferred composition and volumetric/distance fog, the entire native SSR trace/blur/composite chain, the bloom bright pass/Kawase blurs/lens flares, depth of field, and exposure metering. `[shader]` `[capture]`

## Unproven Details

- Whether the fog atlas and forward shaders' fog terms carry scene exposure, and where `Lighting_*_NA` lights apply exposure. `[inferred]`
- Exact blend states of decals, ocean, sky, thermography, and the 2D shrink composite (only UI blend states were directly verified from captures). `[inferred]`
- Terrain materials writing sRGB texels directly into `GBUFFER_ALBEDO` (inferred from absence of gamma annotations in disassembly). `[inferred]`
- View formats of uncaptured slots: unfiltered/debug primitives, front-most 2D, clones, rare decal slots, and `Draw2D_Tpp*` camera filters. `[inferred]`
