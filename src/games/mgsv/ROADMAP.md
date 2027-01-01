# MGSV RenoDX roadmap

The work that is not done yet, in the order it should happen, and what each stage must show before the next one starts. How the planned parts work and why they were chosen is in the [design](docs/DESIGN.md), with the [rules](docs/DESIGN.md#rules) they follow. What is built, with its limits and what was dropped, is in the [feature guides](README.md#guides).

The goal is a path-traced method with DLSS Ray Reconstruction as the highest-quality option, an affordable raster method as the default, and a ray-traced method in between.

## Overview

**Next, in this order (2026-12-31):**

1. **[Pipeline foundation and menu consolidation](#pipeline-foundation-and-menu-consolidation)**: unified engine cut and frame state, shareable engine render targets, and the unconditional enlarged fog volume are done; mode switch consolidation waits on measured Block 1 pass fusions and cross-API overlap work.
2. **[Post-scene exposure](#post-scene-exposure)** (done): scene lighting stays in fixed-scale units until reconstruction applies `true_exposure / SCENE_SCALE`, letting Block 1 and Block 2 drop per-pass exposure rescaling.
3. **[Block 1 unification: stage 5 and lighting fusion](#block-1-unification-stage-5-and-lighting-fusion)**: core stage 5 physical medium, Tier A/B volumetric fog, shared terrain shadow sweep, shareable-target copy trimming, and fused `gtvbgi_temporal` are done; cross-API fence splitting/overlap, cloud relighting, removing the standalone sky submission, and `Lighting Quality` (with variable reflection ray density for lower tiers) remain open.
4. **[Block 2 unification: post-reconstruction and bloom](#block-2-unification-post-reconstruction-and-bloom)**: `scene_pyramid`, FFT bloom + near-field glare + solar headroom + temporal EMA, `temporal_depth`, post-scene exposure apply, and post-reconstruction `rain_layer` compositing are done; retiring `FxBloomType`, DoF `steady_far_edges`, and redundant post-processing copies/draws (such as `0xD05F5ABC` sprite overhead) remain open. HDR Enhanced DoF is planned in the [design](docs/DESIGN.md#hdr-enhanced-depth-of-field).
5. **[Coverage](#coverage)**: graphics cards, slower-GPU quality tiers, remaining missions and variants, the FSR Frame Generation latency limiter (Anti-Lag 2 is wired but untested), and revisiting Enhanced fire rendering.
6. **[Stage 7's offline trials](#stage-7-the-scene-on-d3d12)**, then the rest of stage 7, stage 8 and stage 9.

Stages keep their numbers when the order changes, because other pages refer to them.

| Stage | Contents | State | Depends on |
|---|---|---|---|
| 1. Hardening | The base the rest is built on | Done | — |
| 2. Atmosphere | Fog volume, clouds and their shadows, sun and moon discs, physical sky, sky environment map | Passed 2026-12-13 | — |
| 3. Water | Rivers, ponds, puddles and the sea | Passed 2026-12-14 | 2 |
| 4. Raster lighting and materials | Multiple bounces, shadows, the material record, energy terms, wet surfaces, reflections | What stage 8 needs is done; `Lighting Quality` and variable ray density move to Block 1 unification; speculative items are optional | — |
| 5. The physical medium | Unified `AtmosphereMode` / `AtmosphereDebugView`, physical atmosphere medium (HG-Draine phase, 2-octave multi-scattering, restored volumetric sunlight, `128^3` Perlin-Worley noise, valley/sea/canopy mist), Tier B half-res near-field volumetric shafts + Block 1 D3D12 SM 6.8 temporal filter, per-cell sky visibility, ACC environment map fill, multi-view clouds, painted canopy shaft suppression | Built and verified live; dry-weather roof occlusion and cloud relighting remain open | 2, foundation |
| 6. Frame generation | FSR, DLSS, and XeSS Frame Generation; unified Low Latency Mode (Reflex, XeLL, Anti-Lag 2) | Built; [checks](#coverage) and Anti-Lag 2 hardware testing open | — |
| 7. The scene on D3D12 | Geometry, skinning, materials, lights, acceleration structures | Read-only census done | New engine entries |
| 8. Ray-traced lighting | Shadows, light sampling, a radiance cache, diffuse rays, reflections, a probe volume for forward surfaces and fog, water caustics | Not started | 4, 5, 7 |
| 9. Path tracing | Path tracing with Ray Reconstruction | Not started | 8 |
| Fixes for forward-drawn surfaces | Daylight, sun shadows and reflections on all glass and liquids | Done | 2 |
| Pipeline foundation and menu consolidation | Unified engine cut signals, shareable engine render targets, unconditional fog volume check, mode switch consolidation | Core hooks, shareable targets and enlarged fog volume done; mode consolidation gated on Block 1 fusions | 2 |
| Post-scene exposure | Exposure applied after the scene with a fixed scene scale | Done (per-pass rescaling removal runs inside Block 1 and Block 2) | Foundation |
| Block 1 unification | Stage 5 physical medium, shared terrain shadow sweep, D3D12 pass fusion, cross-API overlap, `Lighting Quality` | Core fusions and Tier B fog done; cross-API overlap, standalone sky fallback removal, and `Lighting Quality` open | Foundation, post-scene exposure |
| Block 2 unification | Post-filter D3D12 fusion: temporal unjittered output-size depth, convolution bloom, exposure apply, `rain_layer`, post-processing copy and DoF cleanup | Core Block 2 passes and `rain_layer` done; DoF/copy cleanup and `FxBloomType` retirement open | Foundation, post-scene exposure |
| Surface detail and post-processing | Terrain relief, sharpening, background blur, photo mode | Not started | — |
| Lowest priority | Analytical TAA improvements, projection coverage, a flare-bomb shadow | Not started | — |

The research behind the order and the stages is summarized in [notes/README.md](notes/README.md).

## Waiting for the owner

Looks that passed their checks but were left to be judged in play:

- The overcast deck, and the ground in fog and sandstorms, which has about 0.7 of Vanilla's light and the fog's tint.
- Rivers in fog and sandstorms, which mirror the fog's color where Vanilla shows a white sheen, so they look duller and browner.
- The sea at Mother Base: sun glitter, foam and the undersides of the decks.
- Wet surfaces in rain, and shaded painted steel at Mother Base.
- Clouds in motion.
- Fire and explosions, and the sun's shadows on smoke and dust.
- Splashes, spray and raindrops, which no longer glow gray at night.

Decisions later work needs:

- **SHaRC** for stage 8, whose license has to be accepted first.
- **A newer DLSS SDK** for Ray Reconstruction, which is a submodule change. The upscaler's default model is chosen again with it: NVIDIA's guide marks Preset F, the mod's default, as deprecated.
- **The red beacons** on roofs and chimneys. A real flashing one peaks at 32.5 cd (FAA type L-810(F)); the game's are a few glow sprites that pulse slowly at a fixed brightness on the screen and light nothing. Changing them would change their look, not fix a fault.
- **A manual tool for light positions.** Some lamps are not where their fixtures are (a Mother Base floodlight's light sits about 0.35 units above its glass), so fog and soft shadows show the light beside the lamp.

## Surfaces the game draws forward

Our lighting runs on the G-buffer. The surfaces below compute their lighting inside their forward shaders instead, so none of them receives our GI, screen reflections or contact shadows. They share a small set of inputs: an ambient color pair (up and down) that the engine derives for each object from its light probes, the sun with its shadow map, at most three nearby lights without shadows, and authored cube maps that never show the live scene. The sky, the clouds and the forward models draw before the engine's reflection pass and appear in our reflections; the rest draws after it.

| Group | Examples | Writes depth | Lit by the game with | Changed by the mod |
|---|---|---|---|---|
| Sky | Baked sky, cloud layers, ray-marched clouds, stars, moon | no | Baked time-of-day tables and the engine's cloud model | [Sky](atmosphere/sky/README.md), [clouds](atmosphere/clouds/README.md) |
| Emissive models | Lamps, signs, screens (`fox3dfw_constant_*`) | yes | Unlit: a texture times a material color and the exposure | — |
| Lit forward models | Lambert and glass materials, rain on cabin glass | yes | The ambient pair, the sun with one shadow cascade, three point lights; glass adds a cube map of the area | [Glass](lighting/forward/README.md) |
| Ocean | Fourier ocean (Mother Base, ACC) | no (writes `surface_record` depth for reconstruction) | Fixed colors scaled by the sun's color | [Water](water/README.md) |
| Rivers, ponds, marsh | River and marsh meshes | no | Rivers: the ambient pair, the sun, a cube map per river and a refracted copy of the scene. Marsh: the sun without shadow, two point lights and a cube map | [Water](water/README.md), except the marsh |
| Particles, unlit | Fire, glows, tracers, beams | no | Unlit; flames, sparks and glows divide by the exposure to hold their brightness on screen | [Fire](effects/README.md) |
| Particles, lit | Smoke, dust, debris | some | The up color of the ambient pair, the sun without a facing term, up to three point lights | [Effects](effects/README.md#smoke-and-dust) |
| Liquids and raindrops | Splashes, spray, rain | no | Varies by shader, from one point light to the sun's shadow, more lights, a fixed cube map and a refracted scene copy | [Effects](effects/README.md#splashes-and-raindrops) |
| Screen-space effects | Heat haze, optical camouflage, footprints, sand wind, scorch marks | no | They bend or tint the finished scene; the scorch marks read the G-buffer | Embers in scorch marks |
| Flare-bomb discs | Dark discs under characters while a flare bomb burns | no | An unlit disc standing in for the shadow the flare's light would cast | — |
| Night vision and thermography | Thermography models, grass, collectibles | yes | Unlit flat colors | — |
| After post-processing starts | Target markers, lens drops, screen filters, HUD | no | Screen effects; they stay as they are in every method | — |

Skid marks are G-buffer decals and already receive our lighting. Found in eight full RenderDoc frames and read in the executable; the details per shader are in the [engine reference](docs/render-engine.html#notes).

## Fixes for forward-drawn surfaces

These fixes bring the surfaces above into line with the mod's sky, fog and ground light in the raster method. Daylight that matches the ground's, sun shadows on all lit particles, and reflections on all glass (including `MetalicBacteriaGlass`, verified in episode 29's opening cutscene) and liquids are built. The effects' glass (`Prim_TppFxGlassMat*`) needs nothing: none of the game's effect files uses its material (`TppGlassMaterialNode`).

## Pipeline foundation and menu consolidation

Structural groundwork before post-scene exposure and the two D3D12 block unifications:

- **Unified engine cut and frame state.** Drive NRD, temporal reconstruction, Frame Generation, fog history and panorama resets from the engine's fade, loading, pause, title and active-camera flags ([notes/frame-and-engine.md](notes/frame-and-engine.md)) instead of camera-matrix heuristics. Today a cut is found from the camera alone, so a cut to a nearby view is missed.
- **Shareable engine render targets at creation.** Create eligible engine targets with `D3D11_RESOURCE_MISC_SHARED_NTHANDLE` in `engine/render_targets.hpp` so D3D12 reads them directly without per-frame D3D11 copy steps, laying the groundwork for zero-copy texture sharing in Block 1 and stage 7. Benchmark the G-buffer cost on a heavy scene to settle the open question in [design](docs/DESIGN.md#open-questions).
- **Unconditional enlarged fog volume.** Check whether creating the enlarged 3D fog volume unconditionally at startup keeps Vanilla fog visually identical so toggling Enhanced lighting or Atmosphere no longer requires a game restart.
- **Mode switch consolidation.** Where Block 1's pass fusions prove measurable savings, collapse Shadows, Indirect Lighting (GI and reflections), Atmosphere (sky, clouds and fog) and Water into `LightingMethod` (`Vanilla`, `Raster`, `Ray Traced`, `Path Traced`) with `LightingQuality` (`Low`, `Medium`, `High`, `Ultra`), removing unsupported cross-feature combinations and fallbacks while keeping the `(Advanced)` strength sliders. Tie Enhanced and convolution bloom to `ToneMapType == RenoDX` (keeping `FxBloomStrength`), and keep `FxFireMode` separate so Vanilla fire remains available with RenoDX.

**Gate:** fixed-camera captures match today's output, cut resets fire on engine transitions, heavy-scene G-buffer cost is measured with shareable targets, and any mode switch merge is backed by measured `Measure`, `FrameTimeline` and `D3D12Timing` wins from the pass fusions it enables.

## Post-scene exposure

- **Exposure after the scene.** The engine multiplies light by the exposure inside every scene shader, so each pass that keeps light from one frame to the next has to divide it out again. Tied to `ToneMapType == RenoDX` (with Vanilla keeping the game's exposure and a probe-only runtime switch for comparisons), return a fixed constant `SCENE_SCALE` from hooked `Viewport::GetExposureParam` so the scene stays in unexposed linear units without overflowing FP16 highlights or losing night precision, and multiply by the true exposure over `SCENE_SCALE` once where post-processing starts ([notes/exposure-and-adaptation.md](notes/exposure-and-adaptation.md)). First handle the four exceptions: shaders that divide by exposure (flames, glows), the fog's separate exposure, the light meter, and any target whose format cannot hold unexposed light. Removing per-pass exposure rescaling simplifies GI, reflections, fog, sky and panorama before Block 1 and Block 2 are rewritten.

**Gate:** with the game's adaptation unchanged, the image at a still camera equals today's, lighting settles no slower after a sudden change of brightness, and exposure rescaling is removed from Block 1 and Block 2 passes.

## Block 1 unification: stage 5 and lighting fusion

Consolidate the pre-composition lighting, shadow and atmosphere passes onto one coherent pipeline before stage 7 begins, keeping the frame within its existing main-block D3D11/D3D12 round trip.

### Stage 5: the physical medium

The unified physical atmosphere medium (`atmosphere/medium.hlsli`), per-cell sky visibility (`V_sky`), ACC environment map fill, multi-view Enhanced cloud blending, and painted canopy light shaft dimming (`0x94C2F79B`, texture `0x156a2f9f5bd8f512`) are built and verified in the Release live sweep across Afghanistan, Mother Base, Africa canopy, and the ACC.

- **Offline first** (done). Extended [../mgsv_lighting_probe/tools/atmosphere/fog_reference.py](../mgsv_lighting_probe/tools/atmosphere/fog_reference.py) and ran the multi-weather, multi-time offline study before implementing the shaders.
- **Unified Atmosphere & Tier A/B volumetrics** (done). Sky, Clouds, and Fog now share `AtmosphereMode` and `AtmosphereDebugView` (`0..5`). `atmosphere/medium.hlsli` adds Jendersie & d'Eon (2023) HG-Draine Mie phase, two-octave Wrenninge (2013) multi-scattering, and `AtmosphereVolumetricBeam` sunlight restoration for fog, broken clouds, and sandstorms. Tier A (`7680 x 540` froxels) adds a GPU-generated `128^3` `R8G8_UNORM` Perlin-Worley 3D noise volume, `AtmosphereFogMistStrength` ground/valley/sea/canopy mist, IS-FAST jitter, pause-frozen fog drift, and 3-tap sun-direction optical self-shadowing. Tier B (`near_field.hpp`) adds a half-res D3D11 raymarch (`0..140 m`, checkerboard reverse-Z depth, exact `FogMediumThickness` stitch parity) paired with `fog_near_temporal.cs_6_8.hlsl` inside Block 1 (`0.63–0.73 ms` net RTX 5080 cost, zero extra API round trips), suppressing Africa's 2D painted canopy shaft cards (`0x94C2F79B`) while active.
- **Remaining stage 2 items** (done). `tpp3dfw_constant_sky` fills `sky_environment` in the ACC when no generative cloud fill has run recently, `scene_copy` uses a 2-slot cache so `RGBA16F` secondary/reflection views get linear-light clouds, and Africa's painted canopy light shafts are marked and suppressed when near-field shafts are active (or dimmed by fog visibility otherwise).
- **Open follow-ups.** The game's `rain_cover` map is intentionally not used to mask `sky_vis` (only `FogLobeSharpness`) because MGSV's `TppRainFilterDepthCapture` swaps per-floor shelter boxes across stair elevations and causes sudden popping. When Global Illumination is Enhanced, Tier A and Tier B now mask near-field sky-lit fog with depth-validated reprojected `sky_openness` (`R16G16B16A16_FLOAT`, RGB openness, A linear view Z) tied strictly to `previous_scene` and faded smoothly over `50..100 m`; both Tier A and Tier B fall back to the near-field `fog_exposure / m_exposure.z` clamp whenever `sky_openness` is unavailable (Vanilla Global Illumination, startup, camera cuts, or skipped GI frames). Looking *out* an open window from inside a foggy room still reads the outdoor endpoint until a volumetric/ray-traced `V_sky` source is added. Cloud relighting with the unified light record and fog phase function also remains open.

### Pass fusion and `Lighting Quality`

- **One terrain shadow sweep** (done). `lighting/shadows/terrain_shadows.hpp` is shared across Direct Shadows, Water and Fog via `EnsureForFog`; `fog_terrain_shadow` is retired (with `fog_terrain_heights` kept for horizon `v_sky_terrain` taps).
- **Remove the standalone D3D12 sky submission.** Once Sky and GI run under the unified lighting path, delete `atmosphere/sky/runtime.hpp`'s separate D3D12 submission fallback so sky tables always build inside Block 1.
- **Trim `gtvbgi_source` copy outputs** (done). Engine G-buffer normals and object motion are imported directly onto D3D12 when created shareable (with automatic copy fallback when `RENODX_MGSV_SHAREABLE_TARGETS=0`), removing `receiver_normal_output` and `receiver_motion_output` from `gtvbgi_source`.
- **Fuse consecutive D3D12 diffuse passes** (done). `gtvbgi_temporal` and `gtvbgi_nrd_inputs` are fused into one D3D12 compute pass, skipping redundant `previous_direction` accumulation and keeping the `direction` ping-pong history at `1x1` while NRD is active (allocating at lighting resolution only on fallback).
- **Fuse 3D fog froxel passes** (done). `fog_history` is fused into `fog_volume` so temporal froxel blending and front-to-back column integration execute in one pass; measuring whether froxel shading is faster on D3D12 remains open.
- **Check river depth-pyramid reuse** (settled). Rivers keep `river_depth_mips.cs_5_0.hlsl` on D3D11 because they draw after forward opaque, glass, emissive and ocean passes whose depth Block 1's pre-forward pyramid does not hold, and must still run when Global Illumination is Vanilla.
- **Cross-API overlap.** Measure a D3D12 compute queue alongside shareable targets to shrink idle gaps across the D3D11/D3D12 hand-offs.
- **`Lighting Quality` and variable reflection ray density.** Build one ladder (`Low`, `Medium`, `High`, `Ultra`) mapping to gather resolution and steps, variable reflection ray density for lower tiers (without a neighbor-reuse pass), fog froxel quality, contact shadow limit and water panorama/caustics, retiring the raw gather tuning controls (`DiffuseResolution`, `DiffuseSearchDirections`, `DiffuseSamplesPerSide`) while keeping `(Advanced)` strength sliders ([settings](docs/DESIGN.md#settings)).

**Exit:** fog, clouds and sky agree at the horizon in every weather; surfaces look right side by side with Vanilla; every kept fusion shows measured frame-time or GPU-time savings on `Measure`, `FrameTimeline` and `D3D12Timing` with no visual regression against fixed-camera captures.

## Block 2 unification: post-reconstruction and bloom

Keep reconstruction and its neighboring post-processing inside the single existing `DgDx11::StartPostFilter` D3D12 submission so the frame stays at two D3D11/D3D12 round trips:

- **Reconstruction on unexposed linear HDR.** Run DLSS, FSR or TAA directly on the fixed-scale linear scene output before exposure is applied.
- **Temporal unjittered output-size depth.** Upscaled reconstruction now runs `temporal_depth.cs_6_8.hlsl` inside Block 2 on D3D12 using the shared depth and motion already on D3D12 (keeping `post_depth_align` only for fill-only and fallback frames), reprojecting along the foreground reverse-Z neighbor at edges and skipping flat-depth waves with `WaveActiveAnyTrue` so silhouettes stay crisp with no Z-lag or mid-air blending. Retiring depth of field's `steady_far_edges` extra passes and history textures awaits a heavy close-focus far-blur edge check. Pre-reconstruction passes keep jittered render-size depth so rebuilt positions stay aligned with the G-buffer.
- **Bloom by convolution.** With the RenoDX tone mapper, temporal reconstruction and non-zero bloom strength, Block 2 builds a shared SM 6.8 linear HDR `scene_pyramid` (`1/2..1/16`, reusable by upcoming Depth of Field), then `postprocess/bloom/fft.hpp` replaces the game's 10-draw D3D11 bloom/flare chain (plus the five `DRAW2D_SHRINK` `Draw2D_TppLensFlare*` sprite passes when suppression is enabled) with a `512x512` FP32 2D FFT optical convolution (SM 6.8 wave-shuffle `Fft512` running stages `0–5` in registers via `WaveReadLaneAt`, mirror-padded `384x216` active image, finite-support `R_MAX = 62` DC-normalized apodized circular Fraunhofer + steep halo PSF at `10%` diffraction / `90%` halo with live-tunable polygonal blades and no highlight clamp), a 7-mip 4-tap bilinear chain feeding 37-tap multi-element HDR optical ghosts and wide veiling glare, and a 5-octave near-field optical glare upsample with solar-edge radiance headroom restoration and motion-reprojected temporal EMA fused into the shared half-res RGBA16F bloom output inside Block 2's existing D3D12 submission. Retiring `FxBloomType` and checking pre-DoF out-of-focus highlight behavior remains open.
- **Post-reconstruction rain overlay.** Near-camera rain streaks (`Primitive_TppFxRain_Boost`) render into a direct-shared `RGBA16F` overlay (`rendering/rain_layer.hpp`) with exposed sRGB-encoded additive parity, binned/shadow-mapped local spotlights from fog, and FFT bloom feed via `scene_pyramid`, compositing after `srgb::Encode` so DLSS, FSR, XeSS, and Analytical TAA match native rain opacity without smearing streaks in temporal history.
- **Apply post-scene exposure in `encode_reconstruction`.** Multiply by the true exposure over `SCENE_SCALE` once as the linear output returns to D3D11.
- **Enhanced Depth of Field & `DRAW2D_SHRINK` routing.** Added an SM 6.8 D3D12 half-res compute pipeline (`postprocess/depth_of_field/enhanced.hpp` and `dof_*.cs_6_8.hlsl`) matching MGSV's scatter CoC, dead-zone (`minimumSize`), and hue-preserving peak rules with CoC-aware bilateral upsampling (~`0.28 ms` at 4K), covering all four native DoF branches and promoting lower Post Processing presets (`EnableFilter` / `g_enableScatterDof`) to Extra-High quality while respecting gameplay DoF Off, paired with `output_size` fixes for `DOF_SCATTER_COMPOSITE_NEAR/FAR` `dof_cutoff`, `COLOR_DOWNSAMPLE_PS`, and `PRIMITIVE_TPP_DROPLETS_PS` / `PRIMITIVE_TPP_RESIDUAL_WATER_PS` on `SHRINK_HALF_COLOR`. Native Vanilla non-scatter `output_size` routing remains an optional follow-up.
- **Output-size post-processing cleanup.** Remove remaining redundant output-size scene copies across depth of field and motion blur, and cull zero-blur depth-of-field quads (and trim per-draw overhead across `0xD05F5ABC` DoF sprite draws).

**Gate:** energy in equals energy out for bloom, no flicker from small bright lights in motion, crisp depth edges in DoF and motion blur, fixed-camera parity, and measured cost lower than or competitive with the passes replaced across `Measure`, `FrameTimeline` and `D3D12Timing`.

## Coverage

What has not been run, or not since the parts it touches were rebuilt. Each item is a check first; a fix follows only if something is wrong.

- **Graphics cards.** Only an NVIDIA RTX 5080 has been used. An AMD and an Intel card need a start with the defaults, FSR 4 on AMD, and what the mod does where Shader Model 6.8 is missing.
- **Cheaper settings.** Validate the `Lighting Quality` tiers on slower GPUs once built; if a slower card cannot hold the defaults, adjust the default tier before stage 7.
- **Frame generation.** A change of the game's resolution while a generator exists, the windowed modes, cutscenes, SDR output with FSR, and lower latency with FSR Frame Generation, which has no limiter of its own.
- **Reconstruction.** Death and reload, display changes, and transitions into thermography and other special views.
- **Story missions.** The prologue and the openings of ten missions (episodes 1, 11, 12, 13, 20, 28, 29, 30, 31 and 43) have been seen. Their later scenes have not, among them the battle with Sahelanthropus.
- **Forward-drawn surfaces.** Glass at Mother Base, in the helicopter and in the ACC, steam, the marsh, wind-blown sand under a closed sky, lit forward models, blood and shards of glass at night, splashes under a roof, candles, and story fires after the prologue.
- **Enhanced fire rendering revisit.** Revisit Enhanced fire (`FxFireMode` stays separate so Vanilla fire remains available with RenoDX), because flames currently lose internal texture nuance and appear as a flat orange/yellow block at times.
- **Water.** Three of the six river shaders have been seen drawing: the model with ripples, and the two-layer river with ripples and its overlay. The others log their first draw.
- **Shadows.** The shadowed spotlight variants other than the one at Mother Base's lamps.
- **Tunnels.** The terrain's shadow on the ground and in the fog takes the terrain as unbroken, and the engine cuts holes in it for tunnels. Whether a tunnel's mouth is shaded wrongly has not been looked at.
- **A record of device removal.** The GPU stopped responding once in testing (2026-12-28), with no cause found. D3D12 DRED auto-breadcrumbs and page-fault tracking are now enabled when the lighting probe attaches (or via `RENODX_MGSV_DRED=1`), so the next removal records the pass.

**Exit:** every item has been run or has a stated reason not to be, and the README lists the cards and modes that were tested.

## Stage 4: raster lighting and materials

What stage 8 builds on is done, and `Lighting Quality` and variable reflection ray density for lower tiers move into [Block 1 unification](#block-1-unification-stage-5-and-lighting-fusion). The remaining items below are optional and off the critical path to stage 7; no single pass measured on 2026-12-27 leaves a saving above 5% of the frame.

- **A cheaper [gather](docs/DESIGN.md#raster-method).** An offline study shows where the error at 24 to 32 steps comes from. A schedule that keeps the near steps, or a gap test on a pyramid of two depths, is built only if it saves at least 5% of the frame. One slice per frame at the default is the owner's choice, since it trades noise for cost.
- **Lobe shapes**, only with a side-by-side the owner accepts. EON needs a diffuse roughness that the G-buffer does not hold, and GGX in the direct-light shaders would widen highlights well past the game's.
- **Moving characters and vehicles in reflections**, whose [one frame of delay](docs/DESIGN.md#what-runs-on-d3d11-and-what-runs-on-d3d12) has not been compared with a separate reflection block.

**Gate for each:** against today's default, no more error against a converged reference, no more flicker at a still camera, the uniform-light test passes, and the cost is lower.

## Stage 7: the scene on D3D12

The prerequisite for every ray-traced feature ([design](docs/DESIGN.md#the-scene-on-d3d12)), and the largest piece of reverse engineering left. It adds nothing visible by itself, so what could stop it is tried first.

**Trials outside the game, before any scene code:**

1. **An offline reader for the game's model files**, which gives real vertex and index data to the other two and proves the formats.
2. **A timing program** for acceleration structures at the counts the census found: up to about 100,000 instances, and about 230 skinned models that move in a frame. It measures the top-level build, the refits and the memory. Trees sharing a pose or refitting less often are tried here.
3. **Texture sharing.** Whether D3D12 can read the game's block-compressed textures without a second, uncompressed copy, which would take about eight times the memory of BC1.

**Go or no-go:** the budget for time and memory is written here from these results. If the scene does not fit it at Mother Base and in Afghanistan, the instance policy changes before anything else is built.

**What is settled about reading the scene** (read in the executable, [notes/scene-memory-and-models.md](notes/scene-memory-and-models.md), and checked by a read-only census in Afghanistan, Africa and Mother Base on 2026-12-27, the probe's `SceneCensus`):

- **When.** The engine's scene semaphore is held until the end of the render build; at that point the scene lists are locked and this frame's bone data is written. No read failed in the census, and every character draw checked, all in Afghanistan, used the bones read in the same frame. A frame is built, recorded and executed between the same two Presents, so a scene read needs no queue of older frames.
- **Geometry and materials.** Models are keyed by their file's path hash, which holds across frames and runs, so no create or destroy hooks are needed. Each material technique carries its texture, parameter and packing lists, which replace hand-written material descriptions.
- **Skinned characters** come from the engine's bone ring (model space, current slot), so characters off screen are included; the vertex shader's skinning formula is known. A settled flag per model lets refits be skipped. A few hundred hidden skinned models, most of them parked at the world's origin, are told apart by the hidden mask.
- **Vegetation.** Trees are hidden per block outside the main camera's view. The scene read ignores that hiding, or off-screen trees vanish from traced shadows and reflections. Most trees in view are skinned models that leave the lists with their block, but their placements stay readable on the block's hidden instance streams. Grass wind values are on each stream's material modifier.
- **Terrain** comes from the height data the mod already reads, with the engine's hole list and the whole-map color texture as hit albedo. The hole list holds world boxes with a simple cut rule and was empty at all three places of the census, so it still has to be read near a tunnel.
- **Lights** take the engine's level-of-detail fade, so traced lamps fade where raster fades them. The shadow flag and source size are in the record the mod already reaches, and lamps that can be broken are linked to their lights in the level data.
- **Tracing.** Inline ray queries in compute for stages 7 and 8. There is no software fallback: the raster method is the fallback. Opacity micromaps are optional and last.

**Exit:** a debug view traces primary rays against the D3D12 scene and matches the G-buffer's depth and materials, including skinned characters and off-screen geometry, within the budget set after the trials.

## Stage 8: ray-traced lighting

The [ray-traced method](docs/DESIGN.md#ray-traced-method). SHaRC is built before diffuse indirect, and path tracing reuses it, the light table and the water caustics.

**Exit:** each part is selectable, never darker or brighter than the raster method in a uniform-light test, stable in the fixed scenes, with its cost measured.

## Stage 9: path tracing

The [path-traced method](docs/DESIGN.md#path-traced-method), with the reference accumulation that gives the ground truth every other method is compared with.

**Exit:** path tracing is selectable, stable in the fixed scenes, matches its accumulated reference, and its cost is measured against the other methods.

## Surface detail and post-processing

- **Terrain relief.** Heights solved on the player's machine from the terrain's normal atlas, so no files derived from game textures ship.
- **A sharpening slider** for reconstruction.
- **Disc background blur**, if a measurement shows it is worth its cost.
- **Photo mode**: frozen time with a free camera, from the engine's pause and camera calls the test tools already use.

## Lowest priority

- **Analytical TAA.** Previous-depth and disocclusion checks before any relaxation of its clipping. DLSS, FSR, and XeSS are the methods that matter.
- **Projection coverage.** The three other hull shapes of the light probes (prism, half cylinder, half square; same pass and constants), terrain decals at Native input size, thermography's alternate branch, mirrors and other secondary views.
- **A shadow for the flare bomb's light**, which today draws a dark disc under each character while it burns.

## Rules that carry through every stage

- Our passes are placed by the design's [rule for D3D11 and D3D12](docs/DESIGN.md#what-runs-on-d3d11-and-what-runs-on-d3d12), on one D3D12 queue unless a measurement shows a second one helps. A new switch between the APIs needs a measurement that it pays for itself.
- The game's shaders keep running on D3D11 until a whole pass moves.
- Hooks stay loaded for the process lifetime; restart to replace or remove them.
- Hardware features beyond Shader Model 6.8 are optional: queried on the device, and measured inside the pass that uses them.
- Check each SDK's license before it is added to the repository. As read on 2026-12-10: SHaRC, NRD, RTXDI and the DLSS Frame Generation files are under NVIDIA's RTX SDKs license, which forbids use that would place the SDK under an open-source license. Streamline's and FSR's headers and XeSS's upscaler and latency headers are under open licenses, with signed binaries under their vendors' terms. XeSS Frame Generation's headers are not open.
