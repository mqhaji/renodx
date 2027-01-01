# Post-processing and UI

This note documents how unmodified retail build 1.0.15.4 of *Metal Gear Solid V: The Phantom Pain* executes post-processing, motion vector generation, color grading, `FXAA`, `Draw2D` overlays, damage filters, and final display output. It covers `StartPostFilter`, the motion-vector passes and 8-bit encoding, the bloom and lens-flare chain, the four depth-of-field paths, motion-blur tiles and blur, LUT blending, the late `Tonemap` versus `ColorCorrection` (and `_1DLUT`) shaders, `Draw2D` routing across UI/fades/camera filters/rain-occlusion utilities, the UI shader table, `DamageDirection2`, and `GammaControl`. Every virtual address assumes image base `0x140000000` (`RVA = VA - 0x140000000`); PE timestamp `0x6A4CB898`, image size `0xA01D000`.

Evidence tags: `[decompile]` retail decompilation or exe disassembly/bytes (dev symbols used only for names); `[shader]` shader assembly, decompiled HLSL, or constant-buffer reflection; `[capture]` frame captures or draw censuses of the unmodified game (noted where a 9-state draw-inventory run supplements the 12 unmodified RenderDoc exports); `[game files]` shader catalog entries; `[inferred]` reasoning from the tagged evidence, not directly observed.

## Post-processing entry (`StartPostFilter`) and frame order

Post-processing begins inside `fox::gr::dg::DgDx11::StartPostFilter` (`0x1402C2D90`, 125 bytes, vtable slot `136`, called solely through the `PluginPostFilter` first-slot stub at `0x1401E6290`) `[decompile]`. `StartPostFilter` executes once per main-view build (no secondary view runs `POSTFILTER`) immediately after the last transparent-effect list closes and before any post-processing command list opens `[decompile]`, `[capture]`. Its counterpart `DgDx11::EndPostFilter` (`0x1402C2AB0`, 183 bytes) returns without drawing unless byte `Dg+0x1FC == 1` `[decompile]`.

In 355 main-view scenes across 353 captures carrying plugin marks, the first `POSTFILTER` event always opens a new command list `[capture]`. Before the first bloom reduction, that list executes three clears, the exposure meter (`CopyRenderBuffer` `0x83272BCB`, `Tonemap_Lum_Lacc` `0x96BE4659`, and `blur_box2D` `0x6966F759`), and one `CopyResource` `[capture]`. The exposure copy reads the diffuse light buffer (`0x9C90786CCCFD`, `RGBA16F`) rather than the scene color image (on startup/empty screens, `Tonemap_Lum` `0xC8D4CFF3` reads the exposure source image `0x80726D23BE27`) `[capture]`, `[decompile]`. Nothing between the exposure copy and the first bloom reduction writes scene color (`0x90EBFD910903`), G-buffer depth (`0x5DD84A404FCB`, read-only alias `0xC6E18E65591F`), forward depth-stencil (`0x242B94EBC2F5`), or either velocity image `[capture]`.

Exposure itself is computed on the CPU by `Viewport::GetExposureParam` (`0x1401BA450`), which interpolates a three-point curve from the view; the `.z` component of `cb2` `m_exposure` (offset `368`, slot `23`) is the multiplier shaders apply `[decompile]`, `[shader]`.

In a complete unmodified 4K capture (267 draws from the first bloom reduction to `Present`), the post-processing skeleton executes in this order `[capture]`:

1. Exposure meter (`CopyRenderBuffer` `0x83272BCB`, `Tonemap_Lum_Lacc` `0x96BE4659`, `blur_box2D` `0x6966F759`) `[capture]`.
2. Bloom and fullscreen lens flares (10 draws) `[capture]`.
3. Depth of field (199 draws on the scatter path) `[capture]`.
4. Half-size flare/droplet layer composition (`CopyRenderBuffer` `0x83272BCB`, 1 draw) `[capture]`.
5. Motion-blur velocity tiles (6 draws) `[capture]`.
6. Motion blur (5 draws) `[capture]`.
7. Color-grading LUT generation (`ColorCorrection_BlndLut_*`, 1 draw into `256×16`) `[capture]`.
8. Late `Tonemap` (`0xE04D1471`, 1 draw) `[capture]`.
9. `FXAA` (`0x900968FF`, 1 draw) `[capture]`.
10. `OVERLAY_MODEL` (`tpp3dfw_TargetMaker` `0xDE539683`, when marked targets exist) and `PRIMITIVES_UNFILTERED` `[capture]`, `[decompile]`.
11. `DRAW2D` and `DRAW2D_FRONTMOST` (UI, subtitles, menus, camera filters, fades, watermark) `[capture]`, `[decompile]`.
12. `GammaControl` (`0x1FF96E86`, 1 draw into the swap chain back buffer), followed directly by `Present` `[capture]`.

## Motion-vector passes and 8-bit encoding

Motion vectors are generated during `DEFERRED > GEOMETRY_PASS`, lists before `StartPostFilter` `[capture]`, `[decompile]`. `fox::gr::PluginDeferredGeometry::PostExec` (`0x1401C54D0`) returns before `"MakeVelocityBuffer"` unless bit `0` of the first word of the build's frame flags (`*(render + 0xD0)`) is set `[decompile]`. Across all 115,941 retail decompiled functions, `PluginMotionBlur::InitRender` (`0x1401E2D80`) is the sole writer of bit `0`, and `PluginDeferredGeometry::PostExec` is its sole reader (`PluginDeferredRendering::PreExec` and `PluginRawDecal::MainExec` use the second word) `[decompile]`.

The camera-velocity pass uses `DgDx11::StartScreenSpaceVelocity` (`0x1402C0E90`), `DrawScreenSpaceVelocity` (`0x1402BF580`, 60 bytes), and `EndScreenSpaceVelocity` (`0x1402BF7A0`, 183 bytes) `[decompile]`. Two motion targets are produced `[decompile]`, `[shader]`:

- **Object motion (`0xFE772C3902FD`, `GBUFFER_MATERIAL`)**: written by `GBufferVelocity_ps` (`0x9815404F`) and `GBufferMaskedVelocity_ps` (`0x58C10658`) for moving geometry `[shader]`, `[capture]`. `R` holds the moving-object mask (`1.0` on moving objects, `0.0` elsewhere) `[shader]`.
- **Combined camera + object motion (`0x803A4617E25D`)**: written by `MotionBlurCameraVelocity_ps` (`0xA13321B6`, VS `0x4B290340`) `[shader]`, `[capture]`. It samples G-buffer depth (`t2`, point clamp) and object motion (`t3`, linear clamp), reconstructs view-space position using `m_projectionParam` and `m_cameraCenterOffset.xy`, transforms to the previous frame via `m_shadowProjection2` and `m_view` (`cb2`), computes `clip_motion = v1.zw - previous.xy / previous.z`, and blends camera motion with object motion using `object_motion.r` `[shader]`.

In unmodified retail rendering, both targets store motion (`current - previous` position, Y down) in channels `B` and `A`, clamping magnitude to `64` render pixels and mapping `-64..+64` pixels linearly to `0..1` (`motion_uv = clamp(delta_pixels / 64.0, -1, 1) * 0.5 + 0.5`) `[shader]`. Channels `G` stays `0` `[shader]`. The unmodified targets use 8-bit/UNORM-quantized precision, which limits small sub-pixel displacements `[shader]`.

Note on depth after velocity: across all captures, G-buffer depth (`0x5DD84A404FCB`) receives no writes after the velocity draw, while the forward depth-stencil buffer (`0x242B94EBC2F5`) receives 17 depth writes at the Afghanistan hillside to 617 at Mother Base 2:00 am (forward models, Fourier ocean, and opaque lit particles) `[capture]`.

## Bloom and fullscreen lens-flare chain

The bloom and fullscreen lens-flare chain executes 10 draws along path RVA `0x30C8A0` (all blending off except `SSLensFlarePass2`, which uses additive `(SrcAlpha, One; Zero, One)`) `[capture]`:

| Step | Work | VS hash (`source`) | PS hash (`source`) | Working target |
|---|---|---|---|---|
| 1 | Reduce scene color (`4×`) | `0x3A6BE8C9` (`CopyReductionX4_vs`) | `0x72C1D157` (`CopyReductionX4_ps`) | `960×540` (at 4K) |
| 2 | Reduce into fixed `246×138` grid | `0x3A6BE8C9` (`CopyReductionX4_vs`) | `0x72C1D157` (`CopyReductionX4_ps`) | `960×540` buffer |
| 3 | Extract bright regions | `0x5B70005E` (`TonemapBrightpass_vs`) | `0x463195C2` (`TonemapBrightpass_ps`) | `960×540` |
| 4 | Fullscreen flare pass 1 | `0x80D98A42` (`SSLensFlarePass1_vs`) | `0x1AC1A5EF` (`SSLensFlarePass1_ps`) | `960×540` |
| 5 | Fullscreen flare pass 2 (additive) | `0x2BB2A303` (`SSLensFlarePass2_vs`) | `0x265053A6` (`SSLensFlarePass2_ps`) | `960×540` |
| 6–9 | Four Kawase blur passes (ping-pong) | `0xF2C825BA` (`blur_kawase_vs`) | `0x9BE51873` (`blur_kawase_ps`) | `960×540` |
| 10 | Copy cropped bloom result | `0x29E24855` (`CopyRenderBuffer_vs`) | `0x83272BCB` (`CopyRenderBuffer_ps`) | `960×540` (`0x2B60105D25B4`) |

The working textures correspond to `BLOOM_TEXTURE_LINEAR` (`0x291B12D22FD6`, `_SRGB` `0xE72182C2F7FC`), the second bloom/DoF control buffer (`0x95727B067FAB`, `_SRGB` `0x084C86FE904E`), and the final bloom target (`0x2B60105D25B4`) `[decompile]`, `[capture]`. Additional catalog blur variants (`blur_box2D` `0x6966F759`, `blur_Gaussian1D_X/Y` `0x7B69DE2B`/`0xE135BBD1`, `blur_kawase_add` `0x42EB1CFE`, `blur_kawase_copy` `0x899BCE8E`) are shared utilities outside this fixed 10-draw sequence `[game files]`.

The fullscreen lens-flare pair (`SSLensFlare.shdr`, `0x1AC1A5EF` and `0x265053A6`) executes when bloom is enabled and `camera+0x190 > 0` (`0x14030C8A0`) `[decompile]`:

- `SSLensFlarePass1` (`0x1AC1A5EF`): masks the `246×138` bright-pass image to an annular ring (`inner = d^4`, `outer = 1 - d^8`, edge mask `1 - saturate(|offset| * normalizeScale * 32 - 31)`) around `m_localParam[0].xy`, shifts R/G/B radially (`0.94`, `1.00`, `1.05`), and clamps the output to `[0, 1]` `[shader]`.
- `SSLensFlarePass2` (`0x265053A6`): samples five scaled or inverted copies of pass 1 through the flare center (`+1/0.16`, `-1/0.26`, `-1/0.67`, `-1/1.11`, `-1/1.43`) with hardcoded RGB tints (`(0.5, 0.3, 0.4)`, `(0.1, 0.4, 0.7)`, `(0.1, 0.2, 0.2)`, `(0.3, 0.1, 0.1)`, `(0.2, 0.2, 0.08)`), scales by `m_localParam[2].xyz`, clamps to `[0, 1]`, and adds them into the bloom buffer before the four Kawase blurs `[shader]`.

## Depth of field (four paths)

`fox::gr::PluginDepthOfField::MainExec` (`0x1401DD1F0`; effect object at `+0x68`) dispatches through four branches in `DepthOfFieldDx11::Draw` (`0x1402F1780`), using `DgResources::SetRenderArea` (`0x1402F64A0`) and `DepthOfFieldDx11::DrawSpriteSub` (`0x1402F5D70`, RVA `0x2F3220`) `[decompile]`. The executable embeds three scatter constants: near radius cap `6.0` (`0x20AAE50`), scatter blur scale `0.85` (`0x211E04C`), and reciprocal reference width `1/1920` (`0x211E048`) `[decompile]`.

### Captured scatter path (199 draws at 4K)

| Step | Draws | Work | VS / PS hashes (`source`) | Target resolution | Blend |
|---|---|---|---|---|---|
| 1 | 1 | Prepare near/far DoF color and masks (3 MRT) | `0x5473AD7A` / `0xFE1DC3F8` (`DOF_ScatterBakeFirst`) | `1920×1080` | Off |
| 2–4 | 3 | Downsample color and masks (3 MRT each) | `0x8E54743F` / `0x490E22EB` (`DOF_ScatterBakeSecond`) | `960×540`, `480×270`, `240×135` | Off |
| 5–7 | 9 / 17 / 68 (94) | Draw bokeh sprites (near pass) | `0x68815B44` / `0xD05F5ABC` (`DOF_ScatterSprite`) | `240×135`, `480×270`, `960×540` | `(One, One; One, One)` |
| 8–10 | 3 | Gather reduced DoF | `0x77924780` / `0xE26983EE` (`DOF_ScatterGather1`) | `480×270`, `240×135`, `480×270` | Off |
| 11 | 1 | Compose near DoF | `0x0DB30C1D` / `0xE2D609B1` (`DOF_ScatterCompositeNear`) | `1920×1080` | Off |
| 12–14 | 9 / 17 / 68 (94) | Draw bokeh sprites (far pass) | `0x68815B44` / `0xD05F5ABC` (`DOF_ScatterSprite`) | `240×135`, `480×270`, `960×540` | `(One, One; One, One)` |
| 15 | 1 | Compose far DoF | `0x68073721` / `0x7C017264` (`DOF_ScatterCompositeFar`) | `1920×1080` | `(InvDestAlpha, One; One, One)` |
| 16 | 1 | Copy DoF scene/intermediate | `0x29E24855` / `0x83272BCB` (`CopyRenderBuffer`) | `3840×2160` | Off |
| 17 | 1 | Compose final DoF | `0xD13AA25C` / `0xFC5542BB` (`DOF_ScatterCompositeFinal`) | `3840×2160` | Off |

### All four DoF branches (settled from retail decompile &amp; shader ASMs)

`PluginDepthOfField::MainExec` (`0x1401DD1F0`) fills `parameters[0..8]` at `plugin+0x70`: `[0]` = `coc_scale` (1280-wide px), `[1]` = `focus_z`, `[3..4]` = `camera+0x138/0x13c` (simplified near start &amp; range), `[5..6]` = `max_near/max_far` (`g_nearCocLimitSize` / `g_farCocLimitSize` = `255.0` at `0x1429E538C/90`, clamped to `3.0/10.0` at `0x1429E5394/98` when `QualityType == 1`, or `1000.0` when `isIgnoreDofCameraSetting` sets `plugin+0xa0`), `[8]` = `flags`. Retail adaptive aperture keys (`QualityType == 1`) are `360→2.5`, `300→25.0`, `33→15.0`, `21→3.0` (`0x1429E539C..B8`). `MainExec` always writes bits `0|1` together (`camera+0x100 & 0x40`), so `0x1` and `0x2` require an alternate flag writer `[decompile]`, `[shader]`:

| `flags & 0x1B` | Dispatcher path (`0x1402F1780`) | Reachable from `MainExec`? | CoC formula &amp; shaders |
|---|---|---|---|
| `0x08` | Full Scatter (`0x1402F3220`) | Yes (`g_enableScatterDof` or `cam+0x100` bit 8) | Thin-lens `((z - focus_z) / z) * coc_scale`, peak clamp `32.0` (`0x142106D40`). Uses the 199-draw `DOF_Scatter*` chain above. |
| `0x18` | Limited Scatter (`0x1402F3220`) | Yes (`QualityType == 1`, no scatter override) | Same scatter shaders, CoC clamped to `3/10`, adaptive aperture curve, peak clamp `0`. |
| `0x00` | Gather (`0x1402F19E0 → 0x1402F1850`) | Yes (`QualityType != 1`, no scatter, bit 6 clear) | `DepthOfFieldBlurRatio` (`0x5EC078C1`): `(z - focus_z) / z`, mapped by `CalcBlendParameter` (`0x1402F1560`), blended via `DOF_0_ImageBlend` (`0xFEAA226C`). |
| `0x01` | Gather no-front-bokeh (`0x1402F19E0 → 0x1402F1850`) | No (needs bit 0 without bit 1) | Skips near blur in `0x1402F19E0`; blends via `DOF_0_ImageBlend_NoFrontBokeh` (`0x8CF2B325`). |
| `0x03` | Combined (`0x1402F5740 → 0x1402F19E0 → 0x1402F2FF0`) | Yes (`QualityType != 1`, no scatter, `cam+0x100` bit 6) | Near blur via `DOF_OnlyNear_CoCInitialization` (`0x0696F0F9`): `1 - saturate((z - params[3]) / params[4])`; far via Gather; blended with `DOF_0_OnlyNear_ImageBlend` (`0x6D728961`). |
| `0x02` | Simplified near-only (`0x1402F5740 → 0x1402F55A0`) | No (needs bit 1 without bit 0) | `Simplified_DoF` (`DOF_OnlyNear_*` 5 PS/VS pairs) blended via `DOF_OnlyNear_Composition` (`0xE9E2D20F`). |

The shipped `Fox/Scripts/Gr/gr_init_dx11.lua` `PluginDof` table sets Extra High to `EnableFilter=1, QualityType=1`. Off and Low set `EnableFilter=0`. High and the other named rows set `EnableFilter=1, QualityType=0`. `GraphicsSettingDesc+0x70` is the deserialized `quality_setting.postprocess` key, and `DOFFilterSettings::AbstractSettingCall` (`0x1401DCDE0`) selects the `PluginDof` row from that field. The Post Processing menu values are Off, Low, High and Extra High. `[game files]`, `[decompile]`

Under RenoDX **Enhanced DoF** (`FxDepthOfFieldType = 1`), `resolution::HookDofMainExec` temporarily promotes `g_DOFSettings.EnableFilter` (`0x142B74F6C`) and `g_DOFSettings.QualityType` (`0x142B74F70`) to `1` while leaving `g_enableScatterDof` (`0x142B74EF0`) and `g_DOFSettings.UserEnable` (`0x142B74F74`) untouched, so the look stays Vanilla Extra High even if Post Processing is lower, while gameplay DoF Off is respected. `enhanced.hpp` bypasses only scatter draws and authors that look on D3D12: Limited Scatter in gameplay, Full Scatter when a cutscene or camera sets the scatter override. High-preset gather and simplified-near are not Enhanced paths. Limited Scatter leaves decoded RGB unchanged; Full Scatter rebuilds HDR from scene alpha with peak `32`. Bokeh uses Vanilla scatter energy `1 / (pi * r^2 * 0.93)` over a circular disc of each source CoC. (`DOF_0_DebugImageBlend` `0x63C7B1A9` is created at `DgResources+0x1c` but never bound.) `[decompile]`, `[shader]`, `[game files]`

After DoF, the `DRAW2D_SHRINK` half-size child layer (which also carries lens rain droplets `Primitive_TppDroplets` `0x9DCDE1E2` and sprite lens flares such as `Draw2D_TppLensFlare` `0x93A0C8D8`) composites into the scene via `CopyRenderBuffer` (`0x83272BCB`) with blend `(One, SrcAlpha; Zero, SrcAlpha)` `[decompile]`, `[capture]`.

### Sprite lens flares (`DRAW2D_SHRINK`)

Five reconstructed `tpp/shader/Draw2D_TppLensFlare*.shdr` shaders draw screen-aligned lens-flare sprites and washes into the half-resolution gamma-encoded `SHRINK_HALF` layer before its post-DoF composite via `CopyRenderBuffer` (`0x83272BCB`) with blend `(One, SrcAlpha; Zero, SrcAlpha)` `[shader]`, `[capture]`:

- `Draw2D_TppLensFlare` (`0x93A0C8D8`): draws circle, ring, or streak quads along a light's screen axis with optional polar circle UV mapping (`inCircleShapeFlag` set when `inPosition.z < 0`, `circleUV` from quantized scale and rotation) and 5-tap G-buffer depth occlusion (`NDepthShieldAlpha` at offsets `(0, 0)`, `(-1.5, -4)`, `(4, -1.5)`, `(-4, 1.5)`, `(1.5, 4)` around per-vertex `inZTestParam.xy`, softened via `1 - (1 - a)^2`) `[shader]`. Because each quad carries its own `inLightDepth` and `inZTestParam`, this family serves both the sun and local or scripted lights such as spotlights, searchlights, and cutscenes `[shader]`, `[inferred]`.
- `Draw2D_TppLensFlareArcAlpha`: extends `Draw2D_TppLensFlare` by masking the sprite by polar angle (`atan2`, `fieldValue`, `fadeRate`, `baseAngle`) to draw partial circular halo or rainbow arcs around bright lights `[shader]`.
- `Draw2D_TppLensFlareShapeMsk`: extends `Draw2D_TppLensFlare` with a rotated screen-space mask texture (`inMaskTexture`) that clips off-axis ghost discs to imitate lens-barrel vignetting `[shader]`.
- `Draw2D_TppLensFlareField` and `Draw2D_TppLensFlareAsyField`: draw full or regional square and circular radial veiling-glare washes with four piecewise falloff curves (`LINEAR`, `COS`, `SUDDEN`, `BOWL`); `AsyField` contains a retail bug where two vertical `rateY` branches test `absRadialUV.x` instead of `absRadialUV.y` `[shader]`.

## Motion-blur tiles and blur

The active motion-blur path (RVA `0x2C3D40`) executes 6 tile-reduction draws followed by 5 blur/copy draws `[capture]`:

| Chain | Step | Draws | VS / PS hashes (`source`) | Target resolution |
|---|---|---|---|---|
| Tiles | 1–5 | 5 | `0xC975E1FA` / `0x260C371F` (`MotionBlurTile`) | `1920×1080` → `960×540` → `480×270` → `240×135` → `120×68` |
| Tiles | 6 | 1 | `0xE25A0CCB` / `0xF05DCBFD` (`MotionBlurTileNeighbour`) | `120×68` (3×3 neighborhood dilation) |
| Blur | 1 | 1 | `0x444C96F6` / `0x512E2B48` (`MotionBlurBakeVelocityDepth`) | `1920×1080` (packs velocity and depth) |
| Blur | 2 | 1 | `0x29E24855` / `0x83272BCB` (`CopyRenderBuffer`) | `1920×1080` |
| Blur | 3–4 | 2 | `0x35C0C8E0` / `0xBFC7D3C2` (`MotionBlurMcGuire`) | `1920×1080` ping-pong |
| Blur | 5 | 1 | `0x29E24855` / `0x83272BCB` (`CopyRenderBuffer`) | `3840×2160` |

Five older/unused motion-blur shader pairs remain in the catalog (`MotionBlur` `0x8E4C0D14`, `MotionBlurDilateVelocity_X` `0x2D55A3D6`, `_X0` `0xA5533C98`, `_Y` `0xA5DCBA5B`, `MotionBlurLengthVelocity` `0x018DE9F4`) and do not run on the captured path `[game files]`, `[capture]`.

## Color-grading LUT blending

`COLOR_CORRECTION` (RVA `0x1CFDA0`) builds a `256×16` unwrapped 3D LUT texture (`0x49478BB4864F`, second LUT `0x56D9DC1D8044`, 16 texels per side) `[decompile]`, `[capture]`. The capture observed `ColorCorrection_BlndLut_Tex_Tex` (`0xCA7F0E3D`, VS `0xCC59B38E`), and gameplay captures also observed `ColorCorrection_BlndLut_Tex_Gen` (`0x637BB745`) `[capture]`. The full catalog includes seven LUT-building and direct-grade shaders `[game files]`:

- `ColorCorrection_BlndLut_Tex_Tex` (`0xCA7F0E3D` / VS `0xCC59B38E`) `[capture]`
- `ColorCorrection_BlndLut_Tex_Gen` (`0x637BB745` / VS `0x3AF34188`) `[capture]`
- `ColorCorrection_BlndLut_Gen_Gen` (`0x3BCB1620` / VS `0x17B92D0C`) `[game files]`
- `ColorCorrection_BlndLut_Add_T_G` (`0x5E320D1D` / VS `0xDAF45550`) `[game files]`
- `ColorCorrection_BlndLut_Add_T_T` (`0x244877AB` / VS `0x85880E56`) `[game files]`
- `ColorCorrection_DrawLut_Gen` (`0x5A8584C0` / VS `0x3D2F7F05`) `[game files]`
- `ColorCorrection_DrawLut_Tex` (`0xDAA0FD48` / VS `0xBA81C724`) `[game files]`
- `ColorCorrection` (`0xF50444CF` / VS `0x2A34D444`) and `ColorCorrection_1DLUT` (`0xE9FA14C5` / VS `0x5D9CE3A1`) `[game files]`

Night vision (`NightVisionOperator`) selects LUT slot 4, TPP tonemap slot 1, exposure ratio `0.7`, and enables thermography `[decompile]`. Low-health, out-of-mission-area, and sprint color tints also drive LUT blends inside `COLOR_CORRECTION` `[decompile]`.

## Late `Tonemap`, `Tonemap_1DLUT`, `ColorCorrection`, and `FXAA`

Despite its name, MGSV applies its filmic tone curve earlier during deferred composition (`DeferredRenderingFilmic` `0x410AE8C5`, `DeferredRenderingFilmic_VolFog` `0xC973024D`, `DR_TonemapRainFilter` `0xBDE1F4CD`, `_NoIR` `0x6E29F0AB`, `DR_VolFog_TppTonemap` `0x2EA8F13F`, `_MD` `0x59B44963`) `[shader]`. The late `Tonemap` pass (`0xE04D1471`, VS `0xA373FE03`, RVA `0x2C2AB0`) is the **bloom-combine and LUT color-grading** pass `[shader]`, `[capture]`:

- `Tonemap_ps` (`0xE04D1471`): samples scene color (`t0`, sRGB-encoded, point wrap), bloom (`t7`, linear clamp at `uv + 2 * m_renderBuffer.zw`), and the `256×16` 3D LUT (`t6`, linear clamp) `[shader]`. It approximates linear light as `scene * scene`, blends `lerp(scene, 1.0, min(0.5, bloom))`, encodes for the LUT, samples the LUT, and writes `o0.a = dot(output.rgb, float3(0.299, 0.587, 0.114))` as luma input for `FXAA` `[shader]`.
- `Tonemap_1DLUT_ps` (`0xC0C26E46`, VS `0xA837519B`): an alternate late-filter selector handle (the native selector holds four handles; full handle-to-bytecode mapping is open) `[decompile]`, `[shader]`. It reads `t0` scene, `t7` bloom (clamped to `0.5`, combined as `(scene + bloom) - scene * bloom`), converts back with `rsqrt(max(scene, 0.5/256.0))`, multiplies by `g_psMaterial.m_materials[0].xyz` and a 3×3 color matrix stored inside `g_psScene.m_shadowProjection`, samples three 1D curves from the 128-texel-wide `t6` LUT (`u * 127/128 + 0.5/128`), and outputs luma in `o0.a` `[shader]`.
- `ColorCorrection_ps` (`0xF50444CF`) and `ColorCorrection_1DLUT_ps` (`0xE9FA14C5`) are direct grade variants in the catalog whose exact branch selection against the four late-filter handles remains unmapped `[game files]`, `[decompile]`.

`PluginFxaa::MainExec` (`0x1402155A0`, RVA `0x30E040`) runs `Fxaa` (`0x900968FF`, VS `0x51F37030`) with blending off, applying anti-aliasing to the primary color target `[decompile]`, `[capture]`. `Fxaa` unconditionally writes `o0.w = 0.0` `[shader]`. (Film grain is applied in `GammaControl`, not `FXAA`.)

## `Draw2D` routing and the UI draw list

### Priority sorting, screen fades, and packed-data draws

`Draw2DRenderer::DrawObject` (`0x1402E6BE0`) walks runtime group lists and a command stream that swaps materials, images, targets, and callbacks `[decompile]`. `SceneObjectList::AddObject` (`0x1401B4C50`) maintains objects sorted by ascending integer priority at object `+0x28`, where the `Draw2D` constructor (`0x1401BFC10`) writes the descriptor's priority `[decompile]`.

Different subsystems submit through `Draw2D` with distinct priority ranges `[decompile]`:

- **Camera and screen filters**: priorities `0–10` (for example Phantom Cigar hologram `0`, `MuddledFilter` `2`, `CameraWaterDrops`/`BloodDrops` `3`, `DamageDirection` `6`, `PictureFilter`/`InterlaceFilter` `7`, `FobEncFilter` `8`, `EyelidFilter` `9`, `EyestrainFilter` `10`) `[decompile]`.
- **UI models (`fox::ui::Model`)**: data-driven priority byte at `+0x49` (and `+0xF0` for `CreatePacketBufferForBackBuffer` at `0x141DC1800`; setup at `0x141DC15E0`) `[decompile]`.
- **Video playback (`Draw2D_TppVideoNV12`)**: priority `0x91` `[decompile]`.
- **Loading indicator, splash, boot icon**: priorities `0xFC` and `0xFF` at some call sites (`LoadIndicatorImpl::InitializeDraw`, `SplashScreenImpl`, `UiUseGr::CallBootIconPacket`) `[decompile]`.
- **Watermark**: runs in `DRAW2D_FRONTMOST` after `DRAW2D` (`WatermarkJob::initDraw2d`) `[decompile]`.
- **Screen fade (`fox::gk::FadeIo`)**: singleton at `0x142BA33A0` (`GetInstance` `0x140458570`), owning a plain `Draw2D` object pointer at `+0x38` (verified via `FadeIo::~FadeIo` `0x140457A00`) `[decompile]`. Because it uses the plain `Draw2D_vs`/`Draw2D_ps` shaders, only comparing the active object passed to `Draw2DRenderer::DrawObject` separates screen fades from UI quads `[decompile]`.
- **Rain occlusion depth capture**: `TppRainFilterDepthCapture` (`tpp::ef::ShaderPoolManager` slot `47`) runs as a separate top-down 512×512 shelter depth capture outside post-FXAA `DRAW2D` `[decompile]`.
- **Packed material data utilities**: four `Draw2D` shaders (`Draw2D_BlendNormal` `0x868EF4D0`, `_ln` `0xA27CCEAC`, `Draw2D_EncodeNormal` `0xDFFD48F9`, `Draw2D_BlendRoughness` `0x764177CE`) write packed material textures rather than screen color or UI `[game files]`, `[decompile]`.

### UI shader table

The `_BL`, `_ADD`, and `_MUL` suffixes on `Draw2D_Ui*` shaders describe **internal layer blending** between the base and layer textures inside the shader, not fixed-function framebuffer blend states (`Draw2D_Ui2_MUL` and `Draw2D_Ui2_ADD` differ only in how `r2` combines with `r1`, and `Draw2D_Ui2_BL` draws with both alpha-over and additive framebuffer blends in the same frame) `[shader]`, `[capture]`. All `Draw2D_Ui*` shaders clamp output to `[0, 1]` and multiply by vertex color (straight alpha); `Draw2D_ps` outputs straight alpha `max(texture, color1) * color0` across all four channels `[shader]`.

| Group | Pixel shader (hash) | Vertex shader | List / priority | Framebuffer blend observed | Seen |
|---|---|---|---|---|---|
| HUD text, icons, glyphs | `Draw2D_ps` (`0xEF836D9D`) | `Draw2D_vs` (`0x85B2DC6B`) | `DRAW2D`, UI byte | Alpha over (`SrcAlpha, InvSrcAlpha; Zero, SrcAlpha`), additive (`SrcAlpha, One; Zero, One`), color-less stencil writer | Yes `[capture]` |
| HUD panels, frames, world markers, weapon panel | `Draw2D_Ui2_BL_ps` (`0x2DD30911`) | `Draw2D_Ui2_BL_vs` (`0xE604B48A`) | `DRAW2D` | Alpha over, additive; 3 stencil-tested (`Equal 1`) per gameplay frame | Yes `[capture]` |
| iDroid screen-centered blend and multiply | `Draw2D_Ui2_BL_CenteringScreen_ps` (`0xC744642E`), `Draw2D_Ui2_MUL_ps` (`0xB5E6D1A1`) | `0x972C52D2`, `0xB6A05DF0` | `DRAW2D` | Alpha over or additive (no multiply OM blend observed) | Yes (iDroid inventory) `[capture]` |
| Other `Draw2D_Ui2` variants | `Draw2D_Ui2` (`0x5B5A514A`), `_ADD` (`0x66D52271`), `_NoBase` (`0xC73DA4D4`), `_LOD_*` (`0xDB77BD24`, `0x863C9C80`, `0x0BD525D3`, `0x6546B4BB`, `0x7472ACC6`, `0x2ED8B41A`, `0x74BC835E`, `0xEDF67196`, `0x368AB8D9`, `0xA8FA8C9A`, `0x7CDF0FF7`) | Matching `Draw2D_Ui2*_vs` | `DRAW2D` | Unobserved; same OM modes expected `[inferred]` | No `[capture]` |
| `Draw2D_Ui` (v1) variants | `Draw2D_Ui` (`0x40CF1412`), `_BL` (`0xF3069A27`), `_ADD` (`0x97EEADA8`), `_MUL` (`0x9480311A`) | `0xC3DCBEBD`, `0x62C46DB8`, `0xE5F60369`, `0xE0339C8B` | `DRAW2D` | Unobserved | No `[capture]` |
| Target markers (3D outline through cover) | `tpp3dfw_TargetMaker_ps` (`0xDE539683`) | `tpp3dfw_TargetMaker_vs` (`0x3D3E9DE2`) | `OVERLAY_MODEL` (own list before 2D) | Alpha over; reads G-buffer depth (`t2`) only | Yes (Fulton, hillside) `[capture]` |
| Subtitles | `Draw2D_Border_ps` (`0x12E6D405`) | `Draw2D_Border_vs` (`0xDE858E76` `[inferred]`) | `DRAW2D` | Unobserved | No `[capture]` |
| iDroid map | `Draw2D_TppMap` (`0x65F90265`), `_Screen` (`0x21B5F2B8`), `TppMapPar` (`0x92A65803`), `_Screen` (`0x3D6086F4`) | `0xF8384993`, `0x97E04BB7`, `0x303D8332`, `0xD0E24F0F` | `DRAW2D` | Unobserved (reads height/color tables, no scene) | No `[capture]` |
| Video playback | `Draw2D_TppVideoNV12` (`0x2B605480`) | `0xC9B7204D` | `DRAW2D`, `0x91` | Unobserved | No `[capture]` |
| Phantom Cigar hologram | `Draw2D_TppCigaretteSmokeHolo` (`0x196A3693`) | `0xA4AAD943` | `DRAW2D`, `0` | Unobserved (samples separate view + depth) | No `[capture]` |
| Lens drop filters | `TppCameraWaterDrops` (`0x62489FB0`), `TppCameraBloodDrops` (`0xDDEEB27F`) | `0xEDFE9EC1`, `0x657C6276` | `DRAW2D`, `3` | Unobserved (refract `inScreenTexture`) | No `[capture]` |
| Distortion and blur filters | `TppRadialBlur` (`0x6E6D8DFC`), `HueRadialBlur` (`0x7687A9B5`), `ExplosionBlur` (`0x559B69D0`), `GrenadeShock` (`0x905655EF`), `HighSpeed2_blur` (`0x26A2940F`), `_blurNE` (`0x9696D74D`), `FocusBokeh_*` (`0xBDF9C8A9`, `0xA011AEF9`, `0x18948E3B`, `0x66FF910B`), `DirDisp` (`0x68614030`), `_CA` (`0xCF80B502`), `TPPSprintCameraBlur` (`0x1324EE48`), `FobWormholeFilter` (`0x31573211`) | Matching `Draw2D_Tpp*_vs` | `DRAW2D`, `2–6` or data | Unobserved (sample scene image) | No `[capture]` |
| Damage direction | `TppDamageDirection2` (`0xDC6A5DF6`), `TppDamageDirection` (`0xDF4A0F02`) | `0x543DD7F9`, `0xA4886E1D` | `DRAW2D`, `6` | Unobserved (displaces screen sample) | No `[capture]` |
| Full-screen tints / noise | `TppEyelidFilter` (`0x1D37C235`, `9`), `EyestrainFilter` (`0x89E237A3`, `10`), `MuddledFilter` (`0xFA995204`, `2`), `MuddledFilter2` (`0x331687AE`), `NoiseFilter` (`0x0B0C8E96`), `PictureFilter` (`0x9EE9DCEC`, `7`), `InterlaceFilter` (`0x77D2E70F`, `7`), `FobEncFilter` (`0xC8A2BE73`, `8`), `BrainFilter` (`0xEE918B8C`) | Matching | `DRAW2D` | Unobserved | No `[capture]` |
| First-person lens reflection | `Draw2D_TppFpvLensRflCubeMap` (`0xAE1F7B09`) | `0x37E48794` | `DRAW2D` `[inferred]` | Unobserved | No `[capture]` |

`Draw2D_Ui2_BL_CenteringScreen_ps` and `Draw2D_Ui2_MUL_ps` were both observed executing inside the iDroid in the 9-state draw-inventory run. `[capture]`

### Post-FXAA output-merger state, stencil clipping, and alpha channel

Across six fully inspected unmodified 4K captures (sortie, Mother Base 12:30, Mother Base 2:00, Fulton, Afghanistan hillside, ACC), every draw between `FXAA` and `GammaControl` shares the same targets and fixed state `[capture]`:

- Render target `0`: primary color buffer `0x90EBFD910903`, `B8G8R8A8_TYPELESS` `3840×2160`, bound through a `B8G8R8A8_UNORM` view (no sRGB conversion during UI blending) `[capture]`.
- Depth-stencil target: forward depth buffer `0x242B94EBC2F5`, `D32S8_TYPELESS` `3840×2160` (read-write) `[capture]`.
- Full viewport, scissor disabled, blend factor `(1,1,1,1)`, sample mask `0xFFFFFFFF`, alpha-to-coverage off, independent blend on with only RT0 bound, cull mode none for `Draw2D` (back for `FXAA`, target markers, `GammaControl`) `[capture]`.
- No draw between `FXAA` and `GammaControl` reads the scene color buffer; only `FXAA`, `GammaControl`, and target markers (reading G-buffer depth `0x5DD84A404FCB` at `t2`) sample any screen-sized resource `[capture]`.
- Command list boundaries: `FXAA` closes one list; target markers (when present) form their own list; the entire `Draw2D` list (including stencil clear) forms one list; `GammaControl` executes in a separate final list before `Present` `[capture]`.

Only three blend states occur across all 12 unmodified captures (and 1,091 UI draws across the 9-state inventory): alpha over (2D blend mode `1`: color `(SrcAlpha, InvSrcAlpha, Add)`, alpha `(Zero, SrcAlpha, Add)`), additive (mode `2`: color `(SrcAlpha, One, Add)`, alpha `(Zero, One, Add)`), and color-write-off stencil masking (`mask 0x0`, blend off) `[capture]`. No premultiplied, multiply, or opaque UI draws were observed `[capture]`.

The `Draw2D` list **never clears depth**; it clears **stencil only** (`D3D11_CLEAR_STENCIL`, value `1`) on `0x242B94EBC2F5` `[capture]`. One `Draw2D_ps` quad with color write mask `0` writes stencil `0` (`Always`/`Replace`, ref `0`), cutting a mask hole (for example `43,229` pixels covering the weapon panel bar at `x 2376–3293, y 1842–1953`), and subsequent draws test stencil `Equal 1` (ops `Keep`) `[capture]`. The iDroid executes this clear-write-test sequence twice per frame `[capture]`. Two Mother Base marker draws test depth `GreaterEqual` with depth writes off before the stencil clear `[capture]`. Because `FXAA` writes alpha `0` and the UI alpha blends write either `dst.a * src.a` or keep `dst.a`, the primary color target's alpha channel stays `0` on `8,294,400` of `8,294,400` pixels before `GammaControl` `[capture]`, `[shader]`.

Unmodified capture counts (4K):

| Capture | Total UI draws | Alpha over | Additive | Stencil writer | Stencil tested | Depth tested | Pixels changed |
|---|---|---|---|---|---|---|---|
| Sortie menu | 479 | 394 | 85 | 0 | 0 | 0 | 2,601,194 (31.4%) |
| Mother Base 12:30 | 48 | 30 | 17 | 1 | 3 | 2 | 183,661 (2.21%) |
| Mother Base 2:00 | 48 | 30 | 17 | 1 | 3 | 2 | 157,502 (1.90%) |
| Fulton extraction | 58 | 44 (6 markers) | 13 | 1 | 3 | 0 | 180,265 (2.17%) |
| Afghanistan hillside | 49 | 33 (3 markers) | 15 | 1 | 3 | 0 | 177,958 (2.15%) |
| ACC in rain | 4 | 4 | 0 | 0 | 0 | 0 | 21,721 (0.26%) |

9-state draw-inventory counts (separate run observing additional UI states):

| State | Total UI draws | Alpha over | Additive | Stencil writer | Stencil tested | Depth tested |
|---|---|---|---|---|---|---|
| Title ("press start") | 9 | 9 | 0 | 0 | 0 | 4 |
| Title menu | 28 | 27 | 1 | 0 | 0 | 19 |
| Loading screen with tips | 17 | 12 | 5 | 0 | 0 | 2 |
| Load without tips | 33 | 18 | 15 | 0 | 0 | 0 |
| Gameplay HUD, Mother Base | 42 | 27 | 14 | 1 | 3 | 2 |
| iDroid (map tab), Mother Base | 337 | 176 | 159 | 2 | 63 | 2 |
| iDroid with popup dialog | 343 | 182 | 159 | 2 | 63 | 2 |
| ACC (helicopter) | 5 | 4 | 1 | 0 | 0 | 0 |
| iDroid in ACC | 277 | 145 | 130 | 2 | 28 | 0 |

## Damage overlay (`Draw2D_TppDamageDirection2`)

`Draw2D_TppDamageDirection2_ps` (`0xDC6A5DF6`, source-family VS `0x543DD7F9`) draws the blood/bullet-hole screen distortion when the player is hit `[shader]`, `[game files]`. It did not execute in the sampled captures `[capture]`.

- Bindings: `t0` `inSpriteTexture` (RGB mask), `t1` `inScreenTexture` (displaced screen sample), `s10` linear wrap, `cb0` `cPSSystem` (64 bytes; `m_renderBuffer` at byte `32`), `cb4` `cPSMaterial` (four `float4` vectors for outside, middle, inside, and hole colors) `[shader]`.
- Mask and displacement: `burn_rate = saturate(dot(COLOR0.rgb, sprite.rgb) + COLOR0.a - 1.0)`. Base screen coordinate is `(SV_Position.xy - 1/256) * m_renderBuffer.zw`, displaced by `(2 * sprite_uv - 1) * amplitude * m_renderBuffer.z` (amplitude `<= 10`, both axes scaled by inverse buffer width). A cosine transition selects among the four color regions (clamped to `[0, 1]`), and output opacity is `saturate(10 * burn_rate)` `[shader]`.
- Vertex shader `0x543DD7F9` transforms positions via `cVSObject.m_world` and `cVSWork.m_matrix[0]`, applies xyz scale/offset from `m_localParam[0..1]`, and multiplies vertex color by `cVSLight.m_lightParams[1]` `[shader]`.
- Executable controls: RVA `0x719120` registers `TppDamageFilterParam` (burn outside/middle/inside/hole colors at offsets `+0x130/+0x140/+0x150/+0x160`, sprite size/position at `+0x170/+0x174`, damage/injury LUT names at `+0x178/+0x180`, initialized at RVA `0x718B30`). RVA `0x6ACF00` registers `SetDamageBurnFilterVisibility` (RVA `0x6AE7C0`, writes bool at `0x142A35541`) and `SetBrainDamageFilterVisibility` (RVA `0x6AE490`, writes bool at `0x142A35542`) `[decompile]`.

Separate sibling families `Draw2D_TppDamageDirection_ps` (`0xDF4A0F02`) and `Draw2D_TppCameraBloodDrops_ps` (`0xDDEEB27F`) also exist in the catalog `[game files]`.

## Display encoding (`GammaControl`)

`GammaControl_ps` (`0x1FF96E86`, VS `0xF781DA25`) is the final draw of every frame `[capture]`. It samples the primary color target (`0x90EBFD910903`, `B8G8R8A8_TYPELESS`) through a `B8G8R8A8_SRGB` view (hardware sRGB decode on read), applies the display gamma power curve to all four channels including alpha (`o0.w` never affects color), and writes the swap chain back buffer (`R8G8B8A8_SRGB`, through an sRGB view for hardware encode on write) `[capture]`, `[shader]`. Nothing draws into the back buffer after `GammaControl` except a `ClearRenderTargetView` at the start of the next frame; `FinishCommandList`, `ExecuteCommandList`, and `Present(0, 0)` follow directly `[capture]`.

## Open questions

- The exact handle-to-bytecode mapping across the four late-filter selector handles (`Tonemap` `0xE04D1471`, `Tonemap_1DLUT` `0xC0C26E46`, `ColorCorrection` `0xF50444CF`, `ColorCorrection_1DLUT` `0xE9FA14C5`) `[decompile]`.
- Whether all UI models use priority bytes higher than camera filters' `0–10`, and the live blend states and draw order of camera filters, `DamageDirection2`, subtitles, video, iDroid map, `DRAW2D_FRONTMOST`, and Phantom Cigar hologram `[capture]`.
- Whether any UI model's `CreatePacketBufferForBackBuffer` (`0x141DC1800`) samples the finished scene image `[decompile]`.
- Which effects, if any, set primitive flag `0x100000` (`PRIMITIVES_UNFILTERED`) during retail gameplay `[capture]`.
- How `TppDamageFilterParam` (`0x140719120`) and the visibility booleans (`0x142A35541` / `0x142A35542`) connect to the `Draw2D` material selecting `0xDC6A5DF6` `[decompile]`.
