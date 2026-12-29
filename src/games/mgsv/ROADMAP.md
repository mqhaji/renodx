# MGSV RenoDX roadmap

This page lists the work that is not done yet, in the order it should happen, and what each stage must show before the next one starts. How the planned parts work, why they were chosen, and the planned settings are in the [design](docs/DESIGN.md). What is built, with its limits and what was tried and dropped, is in the feature guides.

## Direction

The goal is a path-traced method with DLSS Ray Reconstruction as the highest-quality option, an affordable raster method as the default, and a ray-traced method in between.

- **Path tracing quality is not reduced for the other methods.** Path tracing is designed for the best result. The other methods may reuse its parts, never the reverse.
- **The raster method stays affordable.** It needs a D3D12 GPU, as reconstruction already does, but no ray-tracing hardware, and it does not wait for the traced methods' scene capture. It may trace in software where that is cheap. Its default tier costs at most about 1 ms of GPU time more than today's Global Illumination; more expensive work belongs to its Ultra tier or to the traced methods.
- **Information before sampling.** Screen-space lighting is limited by what it cannot see. Seeing more takes rays against the real scene, so that work belongs to the ray-traced method; the raster method keeps the game's authored light wherever the screen cannot show what is there.
- **Each direction counted once.** Linear light, energy conserved, no strength above 100%. Where our lighting has information it replaces the game's ambient light; where it has none, the game's look stays.
- **Shaders say what, the engine says when.** Shader CRC32s identify shaders and never change (a shader many draws share also needs the draw's role); new work attaches where the engine itself starts or ends a pass, and is verified against the executable and against captures before it is relied on.
- **Every new feature has a Vanilla setting.**
- **Measured, not assumed.** Speed claims are measured at a fixed camera in the ACC title, at the hillside and at Mother Base, with frame time and GPU time separated. Image changes are judged side by side.

## Overview

The order follows what each item needs from the others; the map behind it is in `build/analysis/mgsv/mgsv-dependencies-20261121/`, and the research behind the stages is in `build/analysis/mgsv/mgsv-roadmap-research-20261210/`. Stages keep their numbers when the order changes, because the design and the guides refer to them.

**Next, in this order (2026-12-28):**

1. **[Reflections on the last glass](#fixes-for-forward-drawn-surfaces)**, the glass that metallic archaea cover, which ends the fixes for forward-drawn surfaces.
2. **[Coverage](#coverage)**: the situations, settings and graphics cards nobody has run yet. The mod changes most of the frame and has been tested on one computer.
3. **[Exposure and bloom](#exposure-and-bloom)**. They are visible in every frame, and stages 5 and 8 are simpler once the scene is stored without the exposure.
4. **[Stage 7's trials](#stage-7-the-scene-on-d3d12)**, which run outside the game and decide whether the traced stages are affordable. Stage 5's offline study can run beside them.
5. **[Stage 5](#stage-5-the-physical-medium)**, because it is visible, needs only what is built, and gives stage 8's rays their fog.
6. The rest of stage 7, then stages 8 and 9.

| Stage | Contents | State | Depends on |
|---|---|---|---|
| 1. Hardening | The base the rest is built on | Done | — |
| 2. Atmosphere | Fog volume, clouds and their shadows, sun and moon discs, physical sky, sky environment map | Passed 2026-12-13 | — |
| 3. Water | Rivers, ponds, puddles and the sea | Passed 2026-12-14 | 2 |
| 4. Raster lighting and materials | Multiple bounces, shadows, the material record, energy terms, wet surfaces, reflections | What stage 8 needs is done; the rest waits | — |
| 5. The physical medium | Fog and clouds lit from the sky's tables, with multiple scattering | Not started | 2 |
| 6. Frame generation | FSR and DLSS Frame Generation, Reflex | Built; [checks](#coverage) open | — |
| 7. The scene on D3D12 | Geometry, skinning, materials, lights, acceleration structures | Read-only census done | New engine entries |
| 8. Ray-traced lighting | Ray-traced shadows, light sampling, SHaRC, diffuse rays, reflections on real rays, a probe volume for forward surfaces and fog, water caustics | Not started | 4, 5, 7 |
| 9. Path tracing | Path tracing with Ray Reconstruction | Not started | 8 |
| Fixes for forward-drawn surfaces | Daylight, sun shadows and reflections on glass and liquids (built), reflections on the last glass | In progress | 2 |
| Exposure and bloom | Exposure applied after the scene, bloom by convolution | Not started | — |
| Surface detail and post-processing | Terrain relief, sharpening, background blur, photo mode | Not started | — |
| Lowest priority | XeSS, Analytical TAA improvements, an FSR 3.1 reactive mask, projection coverage, a flare-bomb shadow | Not started | — |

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

Our lighting runs on the G-buffer: GI before skin scattering, reflections at the engine's reflection pass. Everything below computes its lighting inside its forward shader. The sky, the clouds and the forward models draw before the reflection pass and appear in today's reflections; the rest draws after it. They share a small set of inputs: an ambient color pair (up and down) that the engine derives for each object from its light probes, the sun with its shadow map, at most three nearby lights without shadows, and authored cube maps chosen by area, trigger volumes and weather, which never show the live scene. None of it receives our GI, our reflections or our contact shadows. The ambient pair of every lit group except the oceans is written by one engine job, so replacing the pair there reaches all of them without porting their shaders, as the [daylight fix](#fixes-for-forward-drawn-surfaces) does. Found in eight full RenderDoc frames and read in the executable; the per-shader details are in the [engine reference](docs/render-engine.html#notes).

| Group | Examples | Depth | Lit by today |
|---|---|---|---|
| Sky | Baked sky, cloud layers, ray-marched clouds, cloud dome, stars, moon | no | Baked time-of-day tables and the engine's cloud model |
| Emissive forward models | Lamps, signs, screens (`fox3dfw_constant_*`) | writes | Unlit: a texture times a material color and the exposure |
| Lit forward models | Lambert and glass materials, rain on cabin glass | writes | The ambient pair, the sun with one shadow cascade, three point lights; glass adds a cube map of the area. With Global Illumination and Sky set to Enhanced, glass reflects today's sky and lights instead |
| Ocean | Fourier ocean (Mother Base, ACC) | writes | Constant colors in the shader scaled by the sun color; the sun's shadow in the high-detail rings; no reflection of the scene |
| Rivers, ponds, marsh | River and marsh meshes | no | Rivers: the ambient pair and the sun; a cube map authored per river, faded by the sun's shadow; a refracted copy of the scene. Marsh: the sun without shadow, two point lights and a cube map set per marsh; no refraction |
| Particles, unlit | Fire, glows, tracers, beams, rain streaks | no | Unlit; flames, sparks and glows divide by the exposure to hold their brightness on screen. With Fire set to Enhanced, flames and fireballs give off a real fire's light instead |
| Particles, lit | Smoke, dust, debris | some | The up color of the ambient pair, the sun without a facing term, zero to three point lights |
| Liquids and rain drops | Splashes, spray, rain | no | Varies by shader: the simplest take one point light and no sun shadow; some variants add the sun's shadow, more point lights, a fixed cube map or a refracted scene copy. With Global Illumination and Sky set to Enhanced, splashes, spray and the streaks near the camera take today's sky and lights in place of the cube |
| Screen-space effects | Heat haze, optical camouflage, footprints, sand wind, scorch marks and embers around fires | no | They bend or tint the finished scene; the scorch marks read the G-buffer, and with Fire set to Enhanced their embers give off real embers' light |
| Flare-bomb discs | Dark discs under characters while a flare bomb burns | no | An unlit disc standing in for the shadow the flare's light would cast; not drawn otherwise |
| Night vision and thermography | Thermography models, grass, collectibles | writes | Unlit flat colors |
| After post-processing starts | Target markers, lens drops, screen filters, HUD | no | Screen effects; they stay as they are in every method |

Skid marks are not on this list: they are G-buffer decals and already receive our lighting. The fog nearly all of these shaders apply comes from one small image the engine fills once per frame (128 depth slices of 16 by 64 cells, no shadow maps); particles without a volumetric-fog variant, the scattering effect and the sky apply fog differently or not at all. Replacing what is written in that image changes fog for the rest at once.

How each lighting method treats these surfaces is in the design: [raster](docs/DESIGN.md#45-forward-drawn-surfaces), [water](docs/DESIGN.md#6-water), [ray-traced](docs/DESIGN.md#9-ray-traced-method) and [path-traced](docs/DESIGN.md#10-path-traced-method).

## Fixes for forward-drawn surfaces

The sky, the fog and the light on the ground are the mod's, but [surfaces the game draws forward](#surfaces-the-game-draws-forward) take some of the game's light, so the two can disagree in one picture. These fixes are for the raster method and need no traced scene. Daylight that matches the ground's, sun shadows on all lit particles and reflections on glass and liquids are built ([design](docs/DESIGN.md#45-forward-drawn-surfaces)).

- **Reflections on the last glass.** The glass that metallic archaea cover (`MetalicBacteriaGlass`) still mirrors the game's cubes. It takes the method of the other glass. A screen trace is not planned for it. The effects' glass (`Prim_TppFxGlassMat*`) needs nothing: none of the game's effect files uses its material (`TppGlassMaterialNode`). The shards that fly from a shot window are drawn by the liquid shaders and are done. **Gate:** the pieces agree with the window they came from.

## Coverage

What has not been run, or not since the parts it touches were rebuilt. Each item is a check first; a fix follows only if something is wrong.

- **Graphics cards.** Only an NVIDIA RTX 5080 has been used. An AMD and an Intel card need a start with the defaults, FSR 4 on AMD, and what the mod does where Shader Model 6.8 is missing.
- **Cheaper settings.** The defaults were measured on that card alone. If a slower one cannot hold them, Lighting Quality ([stage 4](#stage-4-raster-lighting-and-materials)) moves ahead of stage 7.
- **Frame generation.** A change of the game's resolution while a generator exists, the windowed modes, cutscenes, and SDR output with FSR.
- **Reconstruction.** Death and reload, display changes, and transitions into thermography and other special views.
- **Story missions.** The prologue and the openings of ten missions (episodes 1, 11, 12, 13, 20, 28, 29, 30, 31 and 43) have been seen. They showed one fault, too much light under a [cloudy night sky](atmosphere/sky/README.md), which is corrected. Their later scenes have not been run, among them the battle with Sahelanthropus.
- **Forward-drawn surfaces.** Glass at Mother Base, in the helicopter and in the ACC, steam, the marsh, wind-blown sand under a closed sky, lit forward models, blood and shards of glass at night, splashes under a roof, candles, and story fires after the prologue.
- **Water.** Three of the six river shaders have been seen drawing: the model with ripples, and the two-layer river with ripples and its overlay. The others log their first draw.
- **Shadows.** The shadowed spotlight variants other than the one at Mother Base's lamps.
- **Tunnels.** The terrain's shadow on the ground and in the fog takes the terrain as unbroken, and the engine cuts holes in it for tunnels. Whether a tunnel's mouth is shaded wrongly has not been looked at.
- **A record of device removal.** The GPU stopped responding once in testing (2026-12-28), with no cause found. Debug runs should turn on D3D12's DRED records, so that the next time names the pass.

**Exit:** every item has been run or has a stated reason not to be, and the README lists the cards and modes that were tested.

## Exposure and bloom

- **Exposure after the scene.** The engine multiplies light by the exposure inside every scene shader, so each pass that keeps light from one frame to the next has to divide it out again. An Enhanced exposure option has the scene written without it and applies it where post-processing starts, before or after reconstruction, whichever tests better; Vanilla keeps the game's. The engine sets the value once per view, before any pass runs (read in the executable, `build/analysis/mgsv/mgsv-roadmap-research-20261210/sky/EXPOSURE.md`), so one hook there should reach every shader. First the exceptions are listed: the shaders that divide by it (flames, glows), the fog's separate exposure, the light meter, and targets whose format cannot hold unexposed light. **Gate:** with the game's adaptation unchanged, the image at a still camera equals today's, and lighting settles no slower after a sudden change of brightness.
- **Bloom by convolution.** The game's blur chain gives way to a convolution of the scene with a measured or computed lens kernel, by Fourier transform on D3D12. The clip at 100 times diffuse white in the first reduction, a stopgap for the sun, goes with it, and the sun's star comes from the kernel's aperture instead of a sprite. The chain stays for Vanilla. **Gate:** energy in equals energy out, no flicker from small bright lights in motion, and the cost measured against the chain it replaces.

## Stages 2, 3 and 6: what is left

**Atmosphere** ([fog](atmosphere/fog/README.md), [clouds](atmosphere/clouds/README.md), [sky](atmosphere/sky/README.md)). The sky's light under roofs and the clouds' light belong to stage 5. Besides those:

- The painted cloud layers in the sky environment map, and a fill of the map where the game draws no generative clouds (the ACC).
- The game's painted light shafts under the African canopy, dimmed by the fog's sun visibility as lit particles are. Their texture's path hash is known from one place ([design](docs/DESIGN.md#15-open-questions)).
- The Enhanced clouds in reflections and other views.

**Water** ([guide](water/README.md)). The reflection weight, normal, roughness and hit distance join the surface record in stage 8. A sharp reflection of the platforms in the sea waits for the traced methods.

**Frame generation** ([guide](presentation/README.md)). Less latency with FSR, which has no limiter of its own, and a camera-cut signal from the engine, which would also serve the upscalers and denoisers: today a cut is found from the camera alone, and a cut to a nearby view is missed.

## Stage 4: raster lighting and materials

What stage 8 builds on is done: the signal formats, the material record and the energy terms, with multiple bounces, shadows, wet surfaces and the main D3D12 block ([indirect light](lighting/indirect/README.md), [reflections](lighting/reflections/README.md), [shadows](lighting/shadows/README.md), [materials](materials/README.md)). What the raster method still lacks is off the screen, which only stages 7 and 8 bring. The rest makes it cheaper or adds options, and waits until a measurement or a later stage asks for it. No single pass measured on 2026-12-27 leaves a saving above 5% of the frame.

- **A cheaper gather.** An offline study of where the error at 24 to 32 steps comes from, on inputs captured again. A schedule that keeps the near steps, or a gap test on a pyramid of two depths, is built only if the study shows a saving of at least 5% of the frame. One slice per frame at the default is the owner's choice, since it trades noise for cost.
- **Variable ray density** for reflections, only for the lower Lighting Quality tiers, without a pass that reuses neighbors' rays. Its ceiling at the default tier is a few percent of the frame.
- **Lighting Quality.** One ladder named by what is lit, mapped to the gather's slices and steps and to the ray density; the tuning controls it replaces are retired ([settings](docs/DESIGN.md#11-settings)).
- **Lobe shapes**, only with a side-by-side the owner accepts. EON needs a diffuse roughness that the G-buffer does not hold, and GGX in the direct-light shaders would widen highlights well past the game's.
- **Moving characters and vehicles in reflections** have not been compared with a separate reflection block. If their delay shows, reflections go back to a block of their own and the frame makes three round trips.

**Gate for each:** against today's default, no more error against a converged reference, no more flicker at a still camera, the uniform-light test passes, and the cost is lower.

## Stage 5: the physical medium

With the tables from stage 2, the fog's medium and light become physical: the game's three scattering terms read as one medium that scatters the sun's color and the sky's light by direction, with multiple scattering, which stage 2 left authored because the game's surface light, drawn sky and fog do not agree with each other (the fog's sky color is the sky light divided by about 2 at noon and by far more in rain and at night). The scattered share of the fog's sun light, which stage 2 leaves unshadowed, gets its own soft shadow from the sky's visibility per cell. Until then that share still follows the lobe toward the sun. The clouds are relit with the light record, the fog's phase function and multiple scattering before it. Until then the sky draw keeps laying the fog's far value over the sky, so the horizon holds. Each is a look change with its own check in game.

**Offline first.** The fog reference in `build/analysis/mgsv/fog-shadow-reference-20261211/` is extended to the new medium, so its colors and the horizon are compared with the game's for every weather before anything runs in the game.

**Settings.** Sky and Fog become one Atmosphere setting (Vanilla or Enhanced) with this stage, because the physical medium needs the sky's tables. The sky environment map's far-fog path for Fog on Vanilla goes. Enhanced fog with the game's sky stays as the fallback for when the sky's Direct3D 12 path or engine hooks are unavailable. The fog's tuning controls stay under Atmosphere (Advanced). The new key starts from its default: values saved under the two old keys are not carried over.

**Exit:** fog, clouds and sky agree at the horizon in every weather; surfaces look right side by side with Vanilla.

## Stage 7: the scene on D3D12

The prerequisite for every ray-traced feature, and the largest piece of reverse engineering left. It adds nothing visible by itself, so what could stop it is tried first. The list is in the [design](docs/DESIGN.md#8-the-scene-on-d3d12).

**Trials outside the game, before any scene code:**

1. **An offline reader for the game's model files**, which gives real vertex and index data to the other two and proves the formats.
2. **A timing program** for acceleration structures at the counts the census found: up to about 100,000 instances, and about 230 skinned models that move in a frame. It measures the top-level build, the refits and the memory. Trees sharing a pose or refitting less often are tried here.
3. **Texture sharing.** Whether D3D12 can read the game's block-compressed textures without a second, uncompressed copy, which would take about eight times the memory of BC1.

**Go or no-go:** the budget for time and memory is written here from these results. If the scene does not fit it at Mother Base and in Afghanistan, the instance policy changes before anything else is built.

Most of the reading is now settled in the executable (`build/analysis/mgsv/mgsv-roadmap-research-20261210/rt_scene.md`):

- **When to read.** The engine's scene semaphore is held until the end of the render build; at that point the scene lists are locked and this frame's bone data is written. A read-only census there (2026-12-27, the probe's `SceneCensus`) confirmed it: no read failed in Afghanistan, Africa or Mother Base, and every character draw checked, all in Afghanistan, used the bones read in the same frame. A frame is built, recorded and executed between the same two Presents, so a scene read needs no queue of older frames.
- **Geometry and materials.** Models are keyed by their file's path hash, which holds across frames and runs, so no create or destroy hooks are needed. Each material technique carries its own texture, parameter and packing lists, which replace hand-written material descriptions.
- **Skinned characters** from the engine's bone ring (model space, current slot), not from the draws' uploads, so characters off screen are included; the vertex shader's skinning formula is known. A per-model settled flag lets refits be skipped. The lists also hold a few hundred hidden skinned models, most of them parked at the world's origin, which the hidden mask tells apart.
- **Vegetation.** Trees are hidden per block outside the main camera's view; the scene read ignores that hiding, or off-screen trees vanish from traced shadows and reflections. The census found little else that goes missing as the camera turns: nine objects, not identified. Most trees in view, near or far, are skinned models that leave the lists with their block, but their placements stay readable on the block's hidden instance streams. Grass wind values are on each stream's material modifier.
- **Terrain** from the height route the mod already ships, with the engine's hole list (world boxes with a simple cut rule; still to be read near a tunnel, since it was empty at all three places of the census) and the whole-map color texture as hit albedo.
- **Lights** with the engine's level-of-detail fade, so traced lamps fade where raster fades them; the shadow flag and source size are in the record the mod already reaches, and lamps that can be broken are linked to their lights in the level data.
- **Acceleration structures.** Inline ray queries in compute for stages 7 and 8; static meshes built for fast tracing and compacted; skinned meshes updatable, refit only while they move, rebuilt for fast tracing once they settle; the top level rebuilt every frame. The instance policy follows from the trials. No software ray-tracing fallback: the raster method is the fallback. Opacity micromaps stay optional and last.

**Exit:** a debug view traces primary rays against the D3D12 scene and matches the G-buffer's depth and materials, including skinned characters and off-screen geometry, within the budget set after the trials.

## Stage 8: ray-traced lighting

The raster method with real rays wherever a ray helps, on any ray-tracing GPU, denoised by NRD ([design](docs/DESIGN.md#9-ray-traced-method)).

- **Shadows and direct light:** one ray toward the sun's disk, along the direction stage 2 decided; every local light can cast a shadow, chosen per pixel by sampling an explicit light table guided by where light was found, the approach NVIDIA's reference path tracer now uses; RTXDI's ReSTIR stays an experiment, since reused samples go against Ray Reconstruction's assumptions.
- **The radiance cache:** SHaRC, built before diffuse indirect, holding diffuse light only.
- **Diffuse indirect:** per-pixel rays as ray queries against the real scene, hits lit from SHaRC, resolved through the spherical-harmonic and NRD path stage 4 built, over the bitmask gather as the near layer; they replace the game's ambient light in the directions the gather finds open. NRD's history confidence is computed in the cache's update pass. Screen probes are the alternative if per-pixel rays miss their noise gate.
- **Reflections:** rays below a roughness cutoff found by a sweep against the reference; above it, the pixel's diffuse spherical harmonics.
- **Forward surfaces, particles and fog:** a small world probe volume, traced and scrolled with the camera, lights forward objects, particles and the fog's ambient light (never G-buffer pixels), where the engine's ambient pair falls back outside it. It reaches every lit forward group through the one engine job that writes their ambient colors. Water and glass trace from the surface record; emissive models without an engine light become lights; fog at ray hits comes from the fog model in closed form, with no marching in ray shaders; the fog volume takes its sun and sky visibility from rays.
- **Water caustics:** the water surface rasterized from the sun, one refracted ray per texel, hits deposited as footprints into a cascaded map in light space that any point under water can read, including off-screen path vertices; path tracing reuses it. Glass caustics are dropped: flat panes focus nothing.

**Exit:** each part is selectable, never darker or brighter than the raster method in a uniform-light test, stable in the fixed scenes, with its cost measured.

## Stage 9: path tracing

The highest-quality method ([design](docs/DESIGN.md#10-path-traced-method)). It requires DLSS Ray Reconstruction; players on other GPUs get the ray-traced method's top tier and the reference mode.

- Opaque pixels start from the G-buffer; everything in front of it (glass, water, emissive and blended models) is traced as real surfaces in up to three layers.
- Direct light is sampled from the light table and shadowed by rays at every bounce; indirect light is one path per pixel ended in SHaRC; resampling of indirect light stays off unless it is shown to suit Ray Reconstruction.
- Ray Reconstruction runs in the slot reconstruction uses today, before depth of field, with particles delivered through its transparency inputs and the skin scattering through its subsurface guide; fog is applied by composition to opaque surfaces and by the main block to the traced layers. Applying fog after Ray Reconstruction is tried in the sandstorm.
- A reference accumulation mode gives the ground truth every other method is compared with.

**Exit:** path tracing is selectable, stable in the fixed scenes, matches its accumulated reference, and its cost is measured against the other methods.

## Surface detail and post-processing

Items from the 2026-12-06 surface and post plan that are not lighting. Level of detail at output width, a longer draw distance (the **Object Distance** slider), the dither, steady depth-of-field edges and the terrain's far shadows are built.

- **Terrain relief.** Heights solved on the player's machine from the terrain's normal atlas, so no files derived from game textures ship.
- **A sharpening slider** for reconstruction.
- **Disc background blur**, if a measurement shows it is worth its cost.
- **Photo mode**: frozen time with a free camera, from the engine's pause and camera calls the test tools already use.

## Lowest priority

- **XeSS.** A fourth upscaler in the existing reconstruction slot, using the same inputs as DLSS and FSR; its headers are under an open license. XeSS frame generation joins it here.
- **Analytical TAA.** Previous-depth and disocclusion checks before any relaxation of its clipping. DLSS and FSR are the methods that matter.
- **Projection coverage.** The three other hull shapes of the light probes (prism, half cylinder, half square; same pass and constants), terrain decals at Native input size, thermography's alternate branch, mirrors and other secondary views.
- **A reactive mask for FSR 3.1.** Captures of reconstruction's input and output on 2026-12-15 show FSR 3.1 removing rain streaks and the flies around the player while the camera is still; DLSS keeps both. DLSS has no such input for current models, and FSR 4 does not need one.
- **A shadow for the flare bomb's light**, which today draws a dark disc under each character while it burns.

## Rules that carry through every stage

- Keep custom work on one D3D12 queue unless a measurement shows a second queue helps; share only boundary images between the APIs.
- The game keeps rendering on D3D11. Our passes run on D3D12 unless they are cheaper on D3D11, as when moving one would add a switch between the APIs or convert inputs that cannot be shared each frame. They are grouped so every method makes two round trips per frame, as the [design](docs/DESIGN.md#31-what-runs-on-d3d11-and-what-runs-on-d3d12) lists pass by pass; a new switch between the APIs needs a measurement that it pays for itself.
- Keep native shaders running on D3D11 until a whole pass moves.
- Hooks stay loaded for the process lifetime; restart to replace or remove them.
- The mod's D3D12 shaders target Shader Model 6.8, checked once when the game creates its swap chain. Optional hardware features beyond it are queried on the device and measured inside the pass that uses them.
- Check each SDK's license before it is added to the repository (SHaRC, NRD, Ray Reconstruction, Streamline, FSR, XeSS; RTXDI only if its experiment is taken up). As read on 2026-12-10: SHaRC, NRD, RTXDI and the DLSS frame generation files are under NVIDIA's RTX SDKs license; Streamline's headers, FSR's headers and XeSS's upscaler and latency headers are under open licenses, with signed binaries under their vendors' terms; XeSS frame generation's headers are not open.
