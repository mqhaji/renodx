# MGSV RenoDX roadmap

The work that is not done yet, in the order it should happen, and what each stage must show before the next one starts. How the planned parts work and why they were chosen is in the [design](docs/DESIGN.md), with the [rules](docs/DESIGN.md#rules) they follow. What is built, with its limits and what was dropped, is in the [feature guides](README.md#guides).

The goal is a path-traced method with DLSS Ray Reconstruction as the highest-quality option, an affordable raster method as the default, and a ray-traced method in between.

## Overview

**Next, in this order (2026-12-29):**

1. **[Reflections on the last glass](#fixes-for-forward-drawn-surfaces)**, which finishes the fixes for forward-drawn surfaces.
2. **[Post-scene exposure](#exposure-and-bloom)**, so every scene lighting pass works in consistent unexposed linear units before stage 5 and bloom.
3. **[Stage 5](#stage-5-the-physical-medium)**, which unifies sky, clouds and fog into one Atmosphere medium and setting, removing their circular shader includes. Its offline fog study runs first.
4. **[Pipeline unification and performance](#pipeline-unification-and-performance)**, combining unified engine cut detection, shareable engine render targets, output-size post-processing cleanup (including temporally unjittered output-size depth and convolution bloom), cross-API overlap, and [stage 4](#stage-4-raster-lighting-and-materials)'s `Lighting Quality` ladder and gather/reflection optimizations.
5. **[Coverage](#coverage)**: graphics cards, slower-GPU quality tiers, DRED device-removal records, and the situations and story missions not yet run.
6. **[Stage 7's offline trials](#stage-7-the-scene-on-d3d12)**, then the rest of stage 7, stage 8 and stage 9.

Stages keep their numbers when the order changes, because other pages refer to them.

| Stage | Contents | State | Depends on |
|---|---|---|---|
| 1. Hardening | The base the rest is built on | Done | — |
| 2. Atmosphere | Fog volume, clouds and their shadows, sun and moon discs, physical sky, sky environment map | Passed 2026-12-13 | — |
| 3. Water | Rivers, ponds, puddles and the sea | Passed 2026-12-14 | 2 |
| 4. Raster lighting and materials | Multiple bounces, shadows, the material record, energy terms, wet surfaces, reflections | What stage 8 needs is done; the rest waits | — |
| 5. The physical medium | Fog and clouds lit from the sky's tables, with multiple scattering | Not started | 2 |
| 6. Frame generation | FSR and DLSS Frame Generation, Reflex | Built; [checks](#coverage) open | — |
| 7. The scene on D3D12 | Geometry, skinning, materials, lights, acceleration structures | Read-only census done | New engine entries |
| 8. Ray-traced lighting | Shadows, light sampling, a radiance cache, diffuse rays, reflections, a probe volume for forward surfaces and fog, water caustics | Not started | 4, 5, 7 |
| 9. Path tracing | Path tracing with Ray Reconstruction | Not started | 8 |
| Fixes for forward-drawn surfaces | Daylight, sun shadows and reflections on glass and liquids (built), reflections on the last glass | In progress | 2 |
| Exposure and bloom | Exposure applied after the scene, bloom by convolution | Not started | — |
| Pipeline unification and performance | Engine cut signals, shareable render targets, post-processing copies and DoF culling, temporally unjittered output-size depth, cross-API overlap | Not started | 2, 5 |
| Surface detail and post-processing | Terrain relief, sharpening, background blur, photo mode | Not started | — |
| Lowest priority | XeSS, Analytical TAA improvements, an FSR 3.1 reactive mask, projection coverage, a flare-bomb shadow | Not started | — |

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
| Ocean | Fourier ocean (Mother Base, ACC) | yes | Fixed colors scaled by the sun's color | [Water](water/README.md) |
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

These fixes bring the surfaces above into line with the mod's sky, fog and ground light in the raster method. Daylight that matches the ground's, sun shadows on all lit particles, and reflections on glass and liquids are built.

- **Reflections on the last glass.** The glass that metallic archaea cover (`MetalicBacteriaGlass`) still mirrors the game's cubes. It takes the method of the other glass, without a screen trace. The effects' glass (`Prim_TppFxGlassMat*`) needs nothing: none of the game's effect files uses its material (`TppGlassMaterialNode`). **Gate:** the pieces agree with the window they came from.

## Coverage

What has not been run, or not since the parts it touches were rebuilt. Each item is a check first; a fix follows only if something is wrong.

- **Graphics cards.** Only an NVIDIA RTX 5080 has been used. An AMD and an Intel card need a start with the defaults, FSR 4 on AMD, and what the mod does where Shader Model 6.8 is missing.
- **Cheaper settings.** The defaults were measured on that card alone. If a slower one cannot hold them, Lighting Quality ([stage 4](#stage-4-raster-lighting-and-materials)) moves ahead of stage 7.
- **Frame generation.** A change of the game's resolution while a generator exists, the windowed modes, cutscenes, and SDR output with FSR.
- **Reconstruction.** Death and reload, display changes, and transitions into thermography and other special views.
- **Story missions.** The prologue and the openings of ten missions (episodes 1, 11, 12, 13, 20, 28, 29, 30, 31 and 43) have been seen. Their later scenes have not, among them the battle with Sahelanthropus.
- **Forward-drawn surfaces.** Glass at Mother Base, in the helicopter and in the ACC, steam, the marsh, wind-blown sand under a closed sky, lit forward models, blood and shards of glass at night, splashes under a roof, candles, and story fires after the prologue.
- **Water.** Three of the six river shaders have been seen drawing: the model with ripples, and the two-layer river with ripples and its overlay. The others log their first draw.
- **Shadows.** The shadowed spotlight variants other than the one at Mother Base's lamps.
- **Tunnels.** The terrain's shadow on the ground and in the fog takes the terrain as unbroken, and the engine cuts holes in it for tunnels. Whether a tunnel's mouth is shaded wrongly has not been looked at.
- **A record of device removal.** The GPU stopped responding once in testing (2026-12-28), with no cause found. Debug runs should turn on D3D12's DRED records, so that the next time names the pass.

**Exit:** every item has been run or has a stated reason not to be, and the README lists the cards and modes that were tested.

## Exposure and bloom

- **Exposure after the scene.** The engine multiplies light by the exposure inside every scene shader, so each pass that keeps light from one frame to the next has to divide it out again. An Enhanced exposure option has the scene written without it and applies it where post-processing starts, before or after reconstruction, whichever tests better; Vanilla keeps the game's. The engine sets the value once per view, before any pass runs, so one hook there should reach every shader (read in the executable, [notes/exposure-and-adaptation.md](notes/exposure-and-adaptation.md)). First the exceptions are listed: the shaders that divide by it (flames, glows), the fog's separate exposure, the light meter, and targets whose format cannot hold unexposed light. **Gate:** with the game's adaptation unchanged, the image at a still camera equals today's, and lighting settles no slower after a sudden change of brightness.
- **Bloom by convolution.** The game's blur chain gives way to a convolution of the scene with a measured or computed lens kernel, by Fourier transform on D3D12. The clip at 100 times diffuse white in the first reduction, a stopgap for the sun, goes with it, and the sun's star comes from the kernel's aperture instead of a sprite. The chain stays for Vanilla. **Gate:** energy in equals energy out, no flicker from small bright lights in motion, and the cost measured against the chain it replaces.

## Stages 2 and 6: what is left

- **Clouds in the sky environment map.** The painted cloud layers, and a fill of the map where the game draws no generative clouds (the ACC).
- **The Enhanced clouds** in reflections and other views.
- **The game's [painted light shafts](docs/DESIGN.md#atmosphere)** under the African canopy, dimmed by the fog's sun visibility.
- **Less latency with FSR Frame Generation**, which has no limiter of its own.

## Pipeline unification and performance

Structural and performance work on the raster pipeline before stage 7 begins:

- **Unified engine cut and frame state.** Drive NRD, temporal reconstruction and Frame Generation history resets from the engine's fade, loading, pause, title and active-camera flags ([notes/frame-and-engine.md](notes/frame-and-engine.md)) instead of camera-matrix heuristics. Today a cut is found from the camera alone, so a cut to a nearby view is missed.
- **Shareable engine render targets at creation.** Create eligible engine targets with `D3D11_RESOURCE_MISC_SHARED_NTHANDLE` in `engine/render_targets.hpp` so D3D12 reads them directly without per-frame D3D11 copy steps, laying the groundwork for zero-copy texture sharing in stage 7.
- **Output-size post-processing and temporally unjittered depth.** Remove redundant output-size scene copies across depth of field, bloom and motion blur, and cull zero-blur depth-of-field quads. Test replacing `post_depth_align`'s single-frame jittered nearest copy with temporal nearest-depth reprojection (reprojecting the previous output-size depth with unjittered motion, clamping to the current render-size depth neighborhood and splatting the current frame's jittered sample without linearly averaging across depth edges) to give depth of field, motion blur and 3D overlays crisp silhouettes and remove depth of field's un-reprojected far-layer coverage history. Pre-reconstruction passes keep jittered render-size depth so rebuilt positions stay aligned with the G-buffer.
- **Cross-API overlap.** Measure a D3D12 compute queue alongside shareable targets to shrink idle gaps across the two D3D11/D3D12 hand-offs.

**Gate:** verified against fixed-camera captures and probe timelines (`Measure`, `FrameTimeline`, `D3D12Timing`) with no visual regression and measurable frame-time reduction.

## Stage 4: raster lighting and materials

What stage 8 builds on is done. The remaining items below run alongside the pre-RT unification and performance pass, starting with `Lighting Quality` if slower cards need cheaper defaults. No single pass measured on 2026-12-27 leaves a saving above 5% of the frame.

- **A cheaper [gather](docs/DESIGN.md#raster-method).** An offline study shows where the error at 24 to 32 steps comes from. A schedule that keeps the near steps, or a gap test on a pyramid of two depths, is built only if it saves at least 5% of the frame. One slice per frame at the default is the owner's choice, since it trades noise for cost.
- **Variable ray density** for reflections, only for the lower Lighting Quality tiers and without a pass that reuses neighbors' rays. Its ceiling at the default tier is a few percent of the frame.
- **Lighting Quality.** One ladder mapped to the gather's slices and steps and to the ray density, in place of the tuning controls ([settings](docs/DESIGN.md#settings)).
- **Lobe shapes**, only with a side-by-side the owner accepts. EON needs a diffuse roughness that the G-buffer does not hold, and GGX in the direct-light shaders would widen highlights well past the game's.
- **Moving characters and vehicles in reflections**, whose [one frame of delay](docs/DESIGN.md#what-runs-on-d3d11-and-what-runs-on-d3d12) has not been compared with a separate reflection block.

**Gate for each:** against today's default, no more error against a converged reference, no more flicker at a still camera, the uniform-light test passes, and the cost is lower.

## Stage 5: the physical medium

The fog's medium and the clouds' light become [physical](docs/DESIGN.md#atmosphere), lit from the sky's tables with multiple scattering. The scattered share of the fog's sun light, which is unshadowed today, gets a soft shadow from the sky's visibility per cell, and the sky's light under roofs is settled here. Until then the sky draw keeps laying the fog's far value over the sky, so the horizon holds. Each is a look change with its own check in game.

**Offline first.** The fog reference ([../mgsv_lighting_probe/tools/atmosphere/fog_reference.py](../mgsv_lighting_probe/tools/atmosphere/fog_reference.py), described in [notes/volumetric-fog.md](notes/volumetric-fog.md)) is extended to the new medium, so its colors and the horizon are compared with the game's for every weather before anything runs in the game.

**Settings.** Sky and Fog become one Atmosphere setting (Vanilla or Enhanced), because the physical medium needs the sky's tables. The sky environment map's far-fog path for Fog on Vanilla goes. Enhanced fog with the game's sky stays as the fallback for when the sky's Direct3D 12 path or engine hooks are unavailable. The new key starts from its default: values saved under the two old keys are not carried over.

**Exit:** fog, clouds and sky agree at the horizon in every weather; surfaces look right side by side with Vanilla.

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

- **XeSS.** A fourth upscaler in the existing reconstruction slot, using the same inputs as DLSS and FSR. XeSS Frame Generation joins it here: Intel's latency library is mandatory and cannot run beside Reflex, and FSR already serves Intel GPUs.
- **Analytical TAA.** Previous-depth and disocclusion checks before any relaxation of its clipping. DLSS and FSR are the methods that matter.
- **Projection coverage.** The three other hull shapes of the light probes (prism, half cylinder, half square; same pass and constants), terrain decals at Native input size, thermography's alternate branch, mirrors and other secondary views.
- **A reactive mask for FSR 3.1**, which removes rain streaks and the flies around the player while the camera is still (captured 2026-12-15). DLSS keeps both and has no such input for current models, and FSR 4 does not need one.
- **A shadow for the flare bomb's light**, which today draws a dark disc under each character while it burns.

## Rules that carry through every stage

- Our passes are placed by the design's [rule for D3D11 and D3D12](docs/DESIGN.md#what-runs-on-d3d11-and-what-runs-on-d3d12), on one D3D12 queue unless a measurement shows a second one helps. A new switch between the APIs needs a measurement that it pays for itself.
- The game's shaders keep running on D3D11 until a whole pass moves.
- Hooks stay loaded for the process lifetime; restart to replace or remove them.
- Hardware features beyond Shader Model 6.8 are optional: queried on the device, and measured inside the pass that uses them.
- Check each SDK's license before it is added to the repository. As read on 2026-12-10: SHaRC, NRD, RTXDI and the DLSS Frame Generation files are under NVIDIA's RTX SDKs license, which forbids use that would place the SDK under an open-source license. Streamline's and FSR's headers and XeSS's upscaler and latency headers are under open licenses, with signed binaries under their vendors' terms. XeSS Frame Generation's headers are not open.
