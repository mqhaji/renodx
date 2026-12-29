# Particles and effects

This note documents how unmodified retail build 1.0.15.4 of *Metal Gear Solid V: The Phantom Pain* manages, selects, lights, and renders particles, fire, smoke, liquids, water, sky effects, and screen-space special effects. It covers both shader pools (`fox::fx::ShaderPoolManager` and `tpp::ef::ShaderPoolManager`), shader suffix meanings, material node selection tables across the game's 1,202 effects, lit smoke and dust light rates, fire and ember texture inventories, liquids/splashes/raindrops/glass shards, and screen-space effects including heat haze, footprints, sand wind, foot shadows, fire lights, and wormhole. Every virtual address assumes image base `0x140000000` (`RVA = VA - 0x140000000`).

Evidence tags: `[decompile]` retail decompilation or exe disassembly/bytes (dev symbols used only for names); `[shader]` shader assembly, decompiled HLSL, or constant-buffer reflection; `[capture]` frame captures or draw censuses of the unmodified game; `[game files]` shader catalog entries or extracted `.vfx`/`.ftex` asset data; `[inferred]` reasoning from the tagged evidence, not directly observed.

## Shared primitive execution rules

All particle and effect primitives draw inside the `PRIMITIVES` plugin `[decompile]`. `fox::gr::Primitive`'s constructor (`0x1401E7560`) copies `PrimitiveDesc+0x04` (flags) to `Primitive+0x130` `[decompile]`. `Primitive::Initialize` (`0x1401E8100`) sets bit `0x800` whenever any bit in `0x7000` is set, and `BuildMacroPackets` (`0x140302560`) assigns primitives with `0x800` to pass B (after the scene copy) and those without `0x800` to pass A (after `LOCAL_REFLECTION`, before the scene copy) `[decompile]`:

- Pass A (stage 10, job 0): Fourier ocean patches (`0x2` / `0x102`) and Fill (`0x200212`), 24-hour ocean base board (`0x200212`), marsh (`0x200082`), laser beam primitive 1 and IR sensor line (`0x96`), mirror surface (`0x12`), and the `TppSkyClouds3` dome (`0x94`) `[decompile]`, `[inferred]`.
- Pass B (stage 11, job 0): rivers (`0x202882`), 24-hour ocean (`0x201A82`), laser beam primitive 2 (`0x2987`), laser dot (`0x802812`), cigarette smoke (`0x201A16`) and ember (`0x1A16`), throwing arc/blast and foot shadows (`0x2806`), active sonar (`0x806`), footprints (`0x200A96`), sand wind and heat haze (`0x2802`), high-speed dust (`0x202802`), and fire lights (`0x802802` / `0x802903`) `[decompile]`, `[inferred]`.

None of these surfaces writes the G-buffer (skid marks are the exception; they use the deferred raw-decal path) `[decompile]`, `[shader]`. Most forward effect shaders sample the 512×256 volumetric fog atlas `g_tex_fog` (`t12`), drawn in stage 1 by `GLOBAL_VOLUMETRIC_FOG` with `VolFog_TppVolFog` (`0x99BEE81F`), via `EncodeFogCameraZ` / `GetVolumetricFog2D` `[shader]`, `[capture]`. All `Primitive*` shaders write two render targets (`outColor` and `outColorSub`) through `OutputColorBufferSoftBlender`, weighting each by its own depth-blend factor so the second target feeds the half-resolution shrink path `[shader]`, `[inferred]`. Several end with `TppTonemap` and/or linear-to-sRGB encoding with premultiplied alpha `[shader]`.

Depth-write state comes from the shader pack render state rather than engine code `[capture]`. The only depth-writing draws observed in `PRIMITIVES` are `Primitive_TppFourierOceanHQ` / `LQ` and `opaque` lit particles (`Prim_Poly_LitDP1*_NS_VF` / `_VF_EX`) `[capture]`.

## `fox::fx::ShaderPoolManager` (86 particle shaders)

`fox::fx::ShaderPoolManager::SetupShader` (`0x141B1FA40`; singleton getter `0x141B1FA30`; shader pointer table at `+0x28`) builds 86 shaders: indices `0–39` are base variants, `40–78` are `_VF` variants, and `79–85` are `_VF_EX` variants `[decompile]`. All 86 exist in the shader dump across their variant combinations `[game files]`.

### Suffix meanings

| Suffix | Meaning | Evidence |
|---|---|---|
| `_VF` | Volumetric fog applied: samples `g_tex_fog` (`t12`) and uses `m_fogParam[1]` and `m_renderInfo` (~90 extra instructions). Non-`_VF` particles receive no fog at all | `[shader]` (diff of `0x1CFDD010` vs `0xD4875E7E`, `0x9A9BFBA6` vs `0xA21162DF`) |
| `_DL` | Dynamic Luminance (`FxDynamicLuminanceMaterialNode`: `minExposure`, `maxExposure`, `blendType`, `luminance`). Pixel shader is identical to non-`_DL`; the vertex shader remaps intensity by exposure: `t = saturate((-log2(exposure) - m[0].x) / (m[0].y - m[0].x))`, `I = lerp(m[0].z, m[0].w, t) / exposure` | `[shader]` (VS diff `0x94F014FE` vs `0xB5CBCF5C`), `[decompile]` |
| `_NS` | No shadow: omits `inShadowTexture`, `m_lightParams[8]`, and `m_shadowProjection2`. Selected when fx property `receiveShadowMap` (StrCode64 `0x2515AD94236D`) is `false` | `[shader]`, `[decompile]` (`0x141B501E0`) |
| `_EX` | Extra shadow quality: exists only on shadow-receiving lit shaders (slots `79–85`). Adds `m_shadowProjection` and `m_view` on top of `_VF` to select between both shadow cascades | `[shader]` (`0xE65644C0` vs `0x9B2290AD`), `[decompile]` (`0x141B20E40`) |
| `TA` | Texture animation blend (flip-book frame blending): adds a second texture sample at `v5.xy` interpolated by `v5.z`. Driven by `textureAnimeBlend` (`...Frame/Width/Height/RandomStart/Clamp`) | `[shader]` (diff `0x9A9BFBA6` vs `0x2E4AFFFD`), `[decompile]` |
| `DP1`, `DP2`, `DP3` | Directional (sun) plus 1, 2, or 3 point lights (`cb3` `lp[2..3]`, `[2..5]`, or `[2..7]`) | `[shader]` |
| `LitD_Fast` | Hemisphere ambient plus sun only (no point lights) | `[shader]` |
| `Softblend` vs `FastDraw` | Soft-particle fade against two scene depths versus a hard depth test | `[shader]` (diff `0x1CFDD010` vs `0x2EE6F550`) |

Both particle render targets output premultiplied sRGB-encoded color (`o0`), with `o1` masked by a depth comparison for the half-resolution shrink path `[shader]`, `[inferred]`.

### Material node setup and pool index selection

Each `fox::fx` material node calls `MaterialObjectBase::BindShader(material, base, vf, extra, ...)` (`0x141B20A30`) during `SetupMaterialModule` to attach a `(base, _VF, optional extra)` triple `[decompile]`. `MaterialObjectBase::BindParameter` (`0x141B209E0`) attaches material `float4` constants by slot `[decompile]`.

At runtime, `RebindShader` (`0x141B20E40`) and `MaterialManager::Update` (`0x141B20EC0`) pick slot 1 (`_VF`) when the main viewport scene's `SceneGlobalVolumetricFogParameter+0x70` is set (`CheckVolumeFogEnable`, `0x141B20A80`), slot 2 when `EffectSetting+0x1C == 2` and slot 2 is non-null, and slot 0 otherwise `[decompile]`. For lit `_NS` shaders, slot 2 holds the `_VF` shader, so `EffectSetting+0x1C == 2` forces volumetric fog even when global volumetric fog is off `[decompile]`.

`LightInfluenceMaterial` (`0x141B501E0`) reads `shaderType` (`0–3`), `receiveShadowMap`, `textureAnimeBlend`, `softBlend`, `softBlendFactor`, `opaque`, `cameraZOffset`, `cameraFadeInNear/Far`, `textureFile`, `ambientRate`, `directionalLightRate`, and `pointLightRate` `[decompile]`. The three rate values pack into `cb4` `m_materials[0].xyz` `[shader]`. Its lookup tables are `s_shaderInfomation` (`0x1424DD9A0`, stride `0x1C`), `s_extraShaderInfomation` (`0x1424DDA10`, stride `0x14`, used for shape types `1` and `2`), and the trail table (`0x1424DDA60`: `Trail_Lit1` `33/34`, `_VF` `72/73`, used for shape type `3`) `[decompile]`:

| `shaderType` | Base (`shadow / +TA / NS / NS+TA`) | `_VF` (`shadow / +TA / NS / NS+TA`) | Extra slot 2 (`shadow / +TA / NS / NS+TA`) |
|---|---|---|---|
| `0` (`LitDP1`) | `18 / 19 / 24 / 25` | `57 / 58 / 63 / 64` | `79 / 80 / 63 / 64` |
| `1` (`LitDP2`) | `20 / 21 / 26 / 27` | `59 / 60 / 65 / 66` | `81 / 82 / 65 / 66` |
| `2` (`LitDP3`) | `22 / 23 / 28 / 29` | `61 / 62 / 67 / 68` | `83 / 84 / 67 / 68` |
| `3` (`LitD_Fast`) | `30 / 30 / 31 / 31` | `69 / 69 / 70 / 70` | `85 / 85 / 70 / 70` |

Other `fox::fx` material node setup functions bind these pool indices (verified against the table byte offsets in `engine/build.hpp`, where each slot is `index * 8` from `ShaderPoolManager+0x28`) `[decompile]`:

- `FxConstantMaterialNode` (`0x141B4E1C0`): `FastDraw` `5` (`+0x28`), `Softblend` `9` (`+0x48`), `TexAnmSoftBlend` `11` (`+0x58`), `CamDotNrmAlp` `12`, `Trail_Softblend` `35` (`+0x118`); `_VF` variants `45 / 48 / 50 / 51 / 74` `[decompile]`. Its node-data blend type sits at offset `+0x0C` inside `NodeSetupInfoBase`'s stored data pointer (`setup_info+0x20`, flag `0x04` at `+0x19`, data pointer at `+0x08`) `[decompile]`.
- `FxDynamicLuminanceMaterialNode` (`0x141B519C0`, verified in `src/games/mgsv/engine/build.hpp`): `FastDraw_DL` `14` (`+0x70`), `Softblend_DL` `15` (`+0x78`), `TexAnmSoftBlend_DL` `16` (`+0x80`), `Trail_Softblend_DL` `36` (`+0x120`); `_VF` variants `53` (`+0x1A8`), `54` (`+0x1B0`), `55` (`+0x1B8`), `75` (`+0x258`) `[decompile]`. Note: automated dev-to-retail matching in `mgsv.db` swaps the `AUTO` names of `0x141B519C0` and `0x141B4F7F0`; the retail shader pool offsets confirm `0x141B519C0` is `DynamicLuminanceMaterial` and `0x141B4F7F0` is `CameraCorrectionMaterial`.
- `DistortionMaterial` (`0x141B4EF10`): `Poly_Distortion` `4`, `Trail_Distortion` `32`; `_VF` `44 / 71` `[decompile]`.
- `CameraCorrectionMaterial` (`0x141B4F7F0`; `CamDot*` `12 / 13`, `_VF` `51 / 52`) `[decompile]`.
- `ScrollAnimationMaterial` (`0x141B523C0`, `RainScroll` / `SunshineScroll`) and `OldVersionMaterialNode` (`0x141B50E00`, decals/blood via `s_bindShaderInfomations`) use pool tables not dumped here `[decompile]`.
- Bullet tracers (`Prim_Poly_BulletLine*`) use `fox::fx` pool slots `37–39` and `_VF` `76–78` via `FxBulletLineProgramEffect` `[decompile]`.

Known pixel shader hashes for the lit `fox::fx` triples (`_NS` / `_VF` / `_VF_EX` or `_NS_VF` / `_VF` / `_VF_EX` matching `src/games/mgsv/shaders.hpp`) `[shader]`, `[game files]`:

| Shader family | Hashes |
|---|---|
| `Prim_Poly_LitD_Fast` | `0x73CC2D1E`, `0x7C887529`, `0x86C15FD3` |
| `Prim_Poly_LitDP1` | `0xA21162DF`, `0xE65644C0`, `0x9B2290AD` |
| `Prim_Poly_LitDP2` | `0x835A5097`, `0xF3BBA0EC`, `0x57DC1FF0` |
| `Prim_Poly_LitDP3` | `0x6A9A6354`, `0xE26EEEBD`, `0x3C49F8EA` |
| `Prim_Poly_LitDP1TA` | `0xB170995D`, `0xD24D642A`, `0x29CDBB60` |
| `Prim_Poly_LitDP2TA` | `0x42EA9E8C`, `0x11017E15`, `0xB30A3B17` |
| `Prim_Poly_LitDP3TA` | `0xD350003A`, `0x28322E91`, `0x2F1A132B` |
| `Prim_Trail_Lit1` | `0xD37E256A`, `0x16403325` |

### Pass A vs pass B and lighting of `fox::fx` lit particles

`SpriteShape::LocalWork` (`0x141B65790`) ORs the emitter's sort flag from table `0x1424DE8F8` (`{0x2000, 0x2000, 0x2000, 0x6000}`) plus `0x200` unless bit 8 is set in the material info flags `[decompile]`. `LightInfluenceMaterial::LocalWork::Setup` (`0x141B500D0`) writes material flags `0x200012` normally, or `0x20000A` when `opaque` is set `[decompile]`. Because `0x20000A` clears bit `0x10` and sets bit `0x08`, `opaque` lit particles skip the `0x7000` sort flag, draw in pass A with alpha-test (`cb5[12].z < 0` discards below `0.496`), and write depth `[decompile]`, `[shader]`, `[capture]`. Non-opaque lit particles receive `0x800` and draw depth-sorted in pass B `[decompile]`. Bit `0x200000` queues the primitive into `LightSearchJob` via `PrimitiveSetupLauncherJob::Do` (`0x1402B7270`), and `BuildPrimitiveCommandsInstance::UpdateState` (`0x1403065D0`) uploads `ApproximatedLight` to `cb3[0..7]` `[decompile]`.

Lit particle shading uses no normal vector (`N·L` is omitted) `[shader]`:

- Hemisphere ambient: `(lp[0] + lp[1]) * exposure * ambientRate`, reading only the upper (`+Y`) color from `ApproximatedLight` `[shader]`, `[inferred]`.
- Sun: `m_localParam[1] * exposure * directionalLightRate`, multiplied by one `SampleCmp` from `m_shadowProjection2` on shadowed variants, two cascades on `_EX`, or unshadowed on `_NS` `[shader]`.
- Point lights: `DP1` reads `lp[2..3]`, `DP2` reads `lp[2..5]`, `DP3` reads `lp[2..7]`, and `LitD_Fast` reads none. Falloff uses inverse square with a `max(d, 0.01)` distance clamp and `-k * d²`, scaled by `pointLightRate` `[shader]`.
- No SSAO, no reflections, no GI; volumetric fog only in `_VF` variants `[shader]`.

### Producers of `.vfx` effects

Effect definitions live in `.vfx` assets outside the executable `[game files]`. Callers of `fox::fx::Effect::Create` (`0x141B19340`) identify the runtime producers: `BulletEffectControllerImpl` (impacts and ricochets), bullet marks, `BlastSystemImpl`, `ShellGameObjectImpl`, `ThrowingGameObjectImpl`, casings, gatling gun, helicopter effects, `TppHumanEffectObject2`, `TppAnimalEffectObject2`, `FxMotionEventCallback`, Fulton balloons, decoys, supply boxes, breakable/dynamic gimmicks, electric cables, candle lights, cigarette smoke, molotov and spreading fire, weather rain/sandstorm/thunder, floor rain splash, laser sight, lens flare, `fox::demox` cutscenes, and `fox::gk::EffectBuilderEffects` map-placed effects `[decompile]`. In captures, `FastDraw_DL_VF` is the most frequent draw across scenes (peaking at 157–180 draws in Mother Base night frames), while `LitD_Fast_NS_VF` and `LitDP1TA_NS_VF` represent cheap lit smoke/dust and opaque `LitDP1_*` in pass A represent debris or sparks `[capture]`, `[inferred]`.

## `tpp::ef::ShaderPoolManager` (48 game-specific shaders)

`tpp::ef::ShaderPoolManager::SetupShader` (`0x1407A2210`; singleton getter `0x1407A2200`) builds 48 game-specific shaders `[decompile]`. The fx node shape byte (`MaterialNodeSetupInfo+0x11`) chooses sprite (`1`) versus plane/poly (`2/4/5`) `[decompile]`.

| Index | Shader | Setup function | Selection / notes | Lighting `[shader]` |
|---|---|---|---|---|
| `0` | `Primitive_Liquid` (`0x5E75C67A`/`0x5F5030CD`) | `TppLiquidMaterial` (`0x140791FD0`) | Shape `2/4/5` | Sun (unshadowed), 1 point light, hemisphere, scene-copy refraction (`t1`), soft depth |
| `1` | `Primitive_LiquidSprite` (`0x0EC8F426`/`0x2D3073B0`) | Same | Shape `1`, shadow `false` | Sun, 2 point lights, hemisphere, distortion |
| `2` | `Primitive_LiquidSprite_Sdw` (`0x2F0B1BF6`/`0xE5AA2B78`) | Same | Shape `1`, shadow `true` | Same plus sun cascade shadow (`t14`) |
| `3` | `Primitive_Liquid2Final` (`0x061E2812`/`0xA5CF9E98`) | `TppLiquidMaterial2` (`0x1407927A0`) | Shape `2/4/5`, prop `0xEDB348428ECB == 0` | Sun with 3-cascade tap (`t14`), 2 point lights, hemisphere, cube `t2`, scene refraction (`t1`), volfog |
| `4` | `Primitive_Liquid2FinalUltra` (`0x4467969D`/`0x92DC5F8B`; `_ln` `0x4DAB3E0D`/`0x554FD4FE`) | Same | Shape `2/4/5`, prop `!= 0` (`t3` extra normal) | Same plus normal map |
| `5` | `Primitive_LiqSprt2Final` (`0xF7053A78`/`0xB8A452A8`) | Same | Shape `1`, prop `== 0` | Same as `3`, sprite |
| `6` | `Primitive_LiqSprt2FinalUltra` (`0x0291FC7A`/`0xF5244D7A`; `_ln` `0x6E55DD95`/`0xA9363874`) | Same | Shape `1`, prop `!= 0` | Same as `4`, sprite |
| `7` | `Primitive_TppFxRain` | `TppFxRainMaterial` (`0x140790620`) | Material flag `+0x54` bit 3 clear | 1 point light + spark light, rain color correction, interrupt mask `t4` |
| `8` | `Primitive_TppFxRain_Boost` (`0xCB0DD04E`/`0x4C280302`) | Same | Material flag `+0x54` bit 3 set | 3 point lights, normal map, cube `t3`, Fresnel, interrupt mask `t4` |
| `9` | `Primitive_TppFxFire` | `TppFireMaterialNode` (`0x140794330`) | Pool `+0x48`; single user `firvolwrp02` | Unlit (texture × vertex color), volfog, soft depth |
| `10` | `Primitive_TppFxSmoke_Sandstorm` (`0xA23B6204`/`0x5F1C8F6B`) | `TppFxSmokeMaterial` (`0x140794780`) | Pool `+0x50` | Sun (rate `0.6`), hemisphere (`0.2`), 2 point lights, interrupt mask `t1`, volfog, noise dither |
| `11` | `Primitive_TppFxSmoke_Noise` | Same | Pool `+0x58` | Sun, hemisphere, 3 point lights, interrupt mask, volfog |
| `12–19` | `Primitive_TppFxScattering[_NA][_S][_VF]` | `TppFxScatteringMaterial` (`0x140793C60`) | Pool `+0x60..+0x98` | Unlit, `linearExposure × scaleColor`, own fog (`CalcVolumeFogColorScat`); `_NA` adds soft depth |
| `20–27` | `Prim_TppSkyCld3*` | `SkyClouds3Ctrl::BindShader` (`0x140730F00`) | `20 + 4*GA + 2*SRGB + (no mid/low)` | Dome, low/mid cylinder textures, `inLightInfo`, volfog, `TppTonemap` |
| `28` | `Primitive_TppFxSpecLight` | No reader found in retail code | — | Unlit + albedo/normal |
| `29` | `Prim_Poly_SpecLit` (`0x090078E1`) | `TppFxSpecularLightInfluenceMaterial` (`0x140796B40`) | `s_shaderInfomation` `0x14220F138` = `{29, 2, 2}`; shape `1` | Sun with cascade shadow, hemisphere, 2 point lights (specular), volfog |
| `30–33` | `Prim_TppFxGlassMat[_col/_comref/_comref_col]` | `TppFxGlassMaterial` (`0x140794EA0`) | Pool `+0xF0..+0x108`; **unused in retail data** | Sun (shadowed), 3 point lights, hemisphere, node cube or `g_ReflectionTexture` |
| `34–35` | `Prim_Poly_FastDraw_SSky[_VF]` (`0xB4AF3A07`/`0xB26F03DB`, `0x60A50F81`/`0x5617D364`) | `TppConstantSkyMaterial` (`0x1407964A0`) | Node type | Unlit, own sky fog, `TppTonemap` |
| `36–38` | `Draw2D_TppPicture` / `Noise` / `InterlaceFilter` | Filter workers `0x1407B5AA0`, `0x1407AE8C0`, `0x1407B61C0` | `DRAW2D` post-FXAA | Screen filters |
| `39–42` | `DR_VolFog_TppTonemap[_MD]`, `DR_TonemapRainFilter[_NoIR]` | `DeferredRenderingControl` (`0x146695530`) | Deferred composition | — |
| `43` | `VolFog_TppVolFog` (`0x99BEE81F`) | `VolumetricFogDrawer::Update` (`0x1407A0490`) | Pool `+0x158` | Fog atlas (height fog + interrupt mask `t0`, no shadows) |
| `44–46` | `Sky_Draw_Tpp` / `TppBaked` / `TppNoSky` (`0x1BCEA8E0` / `0x9EC71292` / `0x75B74D23`) | `SkyDrawer::Update` (`0x1407CB350`) | Pool `+0x160/+0x168/+0x170` | Sky dome |
| `47` | `TppRainFilterDepthCapture` | `impl::MaterialManager::CheckIn` (`0x1406BEDB0`) | Top-down 512×512 shelter capture | Rain/sand/fog interrupt depth |

Note on `TppLiquidMaterial2` (`0x1407927A0`): it binds six constant vectors where slot `3` (fourth constant) holds `{fresnelBias, fresnelPower, fresnelScale, 0}` `[decompile]`.

## Fire, embers, smoke, and light rates across the 1,202 effects

### Fire and ember material inventory

A full scan of the game's 1,202 effect files (two lamp bulbs without textures fail parsing) yields 2,966 textured materials `[game files]`. Self-lit fire and fireball layers use two `fox::fx` material node types plus one `tpp::ef` node `[game files]`, `[decompile]`:

- `FxDynamicLuminanceMaterialNode` (`0x141B519C0`, sole user of `_DL` shaders): authors two screen-brightness targets, one for dark scenes (EV 4) and one for bright scenes (EV 16), interpolated by exposure in the vertex shader `[decompile]`, `[game files]`. Of 294 flame shapes, 230 keep the same brightness at both exposures, 50 are dimmer in bright scenes (for example torch `1.0` to `0.01`, drum `60` to `7`), and 14 are brighter `[game files]`. Brightness values vary widely even on the same texture (`firanm05_mk`: `0.1` to `60`; `firanm02_iy`: `1` to `300`) and do not correlate with authored flame depth (rank correlation `0.06` across 64 additive flames) `[game files]`.
- `FxConstantMaterialNode` (`0x141B4E1C0`): stores raw luminance in `cd/m²` directly, with no exposure remap `[decompile]`, `[game files]`. Its blend type is stored at offset `+0x0C` of the node's data block `[decompile]`.
- `TppFireMaterialNode` (`0x140794330`, `Primitive_TppFxFire`): has exactly one user in retail data, `firvolwrp02` (Man on Fire teleport) `[game files]`.

Across the 2,966 textured materials, **28 textures** in `/Assets/tpp/effect/vfx_pic/` paint flames and fireballs (25 fire/explosion textures and 3 white smoke textures reused for fire: `fx_smkcom09_ks_alp_clp`, `fx_smkcom10_ks_alp_clp`, and `fx_smkplr06_ks_alp_clp`) `[game files]`:

- 360 materials are fire across 209 burning effects (371 flame shapes; 108 additive flames with median authored depth `0.27 m`, range from `<2 cm` to `>1.5 m`; 194 alpha-covering flames) `[game files]`.
- 53 materials reuse flame or smoke textures with additive blending for non-fire effects (21 distinct `(path, in_dark, in_light)` signatures: muzzle flashes `mzf*`, bullet hits `hitblt*`, ricochets `rct*`, sparks `spk*`, spent explosion smoke `expcom*`/`smkbrk*`, and electric explosion `expsmk05_s2`) `[game files]`.
- 89 materials using the three smoke textures stay below screen brightness `2.0` (dim glowing smoke), 27 carry non-fire tints, 102 belong to other material classes sharing those textures, and 2,333 use unrelated textures `[game files]`.
- Flame texture+tint green-over-red median is `0.22` (hospital `0.19`, burning people/objects `0.21`, Man on Fire `0.23`, torch/drum `0.26–0.31`, explosions `0.31` up to `0.55`, candle texture `0.90` near-white) `[game files]`. Steady lamps accompany only the torch and drum (`12,999–14,947 lm` at `2300 K`); explosion lamps (`expfir06`, `wepexppt101`) sit at `2129–2349 K` `[game files]`.

Embers and glowing chips use **3 textures**: `fx_dstrocblr02_ks_alp_clp` (`0x1CBADA656FFCA`, brightest `0.475`, also reused for hot metal sparks with green/red `>= 0.262` whereas fire debris is `<= 0.168–0.200`), `fx_spk02_st_alp_clp` (`0x358C3A0D41B1A`, brightest `0.872`), and `fx_splfir01_iy_alp` (`0x10F41D7436508`, brightest `0.925`) `[game files]`. Embers using `FxConstantMaterialNode` carry authored luminance values between `55` and `3,000 cd/m²` `[game files]`.

A full breakdown of an explosion (`expfir12_l1`, `expfir12b_l1`, `expfir12c_l1` from `mafr_flowStation`) illustrates how the game layers fire effects `[game files]`:

1. Fireball flip-book `fx_expanm06` (8×8 frames), both covering and additive, screen brightness `2.5`, white tint `[game files]`.
2. Covering hot smoke `fx_smkcom13` and `fx_smkcom21`, brightness `8–9` (bright) / `10` and `4` (dark), tint shifting from `(0.78, 0.20, 0.08)` at birth to `(0.12, 0.046, 0.022)` at 15% life and `(0.015, 0.010, 0.005)` after one third `[game files]`.
3. Additive halos `fx_flrcom01`, `21–52 m` wide, brightness `5` and `100` (bright) / `50` and `100` (dark), tint `(1.0, 0.28, 0.07)` `[game files]`.
4. Embers `fx_dstrocblr02`, 30 per frame, brightness `10`, tint `(1.0, 0.071, 0.0)` `[game files]`.
5. Covering dust/gray-brown smoke `fx_dstcom01` (`0.22`), `fx_smkcom13` (`0.5`), and lit smoke planes `fx_smkplr06` `[game files]`.
6. Late black smoke `fx_smkcom21` (`0.8` bright / `0.25` dark) lasting 25 seconds, paired with a point light `[game files]`.

Red alarm beacons (`lgtalmred02_s0FG`: 322 placed; `lgtalmred02m_s0`: 21; `lgtalmred04_s0`: 21; `itmlgtred01_s0`) combine three additive sprites at fixed screen brightness: a 4 m red halo and 0.3 m core (`fx_flrcom01_iy_alp_clp`) plus 1 m star rays (`fx_flr11_iy_alp_clp`), pulsing `0 -> 1 -> 1 -> 0` over 80 frames with up to 108 frames of random delay `[game files]`. Only `itmlgtred01` carries an engine light; muzzle light `mchmgslgtmzf01_s0` node 6 shares the texture and brightness `[game files]`.

### Lit smoke, dust, and effect light rates

Across 940 lit materials found in the 1,202 effects `[game files]`:

- Of 619 lit particle materials, 318 use `ambientRate = 1.0` and `directionalLightRate = 0.25`, matching an isotropic white scattering medium `[game files]`.
- 116 lit materials weight directional sunlight higher than ambient: 105 liquids and glass shards, plus 11 smokes `[game files]`.
- `Primitive_TppFxSmoke_Sandstorm` (`0xA23B6204`, twin `0x5F1C8F6B`) sets `ambientRate = 0.2` and `directionalLightRate = 0.6` `[game files]`. `Primitive_TppSandWind` (`0x49CCEBC1`, twin `0xCC05FAFC`) uses a constant gray ambient term `[shader]`.

## Liquids, splashes, raindrops, and glass shards

Across retail effect files, 321 materials belong to the liquid family: 162 sprites (airborne water/spray), 125 planes (ripples, foam, shards, blood pools), 22 plain, and 12 others `[game files]`. `TppLiquidMaterialNode` (`0x140792600`) and `TppLiquidMaterial2Node` (`0x1407930D0`) drive them `[decompile]`. In captures, `Primitive_Liquid2Final` / `Primitive_LiqSprt2Final` count 50/50 at the Afghanistan hillside, 22/18 on typical Mother Base frames, 72/89 in Mother Base rain, 92/62 at the base of an African waterfall (covering 61% of the frame), and 0 in the ACC `[capture]`. Floor rain splashes are spawned by `TppFloorRainSplash` (`0x14072B9C0`) `[decompile]`.

Every liquid2 shader (`Liquid2Final` `0x061E2812`/`0xA5CF9E98`, `LiqSprt2Final` `0xF7053A78`/`0xB8A452A8`, `Liquid2FinalUltra` `0x4467969D`/`0x92DC5F8B`, `_ln` `0x4DAB3E0D`/`0x554FD4FE`, `LiqSprt2FinalUltra` `0x0291FC7A`/`0xF5244D7A`, `_ln` `0x6E55DD95`/`0xA9363874`) and `Primitive_TppFxRain_Boost` (`0xCB0DD04E`/`0x4C280302`) reflects a **single fixed global cube map**: `/Assets/tpp/effect/gr_pic/gr_cub01_ks_cbm_nmp.ftex`, loaded once by `TexturePoolManager::Reserve` (`0x140723880`, initializer `0x141FF22B0`) and returned by `FxConfiguration::GetLiquidSpecularCubeMap` (`0x140723650`) `[decompile]`. It is bound at `t2` by `TppLiquidMaterial2` and `t3` by `TppFxRainMaterial` (and also serves as the fx decal specular cube via `DecalShapeNode::SetDecalSpecularCubemapTexture`) `[decompile]`. It never changes with location, time, or weather `[decompile]`.

`Liquid2Final` lighting computes `GetLiquid2DirectionalLightRate * sun` (with 3-cascade comparison shadow at `t14` and `cb3[8]` fade), `GetLiquid2PointLightRate` times **two** approximated point lights (`cb3[2..5]`, not three), `GetLiquid2AmbientRate * hemisphere`, Fresnel cube reflection (`bias`, `power`, `scale` split into `inCubemapTotalScale` and `inCubemapDirectionalLightScale`), scene-copy refraction (`t1`), volumetric fog, and soft depth blend against `t13` `[shader]`.

Rain particles (`TppFxRainMaterial::UpdateMaterialParameter`, `0x140790D50`) bind the 512×512 top-down shelter depth map (`TppRainFilterInterruptManager::GetInterruptTexture`) at `t4`, the manager's projection (`+0x60`) as parameter 3, and a focal-length fade-in `[decompile]`. `Primitive_TppFxRain_Boost` omits directional sunlight and hemisphere ambient, relying visually on the fixed cube map `t3` alongside three point lights and a spark light `[shader]`, `[capture]`.

Window glass shards are drawn by `Liquid2Final` rather than `Prim_TppFxGlassMat*` (`TppGlassMaterialNode` appears in `0` of `2,497` extracted effect files, whereas `TppLiquidMaterial2Node` appears in 363, rain in 4, smoke in 10, fire in 1, scattering in 5, constant sky in 2, and weather scroll in 7) `[game files]`. Exactly 24 of the 321 liquid materials are glass shards, identified by two textures: `fx_dstgls06n_ks_alp_clp` (`0x29D169C677B44`) and `fx_dstgls06n_ts_alp_clp` (`0x2B01C666376E9`) `[game files]`. Bullet marks on glass (`fxm_blmk_glas002n`) are separate `[game files]`.

Blood decals use the `fox::fx` pool's `Prim_Decal_Blood(_VF)` (multiplies by `inLightAccDiffuse`) and `Prim_Decal_BloodAnm(_VF)` (3 point lights, shadow, `inLightAccDiffuse`, and specular cube), not the `tpp::ef` liquid shaders `[shader]`, `[game files]`.

## Water and sky summary

### Water systems

- **Rivers (`PrimRiverModelParamBody`, `Prim_TppPrimRiver*` / `Prim_TppRiverModel*`)**: drawn in pass B. `InitMaterial` (`0x1406E3B40`) binds `t0` base, `t1` normal, `t2` per-river entity cube (`cubeMapName`), `t3` back-buffer scene copy (refraction), and `t4` ripple sub-viewport texture (or `t6` on two-layer `Tl*` variants) `[decompile]`. `lightCaptureLocator` (`+0xA0`) positions the light search (`0x1406E5420`) `[decompile]`. `PrimRiverModelManager::Update` (`0x1406E5270`) writes weather color param 4: clear `(1, 1, 1, 1)`, sandstorm `(0.30, 0.20, 0.04, 1)`, others `(1.0, 0.7, 0.6, 1)` (`0x1421E7B90`, `0x1420B6300`) `[decompile]`. `Prim_TppRiverModelShHnmRpl` (`0x66C42673`) uses shadowed sun, hemisphere ambient, zero point lights, Fresnel `0.05 + 0.95*(1-N·V)^5`, oil iridescence, refraction, depth transparency, and volfog `[shader]`. `WaterRippleViewportBody` (`0x1406F0540`) registers the ripple texture and switches rivers to `*Rpl` shaders `[decompile]`.
- **Marsh (`MarshModelPrimitiveBody`)**: drawn in pass A (`Primitive_TppMarshModelPrim` `0xAAF704F2`, `Hnm` `0x29413868`). Uses entity `cubeMapPath` (`0x1406E1650`), unshadowed sun, 2 point lights, hemisphere ambient, no refraction, and no weather color `[decompile]`, `[shader]`.
- **Fourier ocean (`FourierOceanManager`, `Primitive_TppFourierOceanHQ/LQ/Fill`)**: drawn in pass A with depth writes on HQ/LQ and off on Fill `[capture]`. `Initialize` (`0x1406FBB60`) binds six manager textures (CPU-FFT displacement, gradient, whitecap, foam, normal detail, foam 2) and **no scene copy** `[decompile]`. `Primitive_TppFourierOceanHQ` (`0xBA3880D3` / `0x1A96649E`) hard-codes water color `(0.135, 0.195, 0.255)` and sky reflection blending `(0.06, 0.105, 0.195)` to `(0.135, 0.22, 0.28)` scaled by sun luminance, with no cube map and no hemisphere ambient `[shader]`. `UpdateMaterial` (`0x1406FD540`) supplies `ocean::GetDirectionalLightColor` (`WeatherClimateUpdator::Update` `0x1406B96E0`: `GetRawDirectionalLightColor * WeatherDesc[0x241] / π`) `[decompile]`.
- **24-hour ocean and base board (`Primitive_Tpp24hOcean` `0x52398872`/`0x51BA0392`, `Primitive_TppBaseOcean` `0xC15B18F4`/`0x0092C258`)**: 24-hour ocean draws in pass B with scene copy `t1` refraction, base board in pass A `[decompile]`. Both use constant colors (e.g., `(0.26, 0.28, 0.34)`) modulated by `ocean::GetDirectionalLightColor` plus thunder flash (`GetLastThunderPosition`) `[decompile]`, `[shader]`. Neither appears in the eight sampled PC captures; property `guantanamoOcean` (`0x140713600`) marks its origin in Camp Omega `[capture]`, `[inferred]`.

No water surface receives screen-space reflections: `LOCAL_REFLECTION` completes before `PRIMITIVES`, water does not write the G-buffer, and no water shader samples the SSR pyramid `[decompile]`, `[shader]`.

### Sky, clouds, and fog atlas

`SkyDrawer::Update` (`0x1407CB350`) picks `Sky_Draw_Tpp` (`0x1BCEA8E0`) when no baked inscatter texture is bound, `Sky_Draw_TppBaked` (`0x9EC71292`) when baked data is active and fog influence or falloff start is `<= 0.999`, or `Sky_Draw_TppNoSky` (`0x75B74D23`, furthest fog plus `TppTonemap` only) otherwise `[decompile]`, `[shader]`. `TppAtmosphereBakedData` stores 10 half-float RGB entries per time sample (9 SH coefficients plus 1 directional-light color), bilinearly interpolated across an 86,400-second day (`0x1407C3210`, `0x1407C3620`) `[decompile]`. `PRECOMPUTE_SKY` (`Sky_Transmittance`, `Sky_Irradiance*`, `Sky_Inscatter*`) reruns only when Rayleigh, Mie, or ground parameters change `[decompile]`, `[capture]`.

`tpp3dfw_generativeClouds` (`0x22DC672A`, driven by `GenerativeCloudsManagerImpl::Update` at `0x140737D70`) ray-marches low-energy and potential textures inside `ALPHA_MODEL`, taking sun color from `m_localParam[1]` and ambient from `GetLightParamsIntersectOBB` (`+0xC0` only) `[decompile]`, `[shader]`. `tpp3dfw_constant_sky` (`0x5333C257`) renders cylinder and dome cloud layers in `ALPHA_MODEL`, and `Prim_TppSkyCld3*` renders an alternate dome in pass A `[decompile]`, `[shader]`. `VolFog_TppVolFog` (`0x99BEE81F`) evaluates analytic height fog clipped by the rain/sand interrupt map `t0` with no shadow map `[shader]`.

## Screen-space and special effects

| Effect | Producer / entity | Pass | Mechanism and inputs `[shader]`, `[decompile]` | Depth write |
|---|---|---|---|---|
| Heat haze | `HeatHazeBody` | `PRIMITIVES` pass B | `Primitive_TppHeatHaze`: unlit distortion of scene copy (`t2`) by noise and `GBUFFER_NORMAL` (`t1`), half-res depth compare | No |
| Footprints | `TppFootPrintManager` (`0x14073D190`) | Pass B | `Primitive_TppFootPrint`: unlit height texture modulating scene copy (`t2`) with depth-difference test and volfog | No |
| Sand wind | `SandWindBody` | Pass B | `Primitive_TppSandWind` (`0x49CCEBC1`/`0xCC05FAFC`): screen-space sand layer driven by `GBUFFER_NORMAL`/`SPECULAR` (`t2`/`t3`), distortion, noise, sun + hemisphere ambient, `TppTonemap` | No |
| Foot shadows | `HumanFootShadowPrim` | Pass B | `Primitive_TppFootShadow`: unlit vertex-color disc with depth compare (fake contact shadow) | No |
| Fulton wormhole | `WormholeModelShader` (`0x1406C3200`) | `WORMHOLE` (ExtendFx, before `LOCAL_REFLECTION`) | `tpp3dfw_Wormhole*`: albedo, specular from material light direction/color (`GetSunLight`), fire texture, `TppTonemap`, discard | Unknown |
| Fire lights (molotov, flamethrower) | `FireLightsManager` (`0x1406F4160`, 30 primitives) | Pass B | `TppFireLights` (`0xB86A5342`/`0x23FFA1CC`): rebuilds world position from depth (`t9`), reads `GBUFFER_NORMAL` (`t2`) and `GBUFFER_SPECULAR` (`t3.x` material ID); projects triplanar scorch (`blackMask`, skipped if material ID `!= 0`) plus glowing embers (`N·L` × attenuation × animated intensity), fogged | No |
| Fire propagation lights | `FirePropagationLightsManager` (`0x1406F6680`) | Pass B | `TppFirePropagationLights` (`0x7D3C3BA4`/`0x91836C93`): black scorch mask with a 9-coefficient SH lobe (`SHBase0..8`) | No |
| Optical camo | `fox::gr::OpticalCamo` (`0x1401E55B0`) | `OPTICAL_CAMOUFLAGE` (ExtendFx) | `OpticalCamouflage` (`0xEEF05C6E`): unlit bend of half-res scene copy (`t8`) by normal map, alpha discard | Unknown |
| Parasite camo | `OpticalCamouflageObjectParasite` (`0x1407CCCE0`) | `OPTICAL_CAMOUFLAGE` | `OpticalCamouflageParasite` (`0x41A07094`): unlit refraction plus uni-color normal layer | Unknown |
| Skid marks | `SkidmarksBase` → `fox::gr::RawDecal` | Deferred raw decal | `TppSkidmarksDecal`: writes 3 G-buffer targets (albedo, normal, mask); lit by deferred pass | — |
| Active sonar | `ActiveSonarSphere::Emit` | Pass B | `Primitive_TppActiveSonar`: unlit, depth compare | No |
| Throw arc / blast | `ThrowingLocus` (`0x14071ED60`) | Pass B | `Primitive_TppThrowingLine` / `Blast`: unlit vertex color, depth compare | No |
| Cigarette smoke / ember | `CigaretteSmoke` (`0x1407B0050`/`0x14071BC30`) | Pass B (or sub-view) | `Prim_TppCigaretteSmoke` / `Fire`: unlit, soft depth; time-skip hologram is `Draw2D_TppCigaretteSmokeHolo` | No |
| Laser sight / IR beam | `LaserSight` (`0x1407C5030`), `IrSensorLine` (`0x1406C97F0`) | Beam A+B; dot B; IR A | `Primitive_ConstantDualScrl` (2 scrolling layers) and `Primitive_LaserDot` (half-res depth compare); unlit | No |
| Mirrors | `MirrorReflection2` / `3` | Extra view; surface pass A | `Primitive_TppMirrorSurface`: unlit copy of sub-view texture, soft depth | No |
| High-speed dust | `HiSpeedDustActor` | Pass B | `Primitive_TppHighSpeedDust`: sun color + hemisphere ambient, unshadowed | No |
| Thermography | `ThermalReactionObject2` / `NightVision` | `THERMOGRAPHY` (ExtendFx) | `TppThermography*`: unlit flat colors, dither, discard | Yes (Collectible/Grass) |
| Night vision | `NightVisionOperator` | Modifies existing passes | Selects LUT slot 4, TPP tonemap slot 1, exposure ratio `0.7`, raises fog lower bound, enables thermography | — |

## Open questions

- Which values of `EffectSetting+0x1C` correspond to each in-game Effects quality option (only `2` is directly traced) `[decompile]`.
- The complete shader index tables inside `OldVersionMaterialNode` (`0x141B50E00`) and `ScrollAnimationMaterial` (`0x141B523C0`), and how their `0x40` material flag maps to primitive bits `[decompile]`.
- What consumer reads particle shader output `o1` (`outColorSub`) when half-resolution shrink is disabled `[shader]`, `[capture]`.
- Whether `Primitive_TppFxSpecLight` (pool slot 28) is referenced anywhere outside direct calls `[decompile]`.
- The meaning of the second index ("division ratio") inside `TppAtmosphereBakedData` (`0x1407C3210`, `0x1407C3620`) `[decompile]`.
- Depth-write render states for effects that did not run in the sampled captures (`OpticalCamouflage`, `Wormhole`, `24hOcean`, `Marsh`, `SkyClouds3`) `[capture]`.
- Exact caller path for `GenerativeCloudsManagerImpl::SetCloudCover` (`0x140737B90`) and the names behind generative-cloud material parameter hashes (`0x9425AAA5`, `0x88881EEA`, etc.) `[decompile]`.
