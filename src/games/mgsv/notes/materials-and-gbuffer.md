# Materials, G-Buffer Layout, Palette Math, and Rain Wetness

This note documents how unmodified *Metal Gear Solid V: The Phantom Pain* (retail build 1.0.15.4) packs its G-buffer, evaluates the shared specular palette and lookup tables, selects material techniques on the CPU, bakes local cube maps into albedo, applies decals, and wets surfaces in rain. It focuses on durable engine mechanics, offsets, formulas, and invariants; full shader lists live in `src/games/mgsv/materials/README.md` and `src/games/mgsv/materials/native/material_shaders.h`.

## G-Buffer Writers and Channel Packing

A scan of the retail dump (1,589 ASM files) identifies **220** native material MRT writers covering opaque, masked, layered, dirty, reflector, skin, eye, hair, foliage, translucent, metallic archaea, terrain, clone, and decal shaders. `[shader]`

All standard deferred surface shaders write three 8-bit render targets (`SV_Target0` albedo, `SV_Target1` normal, `SV_Target2` material). The layout as a pixel shader reads it (RGBA; BGRA memory order differs): `[shader]` `[capture]`

| Target | Light-Pass Slot | Channel Packing | View Format (Write → Read) |
|---|---|---|---|
| `GBUFFER_ALBEDO` (`SV_Target0`) | `t8` (compose) | sRGB-encoded diffuse reflectance (`RGB`); `A` unused/opaque (decals never write albedo alpha) | `B8G8R8A8_UNORM` write → `B8G8R8A8_UNORM_SRGB` read (linear decode in hardware) `[shader]` `[capture]` |
| `GBUFFER_NORMAL` (`SV_Target1`) | `t0` (lights), `t4` (rain compose) | View-space normal packed in `RGB`: `enc.xy = N.xy * 0.5 + 0.5`, `enc.z = sqrt(N.z * 0.5 + 0.5)`. Alpha holds `CalcedReflectionTh` (often sourced from SRM `B`), unread by inspected sun/local light shaders | `UNORM` (data, no sRGB) `[shader]` `[capture]` |
| `GBUFFER_MATERIAL` (`SV_Target2`) | `t1` (lights), `t3` (rain compose), `t11` (rain G-buffer) | `R`: final roughness (after decals and rain wetness). `G`: `SpecularRate` multiplier (not F0 and not metalness). `B`: `MaterialID` (`0–255` index into palette). `A`: translucency or material-specific scalar | `UNORM` (data, no sRGB) `[shader]` `[capture]` |

`DecodeViewSpaceNormal` / `DecodeNormal` (verified in `src/games/mgsv/materials/material_record.hlsli`) reconstructs the view-space normal with the game decoder's epsilon: `[shader]`

```hlsl
const float2 xy = enc.xy * 2.0 - 1.0;
const float nz = 2.0 * enc.z * enc.z - 1.0;
const float w = 1.0 - nz * nz;
return normalize(float3(xy * w * rsqrt(w * dot(xy, xy) + 1e-7), nz));
```

Do not confuse `GBUFFER_MATERIAL` with a metalness/roughness buffer: `material.g` is a scalar multiplier applied *after* palette tint and F0, and `material.a` is not metalness or transmission. `[shader]`

## Lookup Tables (`g_lut1`, `g_lut2`) and the 256-Entry Palette

All **17** direct-specular deferred light shaders (sun, spot, and point variants with specular enabled) bind the same three lookup resources verified in `src/games/mgsv/lighting/native/light_common.hlsli`: `[shader]` `[capture]`

- `t0`: `g_NormalTexture`
- `t1`: `g_SpecularTexture` (the `GBUFFER_MATERIAL` target)
- `t2`: `g_DepthTexture`
- `t3`: `g_ShadowTexture`
- `t8`: `g_lut2` (`Texture3D`, `64 × 16 × 16` `UNORM` specular-power table)
- `t9`: `g_lut1` (`Texture2D`, `64 × 64` `UNORM` Fresnel table)
- `t10`: `g_MaterialTexture` (`Texture2D`, `256 × 2` `UNORM` material palette)
- `t15`: `g_SkyReflectTexture` (`Texture2D`, `128 × 256` directional sky-reflection atlas, when `LIGHT_SKY_REFLECTION` is defined)

### `g_lut1` — Fresnel Lookup (`64 × 64` `UNORM`)

`lookupFresnel(cosAngle, F0)` samples `g_lut1` at `float2(cosAngle, F0)` with linear clamp at mip `0`. Direct lighting passes `LH = dot(H, L)`; environment specular passes `dot(-V, N)` and `max(F0, g_psLight.m_lightParams[2].z)` (the environment Fresnel floor, observed as `0.21` in dry reference frames—distinct from ordinary dielectric F0 near `0.04`). `[shader]` `[capture]`

Readback comparison across all `4,096` red-channel texels matches Schlick Fresnel `F0 + (1 - F0) * (1 - cosAngle)^5` on an endpoint grid with RMS error `0.0022153` and maximum error `0.00392114` (less than one 8-bit `UNORM` step). `[capture]`

### `g_lut2` — Specular-Power Lookup (`64 × 16 × 16` `UNORM` 3D)

`lookupSpecularPower(HN, roughness, anisoRoughness)` squares its three inputs, applies half-texel alignment, samples `XY`, squares the result, and divides: `[shader]`

```hlsl
float3 uv = float3(saturate(HN), roughness, anisoRoughness);
uv = uv * uv;
float4 correctParam = float4(63.0 / 64.0, 15.0 / 16.0, 0.5 / 64.0, 0.5 / 16.0);
uv = uv * correctParam.xyy + correctParam.zww;
float2 value = g_lut2.SampleLevel(g_samplerLinear_Clamp, uv, 0.0).xy;
value = value * value;
return value.x / value.y;
```

Despite the squared coordinates, this is a **Blinn-Phong power-lobe table**, not GGX `alpha = roughness^2`. Readback fits along the `anisoRoughness = 0` slice yield exponent `79.58` at `r ≈ 0.5164`, `15.60` at `r ≈ 0.7303`, and `2.00` at `r = 1.0`. Across all `16,384` texels, the numerical reconstruction below falls within a one-code-per-channel `UNORM` ratio envelope for **16,069** entries (`315` outside): `[capture]` `[inferred]`

```text
p = 2^(12 - 11 * r)
q = 2^(12 - 11 * max(r, a))
D(NoH, r, a) = ((sqrt(p * q) + 2) / 8) * NoH^q
```

Here `r` is `material.r` (roughness) and `a` is palette row 1 alpha (`ANISO_ROUGHNESS`). Notice that `a` narrows/widens and rescales the lobe **without any tangent direction**—it does not produce true anisotropy, and when `a > r` the factor `sqrt(p * q)` introduces extra peak gain that is not reflectance. `[shader]` `[capture]` `[inferred]`

### `g_MaterialTexture` — 256-Entry Material Palette (`256 × 2` `UNORM`)

Sampled with point clamp at `u = material.b` (`MaterialID / 255.0`) and two rows (`v = 0.25` for row 0, `v = 0.75` for row 1): `[shader]` `[capture]`

| Row | `v` Coord | `R` | `G` | `B` | `A` |
|---|---|---|---|---|---|
| Row 0 | `0.25` | `SPECULER_COLOR.r` | `SPECULER_COLOR.g` | `SPECULER_COLOR.b` | `TANSLUCENT` (wrapped-diffuse factor) `[shader]` |
| Row 1 | `0.75` | `F0` | `Roughness_Threshold` (cube-baking only) | `ReflectionDependDiffuse` (cube-baking only) | `ANISO_ROUGHNESS` (second roughness input) `[shader]` |

In `src/games/mgsv/lighting/native/light_common.hlsli` (matching the game's embedded variable names), the local variable named `material1` samples row 0 (`v = 0.25`, `SPECULER_COLOR` / `TANSLUCENT`), and `material0` samples row 1 (`v = 0.75`, `F0` / `ANISO_ROUGHNESS`). Follow the `v` coordinate (`0.25` = row 0, `0.75` = row 1), not the swapped local variable digits. `[shader]`

Observed palette entries in reference captures (illustrative only; palette IDs are artist-authored table rows, not universal semantic classes): `[capture]` `[game files]`

- ID `0`: white specular tint, `F0 = 10/255`. `[capture]`
- ID `1`: gold/metallic tint `~(0.800, 0.5294, 0.1569)`, `F0 = 226/255`. `[capture]`
- IDs `10` and `110`: skin; white tint, `F0 = 9/255`. `[capture]` `[shader]`
- ID `18`: painted metal / red container markings, `F0 ≈ 0.102`. `[capture]` `[game files]`
- ID `43`: foliage (`MATERIAL_ID_FOLIAGE = 43` in `src/games/mgsv/materials/material_record.hlsli`; matched every grass, bush, and tree-leaf pixel and nothing else in the Afghanistan hillside check). `[capture]`
- Entries `100–199` repeat `0–99` in the palette (`id % 100` in `src/games/mgsv/materials/rain_surface.hlsli`). `[game files]`

### Direct-Light and Environment-Atlas Math (`NLightCalculate`)

Verified in `src/games/mgsv/lighting/native/light_common.hlsli`: `[shader]`

- **Emitter-size highlight shift**: given `inLightDir` (`L`), `inEyeDir` (`V`, pointing from camera to surface), `inNormal` (`N`), and `inLightColor.w` (emitter radius term, e.g. `~sin(2.5°)` for the sun in inspected frames and `0` for inspected daytime local lights): `vec = -reflect(-V, N)`, `rate = saturate(inLightColor.w / length(vec - L))`, `Ln2 = normalize(lerp(L, vec, rate))`, `H = normalize(Ln2 - V)`. `[shader]` `[capture]`
- **Direct specular**: `K_s = SPECULER_COLOR * inSpecularIntensity`, `outSpecular = K_s * inLightColor.rgb * (F_s * lookupSpecularPower(HN, r, a) * saturate(4.0 * LN))`. `[shader]`
- **Wrapped diffuse**: `LN_trans = saturate(max(LN + (1.0 - LN * LN) * t, t * TANSLUCENT))`, `outDiffuse = LN_trans * inLightColor.rgb`, where `t = material.a`. `[shader]`
- **Sky-reflection environment atlas (`LIGHT_SKY_REFLECTION`)**: two `TPPSunLightReflectMap` (`0xB7F05D55`) draws populate adjacent `32 × 32` half-sphere tiles in a `128 × 256` atlas from a `64 × 64` `BC1_UNORM` 6-face, 5-mip cubemap; `SH_FresnelMap` (`0x1521085A`) writes a `64 × 1` strip at `Y = 32`. `NLightCalculate` maps `-Reflect.xy` into the front or back tile with inset factor `1.0 - 4.0 / 128.0`, reads `RG * 4.0`, blends between `R` and `G` by `saturate(r * 1.428 - 0.3)`, and scales by `g_psLight.m_lightParams[3].rgb * ((1.0 - r) * 0.5) * fresnel * inSpecularIntensity * SPECULER_COLOR`. `[shader]` `[capture]`

## CPU Material Table and Parameter Packing

Retail executable functions responsible for material setup, palette loading, and shader-technique packing (image base `0x140000000`; names matched from the 2015 development build): `[decompile]`

| Retail Address | Function / Role |
|---|---|
| `0x140200200`, `0x140297D30` | `SetMaterialTexture`: selects and loads the global `256 × 2` GPU palette texture. `[decompile]` |
| `0x140297C00`, `0x140297BD0` | Load and expose a separate **8 KiB CPU material table** (not a GPU palette replacement). `[decompile]` |
| `0x140269990` | Selects a baked-reflection shader technique using entries in that 8 KiB CPU material table. `[decompile]` |
| `0x140268A00`, `0x140268B90` | `ShaderTechnique::BuildPackedParameter`: packs technique-specific constants into pixel constant buffer `b4`. `[decompile]` |
| `0x14027A1C0`, `0x14027B020` | `MaterialResource::BindParameter`: updates and returns packed parameter buffers. `[decompile]` |
| `0x14026C750`, `0x1402D7920` | Sets up a model's material and binds it in `CommandBuffer::SetMaterial`. `[decompile]` |
| `0x1402853C0`, `0x1402DB910` | Terrain texture and material binding setup. `[decompile]` |
| `0x140728180` | Selects the rain wetness technique and binds wetness parameters. `[decompile]` |

Critical invariant: **pixel `b4` layouts are technique-specific**. An offset inside `b4` has no universal meaning across different material shaders. `[decompile]` `[shader]`

## Cube-Baking Materials (59 Shaders)

A subset of **59** G-buffer pixel shaders (enumerated in `src/games/mgsv/materials/native/material_shaders.h`) bake a local cubemap reflection directly into `GBUFFER_ALBEDO`, mixing baked incoming light into surface reflectance before lighting runs. All other G-buffer writers leave albedo free of baked lighting. `[shader]`

- All 59 derive from the same `fox3ddf_blin.shdr` graph family: **55** standard layered/blended shaders (`blin.hlsli`), **3** metallic archaea shaders (`metallic_bacteria.hlsli`), and **1** burning material shader. `[shader]`
- **6** of the 59 shaders represent lamps or reflectors behind colored covers: the palette entry stores the reflector's metal, while the pixel shader mixes in the opaque/translucent cover color. `[shader]`
- Palette row 1 `B` (`ReflectionDependDiffuse`) controls the fraction of albedo replaced by the baked cube; row 1 `G` (`Roughness_Threshold`) controls the cube's share in `_vr` / `_fvr` variants. No deferred light shader reads row 1 `G` or `B`. `[shader]`
- In these 59 shaders, `m_view` transforms **world to view**, so `mul(m_view, v)` converts a view-space vector back to world space. `[shader]`
- Cube-baking shaders match retail bytecode cleanly once `half` is kept on the two compiler-sensitive helper functions (see `shaders-and-embedded-source.md`). `[shader]`

## Special Material Markers: Skin, Hair, Foliage, and Decals

- **Skin (`MaterialID` `10` and `110`)**: `CopyBuffer` (`0xD71E843E`) tests for IDs `10` and `110` on `GBUFFER_MATERIAL.b` and writes a nonzero alpha mask into the copied diffuse buffer. `SubSurfaceScatterPluginDx11::Draw` (`0x14030E560`) binds that light copy, depth (`GetDepthTarget`), and normals (`GetNormalsTarget`), and both compute scatter sweeps (`0x6DAF0C4A`, `0xB2601810`) blur only pixels with `alpha != 0`. The pixel-shader fallback (`0x746DF4B4`) tests the same IDs directly on the material target. `[decompile]` `[shader]`
- **Foliage (`MaterialID` `43`)**: observed on every grass, bush, and tree-leaf pixel in Afghanistan hillside checks and nowhere else. `[capture]`
- **Hair (`fox3ddf_hair` `0x44D87FFC`, `0x7F96745B`)**: carries **no** special `MaterialID` marker. Instead, the G-buffer writer evaluates `NFetchAnistropicSpecular` using the current view and main light direction and stores that view-dependent highlight in `material.g` (`SpecularRate`), while `material.b` comes from the ordinary material constant. Note that the rain composition constant `CHARA_HEAR_NOT_SPECULAR` simply multiplies by `material.g`; it is not a hair mask. `[shader]`
- **Decals (`NewTerrain_Decal` `0x907CC675`, `TppSkidmarksDecal`, `DecalOnModel`, `fox3ddf_blin_decal` `0x49078681`)**: modify `GBUFFER_ALBEDO`, `GBUFFER_NORMAL`, and/or `GBUFFER_MATERIAL` (often without writing depth), blending albedo color through `UNORM` views and **never writing albedo alpha**. After a decal overwrites albedo on top of a cube-baking surface, the original baked cube's share is no longer recoverable from the G-buffer alone. `[shader]` `[capture]`

## Native Screen-Space Reflection (SSR) Chain and Blend

Unmodified MGSV runs its SSR chain after deferred composition and some forward draws, before bloom and motion blur. Reference capture dimensions at `3840 × 2160` output: `[capture]` `[shader]`

| Stage | Shader | Output Size |
|---|---|---|
| Receiver mask | `LocalReflectionMask` (`0x77E6EA19`) | `960 × 540` (1/4 axis, 1/16 pixels) `[capture]` |
| Trace | `LocalReflection` (`0xD6714838`) | `960 × 540` `[capture]` |
| Horizontal Gaussian blur | `blur_Gaussian1D_X` (`0x7B69DE2B`) | 5 levels: `960×540` → `60×33` `[capture]` |
| Vertical Gaussian blur | `blur_Gaussian1D_Y` (`0xE135BBD1`) | Same 5 levels `[capture]` |
| Reduction | `HalfDownSample` (`0x051711F2`) | `480×270`, `240×135`, `120×67`, `60×33` `[capture]` |
| Assemble mip chain | Copy operations | 5-mip 8-bit sRGB reflection texture `[capture]` |
| Composite | `LocalReflectionAddBuffer` (`0xDC3A84C3`) | `3840 × 2160` `[capture]` |

Key unmodified SSR behaviors: `[shader]` `[capture]`

- **Ray march**: 4 depth taps per loop iteration, step limit `128` advancing by `4` (up to `32` groups / `128` depth taps before early exit). Single reflection ray with normal bias, no Hi-Z traversal, and no stochastic roughness sampling. `[shader]`
- **Artistic fog fade**: the trace raises receiver fog transmittance to the **8th power** and multiplies both RGB and alpha by it. `[shader]`
- **Composite blend**: let `C` be the composed scene input, `R`/`A` the sampled reflection RGB/alpha, `g` be `material.g` (`SpecularRate`), and `k` the native reflection-strength constant (observed `k ≈ 0.63`). `LocalReflectionAddBuffer` computes `w = k * g * A` and `C_out = (1 - w) * C + w * (k * g * R)`. Because `C` already contains diffuse, direct specular, environment light, and fog, this blend attenuates the entire composed pixel rather than replacing only environment reflections. `[shader]`
- **Opaque lighting persistence**: full-subresource SHA256 readbacks confirm that native `GBUFFER_ALBEDO`, `LIGHTACC_DIFFUSE`, and `LIGHTACC_SPECULAR` remain byte-identical from deferred composition through the SSR trace and SSR composite. `[capture]`

## Rain Wetness G-Buffer Pass and Wet Composition

`tpp::ef::TppRainFilter` activates when the weather system's rain strength is **≥ `0.4`**. Per-location authored parameters live in `fox2/{afgh,mafr,mtbs}_common_effect.txt`: `[game files]` `[decompile]`

- **Albedo ratio**: `1.0` everywhere—the game contains a wet-darkening multiplier and **never uses it**. `[game files]` `[shader]`
- **Roughness ratio**: `0.55` (ramped down from `1.0` as rain sets in). `[game files]`
- **Roughness threshold**: `0.2`. `[game files]`
- **Fade-in end**: `4.5 m` (Afghanistan), `5.0 m` (Africa), `3.0 m` (Mother Base). `[game files]`
- **Fade-out range**: `30–170 m`. `[game files]`
- **`LABDiffuseScale`**: `0.7` (Afghanistan), `0.65` (Africa), `0.9` (Mother Base). `[game files]`

### G-Buffer Wetness Pass (`TppRainFilterGBufferMaterial`)

Two pixel shaders rewrite albedo and roughness in place over the view (`0x2C230875` with the rain shelter cover map; `0xC3538951` without it). Bindings verified in `src/games/mgsv/materials/rain_surface.hlsli`: `t0` `inViewportCaptureMap` (rain shelter cover map), `t8` `inAlbedoMap` (copied into `TEMPORARY_FULL_RGBA32_0_SRGB` and decoded by hardware), `t11` `inMaterialMap`, `t12` `inDepthMap`. `[shader]` `[capture]`

Constant buffer `g_psMaterial.m_materials` layout: `[shader]`

- `[0]`: `(albedoRatio, roughnessRatio, roughnessThreshold, coverHeightScale)`
- `[2].x`: view depth where wetness begins fading in
- `[3].x`: reciprocal of the near fade-in length
- `[3].y`: roughness ratio applied above the threshold (computed from `roughnessRatio` and `roughnessThreshold` so at full rain `0.2 + 0.4375 * (r - 0.2)` yields `0.55` at `r = 1.0`)

Compute `wetness = saturate(m_materials[3].x * (view_z - m_materials[2].x))`, multiplied by `ReadRainOpenness(inViewportCaptureMap, ...)` in the shelter-map variant (`0x2C230875`). For every pixel with `material.r >= threshold`, the game updates `wet_material.r = lerp(material.r, threshold + m_materials[3].y * (material.r - threshold), wetness)` uniformly across all materials—metals, skin, foliage, and sand alike—while writing back the unchanged albedo encoded with sRGB. `[shader]`

### Wet Composition (`DR_TonemapRainFilter`)

Deferred composition uses `DR_TonemapRainFilter` (`0xBDE1F4CD`, with rain cover map) or `DR_TonemapRainFilter_NoIR` (`0x6E29F0AB`, without cover map) to add a fixed wet cube reflection (`NCalculateRainColor`, verified in `src/games/mgsv/lighting/compose/composition.hlsli`). Bindings: `t0` `floor_pattern`, `t1` `wet_cube`, `t2` `rain_cover`, `t3` `specular_map` (`GBUFFER_MATERIAL`), `t4` `normal_map`. `[shader]`

Constant buffer `g_psMaterial.m_materials` layout: `[shader]`

- `[1]`: reflection scale X, floor Y, scale Z, floor-pattern scale W
- `[2]`: view depths where rain fades in (`x` to `y`) and out (`z` to `w`)
- `[3]`: rain shelter map world placement
- `[4]`: reciprocal lengths of both depth fades (`x`, `y`) and reciprocal shelter-map height (`z`)
- `[7]`: floor-pattern UV offset (`xy`) and scale (`zw`)

The unmodified game blends `wet_cube` RGB toward its alpha by the world-space floor pattern times `saturate(normal.y)`, computes `reflection = saturate(reflection^2 * m_materials[1].x * m_materials[1].z + m_materials[1].y)`, and adds `saturate(reflection * ((1 - |dot(eye, normal)|)^2 + 0.25) * (amount * occlusion))`, where `amount` multiplies shelter openness, depth fades, facing falloff (full facing up/sideways, zero beyond `25°` downward), and `material.g`. Looking straight down gives a floor factor of `0.25` (compared to `~0.02` for physical water), and the fixed cube brightness ignores scene night/day radiance. Simultaneously, rainy weather parameters set the ordinary dry sky-reflection weights and minimum rate to **`0`** (dry weather uses weights `0.22 / 0.35 / 0.8` and minimum rate `0.21`), making the wet cube completely replace sky reflections during rain. `[shader]` `[game files]`
