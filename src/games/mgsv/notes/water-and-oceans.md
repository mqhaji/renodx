# Water and Oceans in Unmodified MGSV (Retail Build 1.0.15.4)

This note documents every water surface family in unmodified retail MGSV: the Fourier ocean, the inactive 24-hour and base oceans, rivers/ponds/puddles/downwash, reflection cubes, marsh, and waterfalls. Provenance tags: `[decompile]`, `[game files]`, `[shader]`, `[capture]`, and `[inferred]`.

## 1. Shader Inventory, Dual Hash Sets, and Frame Placement

### Two Identical-Instruction Hash Sets

- Across the game's `TppShaders` catalog, `160` of `380` sources compile into two hashes whose shader code is instruction-for-instruction identical (only `#line` numbers differ because `ShadowCommon.h` defines `USE_HIBLEND_MODE` in the older February set and omits it in the newer May set; water shaders never call the affected cascade functions). All `19` water pixel shaders and their vertex shaders exist in both sets. `[shader]`
- Every retail capture examined ran the **May** hash wherever a paired shader drew; none ran a February hash. What selects one set over the other is unestablished. `[capture]` `[inferred]`

| Engine Name | Source `.shdr` | PS May (Captured) | PS February | VS May / Feb | Seen in Captures |
|---|---|---|---|---|---|
| `Prim_TppPrimRiverModelShd` | `Primitive_TppPrimRiverModel` | `0xC2EC5532` | `0x6CE7578E` | `0xFC7B55DE / 0xE1D7660F` | no (non-Hnm) |
| `Prim_TppPrimRiverModelShHnm` | same | `0xB2A25A29` | `0x58320B3D` | `0x930032C1 / 0x104D45EB` | no |
| `Prim_TppRiverModelShdRpl` | same | `0x7457742C` | `0x4D120888` | `0x26E7C5E1 / 0xE6DC77E1` | no (non-Hnm) |
| `Prim_TppRiverModelShHnmRpl` | same | `0x66C42673` | `0xA9707908` | `0xBF6AF7B7 / 0x2115A9AC` | hillside x9, fulton x9, Africa x2 |
| `Prim_TppPrimRiverTl` | `Primitive_TppPrimRiverTwoLayer` | `0x32797DCB` | `0xF94D745E` | `0x6EAD8D45 / 0xD18F27D7` | no (non-Hnm) |
| `Prim_TppPrimRiverTlHnm` | same | `0x8BE28A89` | `0xE5F7F3CE` | `0x5B70F269 / 0x37B5E243` | no |
| `Prim_TppPrimRiverTlRpl` | same | `0xAF7FF904` | `0xD448559E` | `0xF59FBB4E / 0x6A32DE33` | no (non-Hnm) |
| `Prim_TppPrimRiverTlHnmRpl` | same | `0x923A5659` | `0x29608C84` | `0x3493F347 / 0x6FB5092C` | Africa x6 (0 visible px) |
| `Prim_TppPrimRiverOl` | `Primitive_TppPrimRiverOverlay` | `0xDDBE7C96` | `0x321D237F` | `0xA23E7711 / 0x7E565B46` | no (non-Hnm) |
| `Prim_TppPrimRiverOlHnm` | same | `0x4B890532` | `0x4EB7421F` | `0x04D5D690 / 0x01BEDF7B` | Africa x5 (0 visible px) |
| `Prim_TppPrimRiverDownwash` | `Primitive_TppPrimRiverDownwash` | `0x0506BA6D` | `0x54121580` | `0x895CAC1E / 0x11CA4001` | no (non-Hnm) |
| `Prim_TppPrimRiverDownwHnm` | same | `0x8BA31473` | `0x3172782D` | `0x83A648F4 / 0x3D78B9FE` | no |
| `Primitive_TppMarshModelPrim` | `Primitive_TppMarshModelPrim` | `0xAAF704F2` | `0xFC7E1303` | `0xB6F19BA5 / 0x03C3CEB7` | no |
| `Prim_TppMarshModelPrimHnm` | same | `0xBAA0A20E` | `0x29413868` | `0xCBD35A22 / 0xCB55DDF6` | no |
| `Primitive_TppFourierOceanHQ` | `Primitive_TppFourierOcean` | `0xBA3880D3` | `0x1A96649E` | `0x91E1A523 / 0xDD374A71` | Mother Base, sortie, ACC |
| `Primitive_TppFourierOceanLQ` | same | `0xE2A104C7` | `0x42D27394` | `0xFCCEF666 / 0xA3AEA38A` | Mother Base, sortie |
| `Primitive_TppFourierOceanFill` | same | `0xE4387947` | `0xEBCBED4E` | `0xDA649C65 / 0xDAF82B92` | Mother Base, sortie, ACC (4 draws) |
| `Primitive_Tpp24hOcean` | `Primitive_Tpp24hOcean` | `0x51BA0392` | `0x52398872` | `0x36DD4F8D / 0xDD556592` | no (inactive on PC) |
| `Primitive_TppBaseOcean` | `Primitive_TppBaseOcean` | `0x0092C258` | `0xC15B18F4` | `0x871299E7 / 0xECD13A82` | no (inactive on PC) |

- Non-water shaders occasionally confused with water surfaces: `fox3dfw_water_cover` (`0xC717A298`, forward model material in the ACC), `Primitive_TppResidualWater` (`0x5C94CE28`, camera-lens droplet screen effect), `Prim_Poly_RainScroll*` (additive sprites), and `fox3ddf_*_wave*` (vertex-animated G-buffer materials). `[capture]` `[shader]`

### Declared Resource and Sampler Slots Across All 38 Hashes

| Kind | Declared Texture Slots | Declared Samplers |
|---|---|---|
| River model with ripple (`ShHnmRpl`, `ShdRpl`) | `t0..t4, t12..t14` | `s9, s10, s11, s15` |
| River model without ripple (`ShHnm`, `Shd`) | `t0..t3, t12..t14` | `s9, s10, s11, s15` |
| Two-layer with ripple (`TlHnmRpl`, `TlRpl`) | `t0..t6, t12..t14` | `s9, s10, s11, s15` |
| Two-layer without ripple (`TlHnm`, `Tl`) | `t0..t5, t12..t14` | `s9, s10, s11, s15` |
| Overlay (`OlHnm`, `Ol`) | `t0, t1, t2, t5, t12..t14` | `s9, s10, s11, s15` |
| Downwash (both) | `t1, t2, t3, t6, t12..t14` | `s9, s10, s11, s15` |
| Marsh (both) | `t0..t2, t12, t13` | `s9, s10, s11` |
| Fourier HQ | `t1..t5, t12..t14` (VS `t0`) | `s9..s12, s15` |
| Fourier LQ | `t1..t5, t12, t13` (VS `t0`) | `s9..s12` |
| Fourier Fill | `t1..t5, t12` | `s10..s12` |
| 24-hour ocean | `t0..t3, t12, t13` | `s9, s10, s11` |
| Base ocean | `t2, t12, t13` | `s9, s10, s11` |

No water shader declares `t7..t11`, `t15`, or `t16+` (though earlier draws leave unrelated bindings in `t7..t11` and `t15`). Engine samplers occupy `s8..s15` (`s8` point wrap, `s9` point clamp, `s10` linear wrap, `s11` linear clamp, `s12` anisotropic wrap, `s13` anisotropic clamp, `s14` point comparison, `s15` linear comparison). `[shader]` `[capture]`

### Frame Order and Scene Copies

Water executes after deferred composition, `CopyDepthBuffer` (G-buffer depth `2166` -> working depth `2160`), sky/clouds, forward models, and the local reflection composite, and before post-processing: `[capture]`

- **Scene copy 1** duplicates the `3840x2160` `B8G8R8A8_UNORM` scene target (`2150`) into replica `2153` for the reflection pass (`LocalReflection` still ran and generated copy 1 even in `mb_nossr`). Nothing modifies `2153` until scene copy 2. `[capture]`
- **Primitives pass A:** The Fourier ocean renders first (`LQ`, then `HQ`, then `Fill`). The marsh and base ocean belong here by decompiled flags. `[capture]` `[decompile]`
- **Scene copy 2** refreshes `2153`, adding the reflection composite and pass A draws (including the Fourier ocean). `[capture]`
- **Primitives pass B:** Rivers render early (after footprint decals in Africa), ahead of pass B particles. The 24-hour ocean belongs here by decompiled flags. `[capture]` `[decompile]`
- Every water pixel shader outputs `SV_Target0` and `SV_Target1`, though only slot `0` (`2150`) is bound. Blend is `One / InvSrcAlpha` with RGB write mask (alpha unwritten), depth test `GreaterEqual` against `2160`, back-face cull on. `[capture]`

## 2. Fourier Ocean (Mother Base, Sortie, ACC)

- **Variants (`NCalculate`):** One shader compiled three ways. `HQ` enables `ENABLE_SHADOW`, `DISPLACEMENT_GRID`, `ENABLE_REFLECTIONS`, and `HIGH_QUALITY` (depth-based shore alpha, detail normal, pillar foam). `LQ` keeps `DISPLACEMENT_GRID` and `ENABLE_REFLECTIONS`. `Fill` enables none of those. `[shader]`
- **Clipmap rings and draw counts:** `HQ` draws `312.5x312.5`-unit patches at `y = -23.4` (`180` draws at Mother Base `mb_1230`/`mb_2am`/`mb_rain`, `160` `mb_nossr`, `200` `mb_refl`, `100` sortie, `220` ACC); `LQ` draws `1250x1250` patches at `y = -23.4` (`80` Mother Base, `60` `mb_nossr`/sortie, `0` ACC); `Fill` draws `4` far-sea patches (`3x255` indices + `1x99`) `5` units lower at `y = -28.4`. Depth writes are **on** for `HQ` and `LQ`, **off** for `Fill`. The ocean draws wherever loaded—even in the ACC (`y = 1198`) and sortie (`y = 845`) where it changes `0` visible pixels. `[capture]`
- **Per-frame CPU FFT wave patch:** At the very start of every frame with ocean draws (before the G-buffer pass), two `Map`/`Unmap` pairs plus `CopyResource` fill two `64x64` `RGBA32F` textures: displacement (`t0` in VS of `HQ`/`LQ` only) and gradient (`t1` in PS of all three; xy slope, z crest/scatter mask, w foam mask). Frames without ocean draws skip both uploads. `[capture]`
- **Texture slots and constant buffers:** `t2` `inWhitecapTexture1` (BC1 `512x512`), `t3` `inFoamTexture` (BC1 `512x512`), `t4` `inNormalDetailTexture` (BC3 `256x256`), `t5` `inFoamTexture2` (BC1 `1024x1024`), `t12` `g_tex_fog` (`512x256` RGBA16F), `t13` `inDepthTexture` (G-buffer `2166`, absent on `Fill`), `t14` `inShadowTexture` (`8192x8192` D24S8 sun atlas, `HQ` only). `HQ` binds `b0, b2, b3, b4, b5` (reading only `cPSLight.m_lightParams[8]` for shadow fade—no ambient pair is supplied); `LQ` and `Fill` bind `b0, b2, b4, b5` (no `cPSLight`). `cPSObject.m_localParam[0]` supplies the light direction; sun color comes from `cPSMaterial[7]` (unscaled raw directional color times `0x241 / pi` via `ocean::SetDirectionalLightColor` `0x1407a1210`). `[shader]` `[capture]` `[decompile]`
- **Weather response:** `FourierOceanManager::UpdateMaterial` (`0x1406fd540`) eases a wave factor toward `(2 * rainStrength + 7 * sandstormStrength) / 3` with step `1 - e^(-0.1 dt)`. `[decompile]`

### Captured Fourier Ocean Material Constants (`cPSMaterial[0..7]`)

| Capture | `[0].xy` Scroll | `[0].z` (`Fill`) | `[0].w` | `[2].x` Disp. | `[4].w` Foam | `[5].w` Spec Mod | `[6].x` Sunset | `[7]` Sun RGB |
|---|---|---|---|---|---|---|---|---|
| `mb_1230` | `(-3.39,-2.54)` | `-23.4 (-28.4)` | `1.75` | `0.0181` | `0.726` | `0.889` | `0` | `(25086,22379,17435)` |
| `mb_2am` | `(-1.81,-1.36)` | `-23.4 (-28.4)` | `1.75` | `0.0181` | `0.845` | `0.556` | `0` | `(2.64,3.75,5.34)` |
| `mb_rain` | `(-4.25,-3.18)` | `-23.4 (-28.4)` | `1.75` | `0.0337` | `0` | `0.333` | `0.232` | `(296.6,296.6,296.6)` |
| `mb_nossr` | `(-0.56,-0.42)` | `-23.4 (-28.4)` | `1.75` | `0.0180` | `0.604` | `0.889` | `0` | `(25069,22352,17389)` |
| `mb_refl` | `(-2.88,-2.16)` | `-23.4 (-28.4)` | `1.75` | `0.0180` | `0.893` | `0.889` | `0` | `(22537,19430,14134)` |
| `sortie` | `(-0.23,-0.17)` | `-23.4 (-28.4)` | `1.75` | `0.0180` | `0.844` | `1.111` | `0` | `(25124,22441,17540)` |
| `acc_gold_rain` | `(-4.38,-3.28)` | `-23.4 (-28.4)` | `3.0` | `0.0345` | `0` | `0.333` | `0` | `(267.7,267.7,267.7)` |

Constant across captures: `[1] = (wind (0.8, 0.6), foamVel 1, uvProjLen 32)`, `[2].yzw = (0.8, 5, 2)`, `[4].xyz = (4.866, 0.6, 0.4533)`, `[5].xyz = (50, 220, 100)`, `[6].yz = (16.23, 32.15)`. At `02:00`, `[3]` points below the horizon `(0.196, -0.664, -0.721)` while `localParam[0]` points at the moon. `[capture]`

- **Shading math:** Blends the gradient texture to two far projections beyond `50..220` units (`HQ` adds `2%` detail normal). Fresnel uses `saturate(0.05 + 0.95 * (1.0001 - |N.V| * r)^(8r))` with `r = 1 - viewZ / 5000`. Two display-referred water/sky blues (`lerp((0.135, 0.195, 0.255), (0.06, 0.105, 0.195), noise)`) scale by `max(0.35, saturate(0.0001 / exposure))` and a normalized sun tint—they are not multiplied by exposure or sun intensity. Specular uses two reflection lobes (`power` and `2*power`) plus sunset horizon lobes (`6` and `5000`). **No sky map exists:** `ENABLE_REFLECTIONS` performs one offset tap of G-buffer depth `2166` and fades ambient/sky toward **black** near silhouettes to imitate platform reflections (also driving pillar foam in `HQ`). Foam uses `t2/t3/t5` with color `sun * 0.15 + ambient + 0.05`; scatter adds `sun * (0.25, 0.9, 0.45) * 0.035`. Output applies fog, `TppTonemap`, and sRGB encoding. Beyond a `2 m` soft shore edge (`HQ`), the ocean is opaque (`LQ`/`Fill` fade in across `100..200 m`). `[shader]`
- **Under-ocean G-buffer depth:** In every Mother Base capture (nearest ocean pixel `144` units away in `mb_refl`, `390,565` visible pixels), `100%` of ocean pixels sit over cleared G-buffer depth `0`—no seabed or distant submerged pillar is present in `2166`. `[capture]`

## 3. 24-Hour Ocean and Base Ocean (Inactive on PC)

- `Primitive_Tpp24hOcean` (`0x51BA0392` / `0x52398872`) and `Primitive_TppBaseOcean` (`0x0092C258` / `0xC15B18F4`) share `ocean_24h.hlsli` with the `WAVES` switch; a startup flag keeps neither drawing in the PC retail build. `[shader]` `[capture]` `[decompile]`
- **Bindings:** Only `b0, b2, b4` (no `cPSLight`, no `cPSObject`, no shadow atlas). Sun color and direction come from `m_materials[2]` and `[3]`. The 24-hour ocean declares `t0` wave table, `t1` scene copy (sRGB), `t2` whitecap, `t3` noise, `t12` fog, `t13` depth (`s9..s11`). The base ocean compiles out `t0`, `t1`, and `t3`, declaring only `t2, t12, t13` with a flat `(0, 1, 0)` normal. `[shader]`
- **Wave math (`WAVES`):** Evaluates `32` analytic waves per pixel from the 24-bit-packed `t0` table (`4` taps per wave), adding the first `4` again as `8x` taller swell with `x/z` swapped, time-jittered by `t3` and flattened with distance. `[shader]`
- **Colors and compositing:** Uses display-referred constants `bright_sky = (0.65, 0.70, 0.85) * 0.4 = (0.26, 0.28, 0.34)` and `dark_sky = (0.35, 0.40, 0.50) * 0.3 = (0.105, 0.12, 0.15)`, scaled by `max(0.35, saturate(0.0001 / exposure))` and sun tint (floor `0.25`); body mixes `(0.4, 0.9, 0.75) * 0.35` and `(0.6, 0.9, 0.55) * 0.45` times sky color. Includes the same depth-silhouette darkening to black, Fresnel `0.02 + 0.98 * (1 - N.V)^5`, sun glint power `400`, foam from `t2.x`, fog, `TppTonemap`, sRGB encoding, and a shallow-water linear blend directly toward an **undecoded** sRGB tap of `t1`. `SV_Target1` receives water gated by `base_position.z <= scene_view_z.y`. `[shader]`

## 4. Rivers, Ponds, Puddles, and Downwash

### Structural Kinds and `Hnm` vs Non-`Hnm`

- The `12` river shader names reduce to `4` structural kinds × normal decoding (`Hnm` vs plain `*2 - 1`) × optional ripple (`Rpl`). `Hnm` decodes normal X from alpha and Y from green; the six plain non-`Hnm` variants exist in the catalog in both hash sets but never draw on PC. `[shader]` `[capture]`
- **Model (`ShHnmRpl` / `ShHnm`):** `t0` base, `t1` normal, `t2` cube, `t3` scene copy `2153`, `t4` ripple image (when `Rpl`). `[shader]` `[capture]`
- **Two-layer (`TlHnmRpl` / `TlHnm`):** `t0` base, `t1` normal, `t2` cube, `t3` scene copy, `t4` second base, `t5` mask, `t6` ripple image (when `Rpl`). Blends two complete material parameter sets and base colors via `t5.g * alpha(two scrolled t4 taps)` before running the standard model lighting. `[shader]` `[capture]`
- **Overlay (`OlHnm`):** Compiled shader declares only `t0` overlay color/alpha, `t1` normal, `t2` cube, `t5` mask, and `t12..t14`. `inDistortionTexture` (`t3`) is compiled out, so overlays never read the scene copy or refract; depth is soft-edge only. `[shader]` `[capture]`
- **Downwash (`DownwHnm`, unseen):** Compiled shader declares `t1, t2, t3, t6, t12..t14`, using `t6` (`* 4` saturated) as a mask with `NCalcLightedExposuredColor2`. `[shader]`

### Scroll Updates and Captured River/Puddle Materials

- Once per frame, `tpp::ef::PrimRiverModelUvScrollParam::Update` (`0x1406e9110`, RVA `0x6E9110`) advances each river material's four UV offsets (two normal taps, wrapped modulo `1` tile) and binds them as `cPSMaterial[0]`. `[decompile]` `[shader]`
- `PrimRiverModelManager::Update` (`0x1406e5270`) and its two-layer/overlay counterparts (`0x1406e91b0`, `0x1406ec590`) compute a weather color from `WeatherDesc` current/next type and blend (`(1, 1, 1)` Sunny, `(0.3, 0.2, 0.04)` Sandstorm, `(1.0, 0.7, 0.6)` Cloudy/Rainy/Foggy) and write it into `cPSMaterial[4]` (`[7]` in two-layer). `[decompile]` `[capture]`

| Water Body (Capture Event) | Variant / Group | Transparency | Depth Scale | Refl. Rate | Distortion | Normal Scales | Cube Asset | Soft-Edge `lp[2].x` |
|---|---|---|---|---|---|---|---|---|
| Hillside creek (`42442`) | `ShHnmRpl` / `village` | `0.70` | `100` | `0.50` | `0.0463` | `(1.0, 1.0)` | `cm_afgh_cb_vllg003` (`64`) | `3.33` |
| Africa puddle (`29984`) | `ShHnmRpl` / `lab_swamp` | `0.20` | `4` | `0.70` | `0.0324` | `(0.8, 0.694)` | `cm_mafr_labs003_cbm` (`256`) | `3.33` |
| Lab-factory river (`29969`) | `TlHnmRpl` / `lab_factory_river` | `0.55 / 0.70` | `6.67 / 1000` | `0.50 / 0.44` | `0.0694 / 0.0139` | layer 1+2 | `cm_mafr_lafc001_cbm` (`512`) | `—` |
| Lab river (`30007`) | `TlHnmRpl` / `lab_river_1` | `0.40` (L1) | `20` (L1) | `0.65` (L1) | `0.074` (L1) | layer 1+2 | `cm_mafr_labs003_cbm` (`256`) | `5.0` |
| Lab waterfall (`30054`) | `OlHnm` / `wtrf002` | overlay | — | `0.50` | none | — | `cm_mafr_labs002_cbm` (`512`) | `inf` (hard edge) |

In `africa_puddle`, the two `ShHnmRpl` draws (`29984, 29992`, `48` indices each) change `38.4%` of the frame (`3,138,468` pixels, mean `16.5/255`), confirming that puddles use the plain river model shader with shallow parameters; the two-layer and overlay draws change `0` visible pixels in those captures. `[capture]`

### Model Lighting Math (`Prim_TppRiverModelShHnmRpl`)

1. **Shadow:** One filtered comparison tap squared, faded to `1` between `30` and `70 m` (shifted by `1 - surfaceShadowRate`). `[shader]`
2. **Normal:** Two scrolled taps of `t1` (second at `0.97x` scale), summed, normalized, and transformed by the tangent frame. `[shader]`
3. **Screen-space ripples:** Three taps of the `512x288` camera-view ripple target (`t4`, or `t6`) form a red-channel slope rotated into camera horizontal axes and added with `ripplePower` (`20`). `[shader]`
4. **Refraction:** Samples `t3` at `screenUV + normal.xz * distortionPower` (mirrored at `0.995`), decoded with `GammaDecodeIshiyama` (`0.0159964x + 0.668276x^2 + 0.317465x^3`). **No depth check** is performed, so foreground objects bleed into refracted water. `[shader]`
5. **Cube reflection (`NCalcCubeMap`):** `fresnel = 0.05 + 0.95 * (1 - N.V)^5`. Decodes `t2` with `GammaDecodeIshiyama`. If `cubeIntensity > 1.1` (fort cave only), multiplies by `cubeIntensity`; otherwise multiplies by `max(0.45, saturate(1 / (exposure * 10000)))`, a blue-shifted sun tint clamped `(0.2, 0.2, 0.3)..(1, 1, 1)`, weather color, and optional iridescent oil pattern. It is **not** multiplied by exposure, and it **is** later attenuated by `shadowFactor`. `[shader]`
6. **Direct sun and ambient:** Diffuse uses `sun * N.L * shadow * (1 - f)` (`f = 0.3 + 0.7 * (1 - N.L)^5`); specular stretches normal XZ by `4x` with power `512`. Ambient is `(c0 * N.y + c1) * exposure` from `cPSLight[0..1]`. `[shader]`
7. **Combine and output:** `transparency' = 1 - (1 - transparency) * saturate((sceneZ - surfZ) * depthScale)`; `shadowFactor = saturate(shadow + (1 - fresnel))`; `body = lerp(albedo * (diffuse * shadowFactor + ambient), refraction, transparency')` (no `1 - F` weight on body); `spec = sunSpec + cube * fresnel * shadowFactor * reflectionRate`. Adds fog from `t12`, applies sRGB encoding (**no `TppTonemap`**), and multiplies RGB and alpha by soft edge `1 - (1 - saturate((sceneZ - surfZ) * lp[2].x))^3`. `[shader]`

### Ripples Are Contact-Driven, Not Rain-Driven

- In `africa_puddle` (where the player lies in water), `Primitive_Constant` (`0x8A694D7F`) renders ripples into `2150` at `512x288`, copies to `2153`, runs `CopyRenderBuffer` into the `512x288` ripple target (`21,528` non-zero texels, peak `9/255`), and clears `2150/2160` before scene rendering. Rain captures have no `512x288` ripple texture at all. `[capture]`
- `WaterRippleManager::EmitRipple` (`0x1406eed20`), the sole caller of `AddRipple` (`0x1406ef8e0`), has only five callers: `GeoMaterialInfoFinder::GetVfxName` (`0x140716230`), `TppHumanEffectObject2::CreateEffectOneWaterSplash` (`0x140742ef0`), `TppAnimalEffectObject2::EmitEffect` (`0x140745fc0`), `DemoDownwash::Update` (`0x1407b3b40`), and unused `GameUtilityImpl::CallWaterRipple` (`0x140a7eed0`). Rain does not emit ripples into this texture. `[decompile]`

## 5. Reflection Cubes (Water and Ground)

- `PrimRiverModelParamBody::InitMaterial` (`0x1406e3b40`; two-layer `0x1406e72a0`, overlay `0x1406eb090`) resolves `cubeMapName` (`+0x98`) once via `TextureResource::Find` (`0x1406f9ed0`) and binds it to `t2`. Neither weather, time, traps, nor Lua ever swap or blend river cubes. `fort` (`0x3ea03d99ef48`, cave cube `cm_afgh_cb_fort001`) is the sole group setting `cubeIntensity = 1.2`. `lightCaptureLocator` (`+0xa0`) references `*_TargetLP` grid points used for ambient light searches (`UpdateLightSearchPosition` `0x1406e5420`), not cube capture positions. `[decompile]` `[game files]` `[inferred]`
- **Load-order collisions:** `TextureResource::Find` returns the first loaded loader matching the 48-bit hash. Short keys collide across packs (`cmp` maps to `vllg003` or `remn001`; `cmp2` to `fort001` or `cita002_2nd`; `cm_mafr_labs002_cbm` to `labs002` or `labs003`). Five params reference a key absent from their own pack. `[decompile]` `[game files]`
- **Shipped inventory:** `140` unique river-family param entities (`84` model, `29` two-layer, `28` overlay; `141` total) reference `18` distinct BC1 LDR cubes. Alpha is `1` everywhere (no sky mask), and open-sky cubes bake clipped sun discs (`0.01%..5%` texels at `255`). Mother Base has no river-family water. At night the river cube floors at `0.45 * (0.2, 0.2, 0.3)` (`~9%` R/G, `~13%` B of the daytime image). `[game files]` `[shader]` `[inferred]`

| Cube File | Params | Size | Scene / Authored Weather | Decoded Mean (Upper / Zenith / Lower) |
|---|---|---|---|---|
| `cm_mafr_swmp001_cbm` | `59` | `512` | Open swamp, clear day, sun clipped | `(0.13,0.24,0.46)` / `(0.08,0.15,0.32)` / `(0.20,0.17,0.11)` |
| `cm_afgh_cb_vllg003` | `36` | `64` | Dry Afghan creek, clear day, sun clipped | `(0.22,0.36,0.54)` / `(0.15,0.25,0.41)` / `(0.27,0.18,0.10)` |
| `cm_mafr_fsol001_cbm` | `8` | `—` | Africa flow station clean pools, clear day | sun clipped |
| `cm_mafr_dmnd003_cbm` | `8` | `—` | Africa diamond mine area, clear day | sun clipped |
| `cm_mafr_svns001_cbm` | `6` | `—` | Savanna swamp edge, clear day | sun clipped |
| `cm_mafr_labs003_cbm` | `4` | `256` | Jungle canopy clearing (puddle), clear day | `(0.12,0.17,0.23)` / `(0.20,0.37,0.59)` / `(0.05,0.06,0.06)` |
| `cm_mafr_flst001_cbm` | `3` | `512` | Flow station yard, overcast day | `(0.19,0.20,0.20)` / `(0.17,0.18,0.20)` / `(0.12,0.10,0.09)` |
| `cm_afgh_cb_cita002*` | `4` | `—` | Citadel (two hand-edited cubes) | mixed |
| `cm_afgh_cb_fort001` | `2` | `128` | Cave with skylight holes (`intensity 1.2`) | `(0.19,0.11,0.09)` / `(0.36,0.27,0.24)` / `(0.08,0.06,0.06)` |
| `cm_mafr_labs002_cbm` | `1` | `512` | Misty waterfall gorge (`wtrf002`) | `(0.37,0.40,0.44)` / `(0.16,0.22,0.32)` / `(0.10,0.10,0.10)` |
| `cm_mafr_lafc001_cbm` | `1` | `512` | River gorge, clear day, sun clipped | `(0.13,0.23,0.44)` / `(0.08,0.15,0.31)` / `(0.20,0.17,0.13)` |
| `cm_mafr_dmnd002_cbm` | `1` | `256` | Mine tunnel lit by orange lamps | `(0.008,0.007,0.006)` / `~0` / `(0.019,0.022,0.021)` |
| `gr_cub01_sm_SkySpecCommon` | ground | `64` | Synthetic sky dome (G) + softboxes (R/B) | `(0.04,0.06,0.04)` / `(0.09,0.10,0.09)` / `0` |
| `cm_afgh_cb_comc001` | scene | `64` | Clear desert (`afgh` & `mafr` `t11`) | `(0.09,0.15,0.24)` / `(0.06,0.10,0.17)` / `(0.24,0.18,0.11)` |

- **Ground reflection cubes:** `start.lua` sets `gr_cub01_sm_SkySpecCommon` via `GrTools.SetEnvironmentSpecularCubeTexture` (`0x1401ffe40`); `TPPSunLightReflectMap` (`0xB7F05D55`) resamples it clamped `0..1` without reading the passed SH matrices, and `SunLight_DL_CS_ES` tints it by `EnviromentSpecularColor` (`0x237`) and an EV-table weight (`0x230..0x235`, `0` in rain). Separately, `g_ReflectionTexture` (`t11`, read by `67` `_vr` deferred and glass shaders) binds `cm_afgh_cb_comc001` in Afghanistan and Africa and `cm_mtbs_skyy001` at Mother Base; only Mother Base interiors, Cyprus, and prologue `s10010` swap it through trap volumes (`0x14077dc70`) or Lua (`0x140200530`). `[decompile]` `[game files]` `[shader]`

## 6. Marsh and Waterfalls

- **Marsh (`Primitive_TppMarshModelPrim` `0xAAF704F2` / `0xFC7E1303`; `Prim_TppMarshModelPrimHnm` `0xBAA0A20E` / `0x29413868`):** `TppMarshModelPrimitive` (`0x1406e1650`) loads `cubeMapPath` (`+0x90`) once in `MakeModelPrimitives` (`0x1406e1230`) into `t2` and only scrolls on update. No vanilla TPP `.fox2` in the scanned archives contains a marsh entity. Shader declares `t0..t2, t12, t13` (`s9..s11`), no scene copy, no shadow atlas, and no tone curve: Fresnel `0.2 + 0.8 * (1 - N.V)^5` times `m[1].y`, unscaled cube decode, unshadowed sun plus `2` point lights (power `64`), hemisphere ambient, fog, sRGB, and soft edge. `[decompile]` `[game files]` `[shader]`
- **Waterfalls:** No dedicated waterfall shader exists in the catalog. In the Africa lab capture, entity `wtrf002` is a `Prim_TppPrimRiverOlHnm` overlay referencing misty gorge cube `cm_mafr_labs002_cbm` (`512x512` BC1); which shader renders falling sheets elsewhere is not established from captures. `[game files]` `[capture]` `[shader]`

## 7. Depth, Motion, Shadows, and Cross-Check

- **Depth and motion:** No water shader writes motion vectors. Only Fourier `HQ`/`LQ` write depth—into `2160`, which is never bound as an SRV anywhere in the frame. Velocity, depth of field, and motion blur all read G-buffer depth `2166`, so water pixels carry the motion and depth of whatever lies behind them. `[capture]`
- **Sun shadow atlas (`2109`):** No water shader draws into the `8192x8192` shadow atlas (`25.1%` of the puddle bed and `99.8%` of the hillside river bed receive direct sun, `42.8%` inside cascades). `[capture]`
- **Rain wet surfaces (`mb_rain`):** `TppRainFilterDepthCapture` (`0x7F9904C8`) renders `6` top-down occlusion draws (`512x512`). After G-buffer decals, `TppRainFilterGBufferMaterial` (`0x2C230875`) reads copies of albedo (`2181`) and material (`2187`), depth (`2166`), and occlusion (`t0`), scaling roughness above `0.2` toward `0.4375 * (r - 0.2) + 0.2` (masked by `saturate(viewZ / 3)` and occlusion test with `0.04` margin). Normals are untouched. `[capture]` `[shader]`
- **Cross-check against `src/games/mgsv/`:** All `11` water port pairs in `water/ocean.hpp`, `water/river.hpp`, and `shaders.hpp` (`TWINS`) match the May/February hash table above exactly. `engine/build.hpp` verifies `RIVER_SCROLL_UPDATE` (`0x6E9110`) and `WEATHER_RAIN_STRENGTH` (`0x6ADD80`). Note that `water/river_native.hlsli` declares `t0`, `t4`, `t5` inside its `#else` branch for all non-model kinds, whereas the compiled retail `Overlay` strips `t3/t4` and `Downwash` strips `t0/t4/t5`. `water/ocean_24h.hlsli` matches the retail color constants `(0.26, 0.28, 0.34)` and `(0.105, 0.12, 0.15)` exactly. `[shader]` `[decompile]`
- **Open items:** What triggers February vs May shader hash selection; whether scene copy 1 runs with SSR completely disabled (`mb_nossr` still executed `LocalReflection`); render states of marsh, 24-hour ocean, base ocean, downwash, and non-captured river variants; visible look of two-layer and overlay draws; whether submerged pillars near Mother Base enter `2166`; and which hash wins unresolved cube key collisions. `[inferred]`
