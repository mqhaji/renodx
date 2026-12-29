# Shader Catalog, Embedded Source, and Bytecode Equivalence

This note documents how unmodified *Metal Gear Solid V: The Phantom Pain* (retail build 1.0.15.4, DirectX 11) organizes its pixel and compute shader catalog, stores duplicate twin hashes, embeds preprocessed HLSL source in DXBC debug data, and names shader permutations. Every factual claim describes the unmodified game unless noted against repository code.

## Shader Catalog Structure and Duplicate Twin Hashes

The retail executable selects engine shaders by 48-bit StrCode64 hashes or name strings inside resource-table constructors (`*Resources::*Resources`, `InitResource`, `DgDx11::Init*`), storing handles into resource-table fields that draw code later binds. Material shaders have no direct code references in the executable and are selected by asset data. `[decompile]` `[game files]`

- The dumped retail shader set contains **1,591** game shaders (`1,589` ASM dumps in the earlier material/domain scans; two shaders differ between the two dump inventories). `[shader]`
- Across **1,427** distinct source names in the catalog, **161** names appear twice as **twin hashes**: identical instructions, identical resource bindings, and identical signatures compiled into two separate bytecode blobs with different CRC32 hashes. At runtime the engine executes one hash from each pair, and which hash runs is not predictable from the name alone. `[shader]` `[capture]`
- Catalog family counts observed in the retail dump: **149** `fox3ddf` and **36** `tpp3ddf` deferred pixel shaders; **29** `fox3dfw` and **19** `tpp3dfw` forward pixel shaders; **174** pixel shaders reading the volumetric fog atlas (including **7** sky, cloud, star, and moon shaders that sample only the far slice); **19** water shader names across **38** hashes (**12** river variants of one source, **2** marsh, **3** Fourier ocean, **1** 24-hour ocean, **1** base ocean); and **17** deferred light shaders sampling the shared 3D specular-power table `g_lut2`. `[shader]` `[game files]`

Representative twin pairs verified against `src/games/mgsv/shaders.hpp`, `src/games/mgsv/water/ocean.hpp`, and `src/games/mgsv/water/river.hpp`: `[shader]` `[capture]`

| Source Name | Hash A | Hash B | Notes |
|---|---|---|---|
| `Primitive_TppFourierOceanHQ` | `0x1A96649E` | `0xBA3880D3` | `0xBA3880D3` observed running in retail captures. `[capture]` |
| `Primitive_TppFourierOceanLQ` | `0x42D27394` | `0xE2A104C7` | `0xE2A104C7` observed running in retail captures. `[capture]` |
| `Primitive_TppFourierOceanFill` | `0xEBCBED4E` | `0xE4387947` | `0xE4387947` observed running in retail captures. `[capture]` |
| `Primitive_Tpp24hOcean` | `0x52398872` | `0x51BA0392` | Neither observed in the reference captures. `[capture]` |
| `Primitive_TppBaseOcean` | `0xC15B18F4` | `0x0092C258` | Neither observed in the reference captures. `[capture]` |
| `tpp3dfw_WormholeBigThingsMoving` | `0x2B479DA0` | `0xE9351D6A` | `0xE9351D6A` observed running in retail captures. `[capture]` |
| `tpp3dfw_Wormhole` | `0xC4B7795C` | `0x91C4A87A` | Twin registered in `shaders.hpp`. `[shader]` |
| `tpp3dfw_WormholeForBigThings` | `0x2B7E283E` | `0xC4BE6ECB` | Twin registered in `shaders.hpp`. `[shader]` |
| `tpp3dfw_WormholeMovingEffect` | `0xE847AD2B` | `0x9E5DECF7` | Twin registered in `shaders.hpp`. `[shader]` |
| `Primitive_TppSandWind` | `0x49CCEBC1` | `0xCC05FAFC` | Twin registered in `shaders.hpp`. `[shader]` |
| `Primitive_TppFxSmoke_Sandstorm` | `0xA23B6204` | `0x5F1C8F6B` | Twin registered in `shaders.hpp`. `[shader]` |
| `Prim_Poly_FastDraw_SSky` | `0xB4AF3A07` | `0xB26F03DB` | Twin registered in `shaders.hpp`. `[shader]` |
| `Prim_Poly_FastDraw_SSky_VF` | `0x60A50F81` | `0x5617D364` | Twin registered in `shaders.hpp`. `[shader]` |
| `TppFireLights` | `0xB86A5342` | `0x23FFA1CC` | Twin registered in `shaders.hpp`. `[shader]` |
| Emissive particle (`Prim_Poly_*`) | `0x3C0926F2` | `0x5102BECC` | Twin registered inline in `shaders.hpp`. `[shader]` |
| `Prim_TppRiverModelShHnmRpl` | `0x66C42673` | `0xA9707908` | River family (`river.hpp`, half-normal `Hnm`). `[shader]` |
| `Prim_TppPrimRiverModelShHnm` | `0xB2A25A29` | `0x58320B3D` | River family (`river.hpp`). `[shader]` |
| `Prim_TppPrimRiverTlHnmRpl` | `0x923A5659` | `0x29608C84` | River family (`river.hpp`). `[shader]` |
| `Prim_TppPrimRiverTlHnm` | `0x8BE28A89` | `0xE5F7F3CE` | River family (`river.hpp`). `[shader]` |
| `Prim_TppPrimRiverOlHnm` | `0x4B890532` | `0x4EB7421F` | River family (`river.hpp`). `[shader]` |
| `Prim_TppPrimRiverDownwHnm` | `0x8BA31473` | `0x3172782D` | River family (`river.hpp`). `[shader]` |

All of the twin pairs above are registered under *both* hashes in `src/games/mgsv/shaders.hpp`, `src/games/mgsv/water/ocean.hpp`, and `src/games/mgsv/water/river.hpp`. `[shader]`

For rivers specifically, the six variants that read half-normal maps (alpha = X, green = Y, suffix `Hnm`) are the ones used on PC; the six plain-normal-map river variants never draw on PC. `[capture]` `[shader]`

## Embedded HLSL Source in DXBC Debug Data

Retail DX11 shaders were built with HLSL compiler **9.29.952.3111** (`D3DCompiler_43.dll`), with optimization disabled and debug information enabled. `[shader]`

- The DXBC `SDBG` chunk (`D3D10_SHADER_DEBUG_INFO`) embeds the **entire preprocessed HLSL source file** after all `#include` expansions: engine headers, node functions with platform `#ifdef` blocks, and the generated `ps_main` entry point. `[shader]`
- Disassembly also retains `#line` directives pointing to the original release build path (for example, `GrModelShaders_dx11_win64\Release\SunLight_DL_CS_ES_ps.hlsl`) and debug variable names prefixed with their node name (such as `NGetLightParam_getLightParam_outLightDir`). `[shader]`
- Out of **115** inspected retail ports, **114** carry embedded `SDBG` source; only **`Fxaa` (`0x900968FF`)** lacks it. `[shader]`
- Japanese comment bytes embedded inside `SDBG` cause `D3DCompiler_43.dll` to fail outside a Japanese system locale; replacing non-ASCII comment bytes with `?` allows clean compilation without changing tokens. `[shader]`
- Shaders are authored as **node graphs**. `main` / `ps_main` wires typed nodes (`screenToTextureCoordinate`, `getGeometryParam`, `getViewPos`, `getLightParam`, `lightCalculate`, `composit`, `envComposit`, `writeLightDiffuseAccumulation`) that call library helpers (`DecodeViewSpaceNormal`, `ReconstructViewPos2`, `CalcSpotConeCutoff`, `EncodeAliasHDRColor`). Permutations differ primarily in which nodes are wired in `ps_main` and which preprocessor switches are active. `[shader]`

## Build Defines by Shader Family

Compiling extracted `SDBG` sources with entry `ps_main`, `D3DCompiler_43.dll`, debug enabled, and optimization skipped reproduces the retail instruction stream **exactly** once the correct defines are supplied: `[shader]`

| Shader Family | Exact Build Defines | Notes |
|---|---|---|
| All DX11 game shaders | `F_TARGET_WIN32` | Base platform switch. `[shader]` |
| `Lighting_*_NA` (11) & `0x1D4DB9C5` | `F_TARGET_WIN32`, `LIGHT_NEW_ATTENUATION` | `Lighting_Spot_NA` (`0x1D4DB9C5`) has the **exact same source text** as `SSLighting2_Spot` (`0x08292A5E`); only `LIGHT_NEW_ATTENUATION` differs. `[shader]` |
| `SSLighting2_SH_MultiBlend` (4) | `F_TARGET_WIN32`, `DG_SHADER_GEN_DX11`, plus `SHAPE_TRIANGLE` (Type 1), `SHAPE_SEMI_CYLINDER` (Type 2), `SHAPE_HALFSQUARE` (Type 3) | Type 0 (`0x4C4D58DA`) has no `SHAPE_*` define. `[shader]` |
| `SunLight_DL` (`0xB067B01D`) | `F_TARGET_WIN32` | No shadow fade or sky reflection. `[shader]` |
| `SunLight_DL_CS` (`0xFB8F891F`) | `F_TARGET_WIN32`, `ENABLE_DISTANCE_FADE` | Cascade shadow with distance fade. `[shader]` |
| `SunLight_DL_CS_ES` (`0x5AFD2E17`) | `F_TARGET_WIN32`, `ENABLE_DISTANCE_FADE`, `USE_SKYREFMAP` | Adds environment/sky specular. `[shader]` |
| `SunLight_DL_ES` (`0x712F7222`), `SunLight_ES` (`0x34B04FB1`) | `F_TARGET_WIN32`, `USE_SKYREFMAP` | Sky reflection without cascade shadow. `[shader]` |
| `SSLighting2_Sun_LargestCascade` (`0x0C708B4B`) | `F_TARGET_WIN32`, `LARGEST_CASCADE_LEVEL`, `USE_SKYREFMAP` | Differs from `DL_CS_ES` by only 12 source lines; reads world shadow mask at `t13`. `[shader]` |
| Deferred compositions (6) | `F_TARGET_WIN32`, `DG_SHADER_GEN_DX11`, plus `FILMIC_TONEMAP` (`0x410AE8C5`, `0xC973024D`), `USE_MESH_DITHER` (`0x59B44963`), `NO_INTERRUPT` (`0x6E29F0AB`) | `DR_TonemapRainFilter` (`0xBDE1F4CD`) and `DR_TonemapRainFilter_NoIR` (`0x6E29F0AB`) also use `COMPOSE_WET_CUBE` / `COMPOSE_RAIN_COVER` semantics in clean ports. `[shader]` |
| Reflections (4) | `F_TARGET_WIN32`, `DG_SHADER_GEN_DX11`, plus `TPPMODE` for `LocalReflectionTPP` (`0xA621C684`) | `LocalReflection` and `LocalReflectionTPP` share one source; `TPPMODE` mirrors across a fixed floor plane instead of the surface normal. `[shader]` |
| 24-hour & base ocean (2) | `F_TARGET_WIN32`, `DG_SHADER_GEN_DX11`, plus `ENABLE_DISTORTION`, `ENABLE_FOAM`, `ENABLE_SPECULAR` for `Primitive_Tpp24hOcean` | Shares one family source. `[shader]` |

Within a light family, source differences are tiny: `Spot` vs. `NoSpec` differs by 14 lines, `NoShadow` by 52 lines, `Mask` by 56 lines, and `Point` by 237 lines out of roughly 3,970 lines. All **34 of 34** retail light shaders (**6** sun, **24** local, **4** SH multi-blend) match retail bytecode exactly under `D3DCompiler_43`. (`src/games/mgsv/lighting/native/` holds those 34 game wrappers plus 1 custom capture shader, `sun_environment_capture.ps_5_0.hlsl`, totaling 35 `.hlsl` files.) `[shader]`

## Proving Equivalence Between Rebuilt HLSL and Retail Bytecode

Raw DXBC decompiles do not recompile to retail instructions under `D3DCompiler_43` (unoptimized): for example, a raw decompile of `SSLighting2_Spot` (`0x08292A5E`) yields 246 instructions against the game's 405 because function-call boundaries and parameter copies are lost. Rebuilding from embedded `SDBG` source recovers exact equivalence. `[shader]`

### Verification Workflow

1. Extract preprocessed source from the DXBC `SDBG` chunk (sanitizing non-ASCII Japanese comment bytes). `[shader]`
2. Search preprocessor defines against `D3DCompiler_43.dll` (entry `ps_main`, debug, skip optimization) until the compiled instructions match the retail dump. `[shader]`
3. Preprocess those defines and compile with the target compiler and optimization flags to create a reference disassembly (`ref/<hash>.asm`). `[shader]`
4. Compare clean (game-only) shader output against the reference disassembly: normalize commutative operand order and constant-buffer/declaration order, and treat `sample_l` at mip `0` as equivalent to `sample` for single-mip textures. `[shader]`
5. Compare **input and output signatures** directly against the retail DXBC. Instruction comparison alone misses signature mismatches: decompilers routinely widen inputs to `float4` where the game declares `float2` or `float3`, or drop unused `SV_Position` declarations. Before signature tightening, 59 material ports and 22 other ports (8 particles, 5 effects, 3 skies, 2 waters, plus 4 multi-blend lights missing unused `SV_Position`) had wider signatures than retail. `[shader]`
6. Compare executed outputs offline on WARP with realistic constants and deliberate broken controls that must fail (random constants can leave conditional branches such as rain reflection unused). `[shader]`

### Compiler Quirks and Subtle Engine Conventions

- **Call boundaries in unoptimized `D3DCompiler_43`**: every function call emits a `nop` with explicit `mov` instructions copying arguments in and results out; empty functions emit a lone `nop`. `[shader]`
- **Literal types**: `float4(color, 1)` (integer `1`) emits `w` before `xyz`, whereas `float4(color, 1.0)` emits `xyz` first. `[shader]`
- **Scalar-to-vector and ternary artifacts**: an unnamed `mov` of a constant-buffer scalar often originates from `(true ? x : 1.0)`. Assigning a scalar to a `float3` appears as `cut<0,0,0>` in debug listings. `[shader]`
- **`half` precision keyword**: in HLSL SM 5.0 `half` behaves as `float` arithmetically, yet it alters `fxc` operation ordering and constant folding. For exact instruction parity: the 59 material shaders require `half` on two helper functions; the 8 shadowed spot shaders keep `* 0.25` before the cone factor and avoid folding `step * 2 - 1` into `movc` when `CalcSpotConeCutoffForShadow` returns `half`; the sun shaders match 5 of 6 when `spcRate` is `half` (`SunLight_ES` `0x34B04FB1` retains one `* 0.5` placement difference across tested forms). `[shader]`
- **`m_view` matrix direction differs by pass**: in `LocalReflection` (`0xD6714838` / `0xA621C684`) and the 59 `fox3ddf` material shaders, `m_view` transforms **world to view**, so `mul(m_view, v)` transforms a view-space vector back to world space—the opposite convention from most other passes (which use `mul(float4(v, 0), m_view)`). `[shader]`
- **Signed depth-of-field blur radius**: `DOF_ScatterCompositeFinal` (`0xFC5542BB`) reads a blur image whose alpha holds a **signed** circle-of-confusion radius (negative in front of the focal plane—52% and 72% of pixels in two tested captures). Clamping the sampled input to `0` destroys near-field blur. `[shader]` `[capture]`

## Unmodified Game Mechanisms Behind Key Subsystems

This summary records how the unmodified game implements major rendering subsystems, clarifying which shaders own each responsibility. `[shader]` `[capture]` `[decompile]`

- **Volumetric fog (`VolFog_TppVolFog` `0x99BEE81F`, `0xD76ECA29`)**: one draw near frame start populates a `512 × 256` atlas (`128` depth slices in a `32 × 4` tile grid, `16 × 64` cells per slice) using an analytic, unshadowed, homogeneous scattering formula spanning roughly `6–21 km` (acting as aerial perspective as well). Optical depth scales as `density × distance^p` with `p ≈ 0.7–0.9`. All 174 readers address tiles with fractional scale and bias; seven sky/cloud/star/moon shaders sample only the far slice. `[shader]` `[capture]`
- **Light shafts (`Prim_Poly_Softblend_DL_VF` `0x94C2F79B`)**: no volumetric ray-marched shafts exist. Under canopy scenes such as Africa, 11 additive cards sharing one `128 × 128` texture paint static streaks over ~55% of the screen, completely blind to shadow maps. `[capture]`
- **Clouds (`tpp3dfw_generativeClouds` `0x22DC672A`, `tpp3dfw_constant_sky` `0x5333C257`)**: two draws after the sky. `generativeClouds` marches 8 samples through two static `512 × 512` noise textures on a camera-centered dome with no sunward march and no cloud shadows (`g = 0.5` phase plus an ambient term matching sky-light hue). `constant_sky` renders camera-attached texture layers. `[shader]` `[capture]`
- **Sky (`Sky_Draw_TppBaked` `0x9EC71292`, `Sky_Draw_Tpp` `0x1BCEA8E0`, `Sky_Draw_TppNoSky` `0x75B74D23`)**: renders a static `128 × 64` single-layer Bruneton in-scatter table (layer 0), tinted by per-weather constants and blended toward the fog atlas's far slice near the horizon. Importantly, the baked **diffuse sky light** is a *separate* table: `1.6–2×` brighter than the drawn sky's mean at noon, `3.5×` in rain, and blue at low sun while the drawn sky turns red. `[capture]` `[decompile]`
- **Water**: rivers (`Prim_Tpp*River*`, puddles use the river model shader) read an authored cube map, the forward ambient pair, directional sunlight (shadow-scaled reflection), and refract this frame's scene copy (`TEMPORARY_OUTPUT`) with no depth check and no tone curve. The Fourier ocean (`Primitive_TppFourierOcean*`) uses constant colors, no cube map, and no light input beyond a shadow fade, faking platform reflections by darkening via depth lookup, and applies `TppTonemap`. The scene copy into `TEMPORARY_OUTPUT` happens just before reflections and survives until the ocean draws. `[shader]` `[capture]`
- **Material & lighting model**: native deferred lighting uses a 3D power-lobe LUT (`g_lut2`) with artistic gain and wrapped diffuse; hair bakes a view-dependent directional highlight into G-buffer `material.g`. `[shader]`
- **Flare-bomb blob shadow (`Primitive_TppFootShadow` `0x134CD084` / twin `0x14ADB474`, VS `0x86CC33FA` / `0x97FDB270`)**: created by `TppHumanEffectObject2::UpdateFootShadow` (`0x1407452A0`) **only while a flare bomb burns** (`GetFlareBombTimeLeft()` `0x1406AD820` > 0, static timer at `0x142BE1290`). Each human spawns a 7-vertex / 18-index camera-facing disc offset `0.65 m` toward the camera that reads scene depth (`t13`) and blends a dark radial spot (color `0.1 × falloff`, alpha up to `0.7`). It is the only blob shadow in the executable. `[decompile]` `[shader]`

## Pixel Shader Naming Conventions

Original build filenames encoded in DXBC `#line` directives follow consistent suffix and prefix tokens: `[shader]`

| Token | Meaning |
|---|---|
| `DL` | Directional light (sun or moon) |
| `CS` | Cascade shadow |
| `ES` | Environment / sky specular term |
| `VF` | Reads volumetric fog atlas |
| `NS` | No shadow (in particles, e.g. `Prim_Poly_LitDP1_NS_VF`) or no specular (context-dependent) |
| `NShdw` / `NoShadow` | No shadow map |
| `NoSpec` / `NSpec` | No specular term |
| `Mask` | Light projection mask texture |
| `NA` | New attenuation (`LIGHT_NEW_ATTENUATION` define; comments mark outputs `...WithoutExposure`) |
| `TA` | Animated-texture particle variant (`Prim_Poly_LitDP1TA`, `LitDP2TA`, `LitDP3TA`; adds an extra input after shadow position) |
| `SS` / `SH` | Screen-space / Spherical harmonics |
| `blin_` | Standard multi-layer / blended material-graph family (`fox3ddf_blin*`) |
| `vr` | Variant baking a material cube reflection into albedo (`_vr` suffix) |
| `clone` | Instanced clone / `CloneDataStream` shader |
| `Hnm` / `Rpl` | Half-normal map (X in A, Y in G) / ripple support (river family) |
| `mc` / `mt` / `lym` / `subnm` / `nu` | Multi-texture (`2mt`, `3mt`, `4mt`), layer mask, sub-normal, normal-related variants in `fox3ddf_*` |

## Key Pixel and Compute Shader Reference

Selected core hashes cross-checked against `src/games/mgsv/shaders.hpp` (excluding the 59 cube-baking material shaders listed in `materials/native/material_shaders.h` and the full 24-shader local-light matrix in `lighting/native/`): `[shader]` `[capture]`

- **Sun & SH**: `0x5AFD2E17` `SunLight_DL_CS_ES`, `0x712F7222` `SunLight_DL_ES`, `0xFB8F891F` `SunLight_DL_CS`, `0xB067B01D` `SunLight_DL`, `0x0C708B4B` `SSLighting2_Sun_LargestCascade`, `0x34B04FB1` `SunLight_ES`, `0xB7F05D55` `TPPSunLightReflectMap`, `0x0E691525` `SH_SphereMap`, `0x1521085A` `SH_FresnelMap`, `0x4FBDBB39` `SSLighting2_SH_SkyLight_Encode`, `0xC82BC086` `SSLighting2_Stencil`, `0x4C4D58DA` / `0x265CB788` / `0x0C682C5B` / `0x2C2DD73B` `SSLighting2_SH_MultiBlend` (types 0–3), `0xCF257ADB` / `0x5E9F953F` / `0x308E6A87` / `0xD1FDCD67` `SSLighting2_SH_Occlusion` (types 0–3). `[shader]`
- **Shadow & depth producers**: `0xAD5F619E` `ModelForward_ShadowOpaqueRigid`, `0xD2FBC7B0` `ModelForward_ShadowOpaque`, `0x996CF0BB` `ModelForward_Shadow`, `0xD68FF97A` / `0xEAF0D644` `NewTerrain_Shadow` (`_ln`), `0x4710870E` / `0xFC72369A` `NewTerrain_Depth` (`_ln`), `0xBF83EEDD` `NewTerrain_PackedMaterial_Near`, `0x907CC675` `NewTerrain_Decal`. `[shader]`
- **Velocity**: `0x9815404F` `GBufferVelocity`, `0x58C10658` `GBufferMaskedVelocity`, `0xA13321B6` `MotionBlurCameraVelocity`. `[shader]`
- **Deferred composition**: `0x2EA8F13F` `DR_VolFog_TppTonemap`, `0x59B44963` `DR_VolFog_TppTonemap_MD`, `0xBDE1F4CD` `DR_TonemapRainFilter`, `0x6E29F0AB` `DR_TonemapRainFilter_NoIR`, `0xC973024D` `DeferredRenderingFilmic_VolFog`, `0x410AE8C5` `DeferredRenderingFilmic`. Unverified/rare variants retained native in `shaders.hpp`: `0xEF64DAEB` `DeferredRendering`, `0xCAE40369` `DeferredRendering_VolFog`, `0x4B10100E` `DeferredRenderingTone`, `0xB42DC0EF` `DeferredRenderingTone_GVFog`. `[shader]`
- **Reflections**: `0x77E6EA19` `LocalReflectionMask`, `0xD6714838` `LocalReflection`, `0xA621C684` `LocalReflectionTPP`, `0x93B69040` `LocalReflectionComposite`, `0xDC3A84C3` `LocalReflectionAddBuffer`, `0x7B69DE2B` `blur_Gaussian1D_X`, `0xE135BBD1` `blur_Gaussian1D_Y`, `0x051711F2` `HalfDownSample`. `[shader]`
- **Post-processing & UI**: `0x96BE4659` `Tonemap_Lum_Lacc`, `0x72C1D157` `CopyReductionX4`, `0x463195C2` `TonemapBrightpass`, `0x9BE51873` `blur_kawase`, `0x6966F759` `blur_box2D`, `0x1AC1A5EF` `SSLensFlarePass1`, `0x265053A6` `SSLensFlarePass2`, `0xFE1DC3F8` `DOF_ScatterBakeFirst`, `0x490E22EB` `DOF_ScatterBakeSecond`, `0xD05F5ABC` `DOF_ScatterSprite`, `0xE26983EE` `DOF_ScatterGather1`, `0xE2D609B1` `DOF_ScatterCompositeNear`, `0x7C017264` `DOF_ScatterCompositeFar`, `0xFC5542BB` `DOF_ScatterCompositeFinal`, `0x260C371F` `MotionBlurTile`, `0xF05DCBFD` `MotionBlurTileNeighbour`, `0x512E2B48` `MotionBlurBakeVelocityDepth`, `0xBFC7D3C2` `MotionBlurMcGuire`, `0xCA7F0E3D` `ColorCorrection_BlndLut_Tex_Tex`, `0xE04D1471` `Tonemap`, `0x900968FF` `Fxaa`, `0x1FF96E86` `GammaControl`, `0x83CAA522` `DownSampleDepth`, `0x83272BCB` `CopyRenderBuffer`, `0x4B3EDCC3` `CopyDepthBuffer`, `0xD71E843E` `CopyBuffer`, `0x844CE327` `BilateralUpscale2x2`, `0x93A0C8D8` `Draw2D_TppLensFlare`, `0x2DD30911` `Draw2D_Ui2_BL`, `0xEF836D9D` `Draw2D`, `0x64B81A22` `Stencil_Dummy`, `0x967994F1` (unresolved `ps_4_0` 660-byte blit/clear without `#line`). `[shader]`
- **Subsurface scattering compute shaders**: `0x6DAF0C4A` (5,868 bytes, 5 binds, horizontal sweep) and `0xB2601810` (6,344 bytes, 6 binds, vertical sweep plus translucency blend). Both belong to skin scattering—not AO—and test `alpha != 0` on the copied diffuse buffer marked for material IDs `10` and `110`. `[shader]` `[decompile]`
