# MGSV planned rendering design

How the parts that are not built yet are meant to work, and why each was chosen. The [roadmap](../ROADMAP.md) says in which order they are built and what each stage must show. The [architecture page](ARCHITECTURE.md) and the feature guides describe what exists; a part's text moves to its guide when the part is built.

## Rules

- **Path tracing quality is not reduced for the other methods.** Path tracing is designed for the best result. The other methods may reuse its parts, never the reverse.
- **The raster method is the default, and it stays affordable.** It needs a D3D12 GPU, as reconstruction does, but no ray-tracing hardware, and it does not wait for the scene the traced methods need. It may trace in software where that is cheap. Its default tier costs at most about 1 ms of GPU time more than today's Global Illumination; more expensive work belongs to its Ultra tier or to the traced methods.
- **Information before sampling.** The weakness of screen-space lighting is what it cannot see (off-screen light, hidden surfaces, thickness), not how it samples. Seeing more takes rays against the scene, so that work belongs to the traced methods.
- **Each direction counted once.** Linear light, energy conserved, no strength above 100%. Where our lighting has information it replaces the game's ambient light, and where it has none the game's stays. It never adds one on top of the other.
- **Unknown is dark or authored, never bright.** A ray that ends somewhere we know nothing about takes the game's authored light for that place, not the sky.
- **Stored light is recomputed where it can be.** Caches keep what a surface is and light it again from the sun's shadow maps, the light list and the cached bounce light. Stored lit color is used only where nothing better exists.
- **Shaders say what, the engine says when.** A shader's CRC32 is a permanent name, since the game's shaders never change; a shader that many draws share also needs the draw's role, from the targets it binds. Where a pass starts or ends comes from the engine's functions, because a shader that marks a boundary may not draw at all in some settings.
- **Every feature has a Vanilla setting**, and a dependency on another setting is shown in the menu.
- **Measured, not assumed.** Speed is measured at a fixed camera, with frame time and GPU time separated, and image changes are judged side by side. Costs on this page are estimates from published numbers until our measurements replace them.

## What the engine provides

| Input | What it holds | Notes |
|---|---|---|
| G-buffer and depth | Albedo, view-space normal, roughness, specular, material id, depth | Opaque and masked surfaces only. Forward-drawn surfaces use the scene's depth-stencil, not this depth |
| Motion | Composed velocity and a separate object velocity image | The object image marks every visible model whose world matrix the engine set since the last frame: characters (standing ones too), the player, animals and vehicles every frame, doors and physics props only while they move; never buildings, terrain, instanced objects or wind sway |
| Lit scene color | The scene at the start of post-processing, and as it stands at the engine's reflection pass | Both include the sky, forward-drawn models and fog; at the reflection pass there are no reflections, water or particles yet. The engine keeps neither for the next frame, so the mod keeps a copy of the second for its reflections |
| Sun shadow maps | Four 4096 × 4096 cascades in one atlas | Each cascade is a sphere around its slice of the view, and casters are culled to a prism along the sun around the whole view, so they cover the view and little else: the first cascade reaches about 2.5 units behind the camera, the last two not at all. The moon drives them at night; in the gap between sun and moon there are none. They hold the far side of the first closed caster, since front faces are culled unless the mesh is double-sided |
| Local lights | Point and spot lights at the engine's local-light pass; shadow maps for the lights that have them | Many lights are unshadowed. The list holds only the lights drawn this frame, culled to the view. Shadowed lights of one type share one shadow buffer, so after the pass only the last light's map is left |
| Authored light probes | Spherical-harmonic volumes (at most 63 per view by default) plus the sky's, drawn as ambient light | The game's indirect light, baked per time, per weather and per switchable lamp, so replacing it replaces that response too. How well the volumes avoid leaks has not been measured |
| Area reflection cube | One authored cube map per area, chosen by area settings, trigger volumes and the weather script | Does not reflect the live scene |
| Fog image | 128 depth slices; RGB is in-scattered light, alpha is transmittance | Drawn once at the start of the frame. Deferred composition and most forward shaders read it. Particles without a volumetric-fog variant, the scattering effect and the sky apply fog differently or not at all |
| Terrain height | A tile map and a 16-bit height atlas, bound to every terrain draw: 2 units apart near the camera, 1/16 of that resolution for the rest of the map | On the Afghanistan hillside, ground pixels lie within centimeters of it |
| Occluders | Flat polygons placed along walls and cliffs; the engine keeps about six per view, for culling | Too few and too thin to add geometry; not used |
| Forward-drawn surfaces | Sky, emissive and lit forward models, glass, ocean, rivers, particles, liquids | Not in the G-buffer; listed in the [roadmap](../ROADMAP.md#surfaces-the-game-draws-forward) |

## Three lighting methods on one frame

One setting, **Lighting Method** (`Vanilla`, `Raster`, `Ray Traced`, `Path Traced`), together with **Lighting Quality** (`Low`, `Medium`, `High`, `Ultra`), is planned to consolidate Shadows, Indirect Lighting (GI and reflections), Atmosphere (sky, clouds and fog) and Water under one mode switch once Block 1's pass fusions prove measurable savings. **Tone Mapper** (`Vanilla`, `RenoDX`) owns post-scene exposure and Enhanced/convolution bloom, and **Fire** (`FxFireMode`) stays separate so Vanilla fire remains available with RenoDX.

| | Raster (default) | Ray Traced | Path Traced |
|---|---|---|---|
| Needs | Any supported GPU | A ray-tracing GPU and the scene on D3D12 | The same, plus DLSS Ray Reconstruction |
| Direct light | The engine's lights; soft and contact shadows | The engine's lights; ray-traced shadows for every light | Sampled and shadowed by rays at every bounce |
| Diffuse indirect | The screen-space gather with Multiple Bounces; directions it finds open keep the game's ambient light | Per-pixel rays, hits lit from a radiance cache, under the screen-space gather | Paths, ended in a radiance cache |
| Reflections | Screen-space rays, then cube maps and sky | Rays below a roughness cutoff, the pixel's diffuse result above it | Paths |
| Forward surfaces | The game's lighting under our daylight; water traces the screen, glass and liquids mirror the sky's map | Lit from a small world probe volume through the engine's ambient pair; water and glass trace rays | Traced as real surfaces |
| Denoising | NRD | NRD; Ray Reconstruction optional | Ray Reconstruction |

The methods share the material record and BSDF, the light list, the sky model, the screen-space gather (raster and ray traced), the signal formats, and the place of each pass in the frame. Path tracing has separate primary-hit handling, sampling, cache and denoiser, and is free to diverge wherever sharing would cost it quality.

### What runs on D3D11 and what runs on D3D12

The game keeps rendering on D3D11, and replacements of its shaders stay there, because those draws belong to the game. Every other pass of ours is placed by what it gains on D3D12 against what it costs to get there.

**What D3D12 gives a pass:** the features D3D11 lacks (ray queries, and the DLSS, FSR, Ray Reconstruction, NRD and frame generation SDKs); Shader Model 6 (wave operations, 16-bit math, 64-bit atomics, bindless access to every texture and buffer); GPU-driven dispatch counts and explicit barriers; and a compute queue that may overlap the game's graphics work.

**The rule:**

1. A pass that needs a D3D12-only feature runs on D3D12.
2. A pass at a place where a D3D12 block already runs joins the block, unless a measurement shows it is cheaper on D3D11, for example because inputs that cannot be shared would have to be converted each frame.
3. A pass at a place with no block stays on D3D11, unless a measurement shows its D3D12 version saves more than the round trip it would add.
4. Passes that only copy or convert engine images for D3D12 go once the engine creates those images shareable.

**What that gives today:**

- **The diffuse trace stays on D3D11.** The same shader on the same inputs ran slower on D3D12 on an RTX 5080 (2026-12-09), and slower again compiled by DXC. One shader on one GPU is not a rule for the others: a heavy pass that could run on either API is measured the same way before it moves.
- **The fog volume stays on D3D11.** It reads the sun's shadow maps, which cannot be shared and would be converted each frame, and its output is the engine's 3D volume, which Proton cannot share. In the path-traced method it is in the block, which fogs the traced layers from it.
- **Contact shadows stay on D3D11.** They feed the game's light draws, before the main block. Ray-traced shadows replace them in the traced methods.
- **Reconstruction's input preparation and the output-size post-processing helpers stay on D3D11.** The first is small, and its depth would still have to be converted there. The others run inside the game's post-processing, where no block runs.

**What a switch costs.** D3D11 hands work to D3D12 and then waits for its result. The D3D11 timeline then sits idle longer than the D3D12 work takes, most in scenes bound by the CPU, and the signal that starts the hand-off makes the driver submit everything queued so far. Work that D3D11 never waits for costs neither. So:

1. **One block per place, one round trip per block.** Everything D3D12 does at a place is recorded into one submission with one signal and one wait.
2. **Work with no D3D11 input runs independently.** Updating the scene for ray tracing takes its inputs from the CPU or from D3D12's results. It is submitted as soon as they exist, and the block that needs it waits on D3D12's side.
3. **Last frame's image instead of a second block.** Reflections need lit surfaces, and they need what deferred composition decides about each receiver, which runs after the main block. So the rays and their denoising run in the main block and read last frame's scene, and the engine's reflection pass applies composition's receiver data to a finished texture. The cost is one frame of delay in what moving objects reflect. If that shows on characters and vehicles, which have not been compared yet, reflections go back to a block of their own and the frame makes three round trips.
4. **Whole passes move, not pieces.** In the traced methods one D3D12 pass replaces the engine's lighting draws, instead of a switch for each light.
5. **Overlap is measured, not assumed.** At reconstruction's hand-off the two APIs' work ran one after the other on D3D12's direct queue; a compute queue has not been tried.

Every method makes **two round trips a frame**: **Block 1** (the main lighting block) and **Block 2** (reconstruction and post-filter processing). Frame generation adds a one-way hand-off at the end.

**Block 1 (the main block)** runs at the diffuse hand-off, before the first skin scatter, where the G-buffer, depth, motion, the sun's shadow maps and the engine's direct light are complete. Shareable engine targets (`D3D11_RESOURCE_MISC_SHARED_NTHANDLE`), trimmed `gtvbgi_source` copy outputs, the shared terrain shadow sweep across Direct Shadows/Water/Fog, fused `gtvbgi_temporal` + NRD input packing, and Tier B's `fog_near_temporal` pass are already built; retiring the standalone D3D12 sky table submission fallback and cross-API overlap remain open. D3D11 does not share depth-stencil resources, so depth and shadow maps have to be converted, and of the sun's atlas only the cascades the block reads. The engine draws its fog image at the start of the frame and deferred composition is its first reader, so the block can overwrite it.

**Block 2 (reconstruction and post-filter)** runs at `DgDx11::StartPostFilter` on the existing second D3D12 submission. Reconstruction (on unexposed linear HDR), `temporal_depth`, `scene_pyramid`, FFT bloom + near-field optical glare + temporal EMA, post-scene exposure apply, and `rain_layer` compositing inside `encode_reconstruction` are already built with no extra API round trip; retiring depth of field's `steady_far_edges` history remains open.

| Pass | Raster | Path Traced |
|---|---|---|
| Scene update for ray tracing | — | D3D12, independent |
| G-buffer | D3D11 | D3D11 |
| Ambient and direct light | D3D11, the engine's draws with our shadows | D3D12, Block 1 |
| Fog volume | D3D11 (or D3D12 where measured faster within 2D sharing) | D3D12, Block 1 |
| Diffuse trace | D3D11 | D3D12, Block 1 |
| Sky tables, fused diffuse temporal and denoising, reflection rays and denoising | D3D12, Block 1 | — |
| Traced glass and water layers | — | D3D12, Block 1 |
| Skin scatter, composition with fog, sky, particles | D3D11 | D3D11, with the traced layers composited after the sky |
| Reflection composite, the copies kept for the next frame, water | D3D11 | — |
| Reconstruction, temporal unjittered output-size depth, FFT bloom, exposure apply | D3D12, Block 2 | D3D12, Block 2 (Ray Reconstruction) |
| Remaining post-processing, HUD | D3D11 | D3D11 |
| Frame generation and presentation | D3D12, no return | D3D12, no return |

The ray-traced method is the raster column with ray-traced shadows and the direct light computed in the main block. The engine's light draws and its local-light shadow maps are then skipped. The sun's shadow maps stay as long as forward shaders read them.

**Shader model.** The mod's D3D12 shaders target Shader Model 6.8, the newest model that both RTX 20-series GPUs and the Steam Deck (vkd3d-proton) report, on the D3D12 runtime built into Windows. Shader Model 6.9 (NVIDIA only) and work graphs (not on the Deck) are not used. A newer runtime through the Agility SDK's device factory has not been tried.

**Sharing between the APIs.** Every shared image is to be a `Texture2D` in a format that every shared-resource tier guarantees (RGBA8, BGRA8, RGB10A2 or RGBA16F): the Deck reports tier 0, and under Proton only 2D textures can be shared. Images shared today in other formats are packed into an allowed one, or stop being shared as the block grows. Whether the mod's D3D12 path works on the Deck has not been tested.

**Why the block does not reach from the start of the frame to reconstruction.** That would mean porting most of the engine's renderer: the G-buffer (about 220 material shaders, terrain, foliage, decals, rain, skin), the shadow maps the forward shaders read, and about 130 particle shaders with liquids, heat haze and camouflage. It would have to reproduce every effect the game draws and give up the rule that primary surfaces keep the game's materials, to save the remaining round trips. So the block grows only where a pass is worth replacing anyway. Two experiments for the path-traced stage could shrink its D3D11 part:

- **Transparent effects as a layer.** Most particles do not read the lit scene, so the game could draw them into a separate premultiplied layer while D3D12 computes the lighting, and Ray Reconstruction takes that layer through its transparency input. The few that refract the scene would draw after reconstruction or read last frame's image.
- **Traced primary surfaces per material class**, where the path tracer's materials are shown to match the G-buffer's.

## Raster method

The raster method lights the scene from what the current frame shows and keeps the game's authored ambient light in the directions the screen leaves open. How it works is in the guides for [indirect light](../lighting/indirect/README.md), [reflections](../lighting/reflections/README.md) and [shadows](../lighting/shadows/README.md). A source that leaves the screen stops lighting the scene, hidden surfaces neither block nor bounce, and forward-drawn lamps contribute nothing. A better estimator on the same data cannot fix that.

**Planned for the gather:**

- A pyramid that stores the nearest surface's depth together with its source light, so one read gives both, and fewer steps where the pyramid makes them redundant.
- A test of whether a D3D12 gather started right after the G-buffer overlaps the game's shadow and light draws. The trace moves only if the overlap gains more than it loses there.

**Planned for reflections:**

- Variable ray density: one ray per pixel where the surface is sharp enough to need it, one per 2 × 2 pixels elsewhere, rotating over four frames. It saves trace time only; NRD costs the same. It starts with NRD's reconstruction of skipped pixels. If that is noisier than today, a reuse pass gives each pixel its neighbors' hits, weighted by its BRDF over the neighbor's PDF.
- Real rays stay at every roughness. In the captured scenes half of the receivers have a roughness between 0.4 and 0.6 and only 2.5% are above 0.7, which low-resolution light from probes cannot represent.

**Quality tiers.** Lighting Quality maps to the gather's resolution and step count and to the reflections' ray density. High, the default, matches or beats today's default against a converged reference; Low and Medium cost less, and Ultra is measured, not bounded. A part that does not fit its tier's budget moves up a tier or to the traced methods.

**Considered and not chosen:**

- **A memory of the scene with a world probe grid** (built in November 2026 and removed; `b3dd739b4` in the history). Interpolating between probes leaked light around corners, the visibility tests that stopped it flickered as the memory changed, and the result changed visibly while walking. Its one gain was darker enclosed interiors, which real rays give without such tests.
- **Per-pixel ReSTIR on screen rays.** Its samples can only land on what the screen shows, reused samples cannot be checked properly without real rays, and its output is correlated and still needs a denoiser.
- **Radiance cascades.** Noise-free, but free-camera 3D prototypes flicker as the camera moves, and published world-space ones cost far more than the budget.
- **Voxel cone tracing.** Prefiltering mixes a thin wall with the air around it, so it leaks by construction, and it needs solid voxelization that depth views cannot give.
- **An irradiance volume alone.** It has no contact detail and leaks through walls thinner than its probe spacing.
- **Light propagation volumes from the sun's shadow maps.** Low-frequency only, no secondary occlusion, and light bleeds through thin walls.

## Atmosphere

**The physical medium.** The fog and the clouds are lit from the same pieces as the sky: the frame's light record (the sun's true direction, the shadow-casting light's, sun color, sky light, exposure), the phase functions and a multiple-scattering table. The game's three scattering terms are read as one medium that scatters the sun's color and the sky's light by direction. The clouds are relit with the light record and the fog's phase function. The game authored its surface light, drawn sky and fog separately, and [fog lit by the light on surfaces](../atmosphere/fog/README.md#constraints) outshone its sky, so this had to wait for the physical sky.

**The game's painted shafts.** The light shafts under the African canopy are not fog. They are soft, additive sprite cards, fixed in place and blind to the shadow maps: in the captured frame, 11 draws of `Prim_Poly_Softblend_DL_VF` with one 128 × 128 texture. Real single-scattered shafts at the game's clear-weather density are far weaker (an estimate from that frame's fog constants). So the cards are kept, and each card pixel is multiplied by the fog volume's sun visibility at its depth, as the lit particles are. The same shader draws other sprites with other textures, so the cards are found by their texture; its path hash, `0x156a2f9f5bd8f512`, is known from one place and has to be confirmed at a second.

## The scene on D3D12

Ray tracing needs the scene outside the camera's view:

- **Static geometry and instances** from the engine's model resources and scene object lists, not from its per-view lists, which are culled to the camera. Each mesh's role (opaque, masked, forward, shadow-only stand-in) comes from the flags the engine uses to route it to a pass.
- **Terrain and vegetation** from the engine's height data and placement lists.
- **Skinned characters** from the engine's bone matrices, read at the end of the render build, when this frame's are written and the scene lists are locked. A compute pass applies them and keeps last frame's positions for motion. The draws' uploads hold only what is in view, and by the time the trace runs the engine is already recording the next frame.
- **Materials at a hit**: a simplified record (base color, roughness, emission) from the textures the G-buffer uses, which is standard practice for secondary hits.
- **The forward set**: glass, water, emissive models and other blended meshes, flagged so they can be traced apart from opaque geometry.
- **Foliage and other alpha-tested geometry**: alpha tests in the trace, and opacity micromaps where the GPU supports them. Alpha testing is expected to be the main cost.
- **Lights**: the engine's list, including the authored boxes that confine some lights, plus emissive triangles for models with no engine light.
- **Acceleration structures**: static meshes built for fast tracing and compacted; skinned meshes refit only while they move and rebuilt once they settle; the top level rebuilt every frame. Memory is budgeted from what the GPU reports free, not from fixed pools.

The first deliverable is a debug view that traces primary rays and compares depth and material against the G-buffer. Ray origins for G-buffer pixels are placed on the traced triangle under the pixel where one is found, because plain normal offsets are reported to leak at this game's scale.

## Ray-traced method

The raster method with real rays wherever a ray helps, on any ray-tracing GPU, denoised by NRD.

- **Shadows and direct light.** The sun gets one ray per pixel toward its disk, along the true sun. Every local light can cast a shadow: one light is chosen per pixel from an explicit light table, guided by where earlier frames found light, and tested with one ray. The engine's lighting math is kept, so only visibility changes. RTXDI's ReSTIR direct lighting is an experiment only: Ray Reconstruction expects independent samples, and few lights reach each place in this game.
- **Diffuse indirect.** Per-pixel ray queries at the gather's ray budget, hits lit from SHaRC, a world-space radiance cache that holds diffuse light only and is built first. The result goes through the raster method's spherical-harmonic output and NRD, with NRD's history confidence computed in the cache's update pass. The screen-space gather stays as the near layer, because not every small detail is in the acceleration structure: the blockers it finds light the directions they cover, and the rays light the rest in place of the game's ambient light. Screen probes (one per 16 × 16 pixels, 8 × 8 directions each) are the alternative if per-pixel rays miss their noise gate.
- **Reflections.** One GGX ray per pixel below a roughness cutoff found by a sweep against the reference: the screen first, then a ray query, with hits lit by the sun and the light table with shadow rays, plus the cache. Above the cutoff, the pixel's diffuse spherical harmonics.
- **Forward surfaces and particles.** Every lit forward group except the oceans gets its up and down ambient colors from one engine function (`ApproximatedLight::SetLightSearchResult`), which the mod already hooks for daylight. Rewriting the pair there makes them follow the scene's light with no shader replaced. The pair comes from a small world probe volume that is traced and scrolled with the camera; outside it the engine's pair stays, and G-buffer pixels never use it. SHaRC cannot serve here: it is keyed by surfaces and holds nothing at a point in the air.
- **Water and glass** trace their reflection and refraction from the surface record, which gains the reflection's weight, normal, roughness and hit distance. This brings what the raster method cannot show steadily: a sharp reflection of the platforms in the sea, how much of the sky they hide from each place on it, and light on the spray at a waterfall.
- **Emissive forward models.** Lamps, signs and screens are unlit and write only the scene's depth-stencil, so no screen ray finds them. Where an engine light sits at the same lamp, that light already lights the surroundings, and counting both would double it. Elsewhere the model becomes a separate light, placed from its world bounds and colored from its material. The pairing is decided once per model and shown in a debug view.
- **Fog.** Sun, sky and local-light visibility in the volume from one ray per cell per frame, so every local light can cast shafts, and its ambient light from the probe volume. Rays that hit surfaces take the fog from the fog model in closed form; nothing is marched inside ray shaders.
- **Water caustics.** The water surface is rasterized from the sun, one refracted ray per texel, and the hits are deposited as footprints into a cascaded map in light space that any point under water can read, including off-screen path vertices. Glass caustics are dropped: flat panes focus nothing.

## Path-traced method

The highest-quality method. It requires DLSS Ray Reconstruction, which denoises and upscales in the slot reconstruction uses today, before depth of field. Players on other GPUs get the ray-traced method's top tier and the reference mode.

- **Primary surfaces.** Opaque pixels start from the G-buffer, which keeps the game's materials, decals, animation and motion vectors. Everything in front of it is traced: a camera-ray segment from the eye to the G-buffer depth against the forward set, whose hits reflect and transmit as real path vertices, in up to three layers per pixel. A debug mode compares true primary rays with the G-buffer.
- **Direct light** at every path vertex: one shadow ray toward the sun's or moon's disk, the ray-traced method's guided light table for local lights, and the sky's environment map, importance sampled without the sun.
- **Emissive surfaces** are in the acceleration structure so rays find them, and models with no engine light become sampled emitters. A model paired with an engine light stays visible to the camera and in reflections but is not counted again as a light.
- **Indirect light.** One path per pixel, the lobe chosen by chance, ended in SHaRC after a set number of diffuse or glossy bounces. The first hit is always lit fresh and the cache only ends a path, so no two histories are stacked. Turning the cache off must stay possible: that is the correctness reference.
- **Resampling is off.** NVIDIA's reference path tracer ships with reuse off under Ray Reconstruction. It is tried later only if it is shown to suit it.
- **Transparency.** Particles stay rasterized, lit from a volume the tracer fills, and reach Ray Reconstruction through its transparency inputs; skin scattering uses its subsurface guide. Deferred composition fogs opaque surfaces, and the main block fogs each traced layer at the layer's depth. Applying fog after Ray Reconstruction is tried in the sandstorm.
- **Other denoisers.** The tracer keeps its outputs split (direct and indirect, diffuse and specular, with hit distances). No SVGF is planned: NRD runs on any GPU and is already integrated.

## Settings

Most players only pick a preset. Each feature has one mode switch, and any further control is a quality tier or the strength of one part. Raw algorithm values are not added as player settings, because they give resolution-dependent results; existing ones stay until the pass they tune is replaced, and Path Tracing's Custom preset exposes bounce and path counts. The built controls are listed in the feature guides. The new ones:

| Control | Key | Values | Default |
|---|---|---|---|
| Lighting Method | `LightingMethod` | Vanilla, Raster, Ray Traced, Path Traced | Raster |
| Lighting Quality | `LightingQuality` | Low, Medium, High, Ultra (gather resolution/steps, reflection ray density, fog froxel quality, contact shadow limit, water panorama/caustics) | High |
| Local Light Shadows (Advanced) | `DirectLightingLocalShadows` | Vanilla, All Lights (needs ray tracing) | Vanilla |
| Temporal Reconstruction Mode | `FxTemporalReconstructionMode` (existing) | gains DLSS Ray Reconstruction: selectable under Ray Traced, forced under Path Traced | unchanged |

Path Tracing, enabled under the Path Traced method. The preset sets the rest, and changing any of them selects Custom:

| Control | Key | Values | Default |
|---|---|---|---|
| Preset | `PathTracingPreset` | Performance, Balanced, Quality, Ultra, Custom | Balanced |
| Bounces | `PathTracingBounces` | 1 to 4 diffuse or glossy bounces traced before the cache answers | 2 |
| Mirror and Glass Depth | `PathTracingSpecularDepth` | 2 to 16 mirror or glass interactions per path | 8 |
| Radiance Cache | `PathTracingRadianceCache` | Off, On | On |
| Light Sampling | `PathTracingLightSampling` | Guided (fixed until a second sampler exists) | Guided |
| Indirect Resampling | `PathTracingIndirectResampling` | Off (fixed until resampling is shown to suit Ray Reconstruction) | Off |
| Paths per Pixel | `PathTracingPathsPerPixel` | 0.75, 1, 2 | 1 |
| Reference Accumulation | `PathTracingReference` | Off, or 64 to 4096 frames while the camera is still | Off |

- Under Path Traced, Lighting Quality is disabled, with a note that path tracing replaces it.
- Once Block 1's pass fusions prove measurable gains, Shadows, Global Illumination, Sky, Fog and Water consolidate into `LightingMethod` (and Fog drops its restart requirement if the unconditional enlarged fog volume matches Vanilla).
- `LightingQuality` retires the raw sampling knobs (`DiffuseResolution`, `DiffuseSearchDirections`, `DiffuseSamplesPerSide`) and any separate fog quality control, while `(Advanced)` strength sliders stay.
- Enhanced and convolution bloom tie to `ToneMapType == RenoDX` (retiring `FxBloomType` and keeping `FxBloomStrength`); `FxFireMode` stays separate so Vanilla fire remains available with RenoDX.
- `LightingMethod`, `LightingQuality` and the `PathTracing` keys cover direct and indirect light together, so the key-prefix rule in the mod's `AGENTS.md` gains a stated exception when they are added.
- Each feature's Advanced section shows its measured GPU time, and the traced methods add debug views for the acceleration structure against the G-buffer, the rays, the radiance cache and emitter pairing.
- There is no material control until a lobe shape passes a side-by-side.

## Validation

- **Uniform light.** In a scene lit by one constant color every integrator must return that color: the gather, the reflection chain, the forward lighting function, the fog volume and each traced method.
- **Against the reference.** Once path tracing exists, its accumulated reference is what the raster and ray-traced methods are compared with, scene by scene.
- **Turn-around test.** With the camera turning away from a sunlit wall or a lamp, the bounce light must stay. Screen-space GI fails this.
- **Leak tests.** A dark interior beside a bright exterior, entered for the first time and after looking around.
- **Fixed scenes for cost.** The ACC title, the Afghanistan hillside, and Mother Base by day, at night and in rain.

## Folders to come

| Folder | Holds | Stage |
|---|---|---|
| `raytracing/` | The scene on D3D12: geometry, skinning, acceleration structures, materials at a hit | 7 |
| `lighting/traced/` | The ray-traced method | 8 |
| `lighting/paths/` | The path tracer | 9 |

The code is already split so that stage 8's rays replace the screen searches in `lighting/indirect/trace/`, `lighting/reflections/runtime.hpp` and `water/river_mirror.hlsli`, and the denoisers, the application and the composite stay. The folder rules are in the [architecture page](ARCHITECTURE.md#folders).

## HDR Enhanced Depth of Field

This is the planned replacement for the current Enhanced DoF, which already authors Vanilla Extra High scatter on the encoded reconstruction output. The new path keeps Extra High’s camera language, blurs linear HDR, and shares Block 2 work with bloom. It is not built yet.

### Locked look

- Keep thin-lens CoC, Extra High adaptive aperture, blur onset, Limited Scatter clamps `3/10` at 1280-wide, Full Scatter up to `255`, near/far split, circular discs, energy `1 / (pi * r^2 * 0.93)`, and coverage composite.
- Blur the linear HDR scene. Do not sRGB-decode the encoded output, and do not rebuild highlights from `alpha^2 * 32`.
- Gameplay discs may be brighter than Vanilla Limited Scatter. That brighter HDR look is accepted.
- The sample pattern may stay scatter-as-gather. Radius, onset, and near/far rules may not change.
- Bloom and DoF toggles stay independent. Enhanced bloom still needs RenoDX tone mapping. Enhanced DoF does not.

### Record time and execute time

MGSV records deferred lists, then executes them. `StartPostFilter` cuts the post list. List 2 then records the exposure meter, bloom, DoF, and `DRAW2D_SHRINK`. `HookDofMainExec` and `HookDofDraw` run at that record time, promote Extra High, capture scatter parameters, and skip native scatter draws. Block 2 executes later, after the scene list and before List 2. Enhanced DoF in Block 2 is valid only because those parameters were already captured.

If `HookDofDraw` never bypasses, Block 2 must not run DoF. `TryGetBypassedParams` already requires that bypass. Gameplay DoF Off still leaves `UserEnable` untouched, so a scene that does not draw DoF stays sharp.

### Target Block 2 order

One D3D12 submission, no extra API round trip:

1. Reconstruct unexposed linear HDR.
2. Build `temporal_depth`.
3. If bloom or Enhanced DoF is on, build the linear working image: multiply by post-scene exposure, sRGB-encode, add `rain_layer` in sRGB, decode back to linear.
4. If bloom is on, build `scene_pyramid` from that working image and run FFT bloom. The pyramid does not add rain again.
5. If Enhanced DoF is on, build CoC and tiles, split near/far, blur, and composite onto the working image.
6. Encode once to the game’s sRGB scene and copy scene alpha.
7. List 2 continues: exposure meter, Vanilla bloom if FFT bloom is off, skipped native DoF, shrink composite, motion blur, LUT, tonemap, UI.

When Enhanced DoF is off, encode stays the current path: exposure, sRGB, rain in sRGB. Vanilla DoF still reads that encoded scene.

### Working image and rain

`rain_layer` is exposed sRGB-encoded additive rain, matching `DrawParticle`. It is never added in linear light.

The working image is the linearized result of that sRGB blend. DoF and the pyramid read it. TAA history stays unexposed linear and is never the DoF target. DLSS, FSR, and XeSS `linear_output` also stay unexposed; the working image is a separate texture.

Near-camera rain belongs in the working image so DoF can defocus it. Lens droplets and sprite flares do not. Those draw into `DRAW2D_SHRINK` and composite onto the scene after the DoF slot.

Solar headroom stays on the bloom pyramid only. Encode and DoF stay on the same scene the later sRGB passes would show. A restored sun in DoF, with no matching restore in the sharp pixels around it, would change the shot.

### Encode

Encode is the last Block 2 store.

- Enhanced DoF off: current encode, including rain in sRGB.
- Enhanced DoF on: sRGB-encode the DoF result only. Do not add rain again.
- Always copy scene alpha. Enhanced DoF no longer needs it for highlight rebuild. Keep the copy until a later pass is proven not to need it.

Analytical TAA currently encodes inside the resolve. Split that: TAA writes linear history and, when post needs it, the working image. Encode moves after DoF.

### Shared guides

Build once from `temporal_depth` and the captured camera values: signed CoC, 16x16 tiles with max near CoC and max far CoC. Later Enhanced motion blur can add max velocity to the same tiles. DoF and motion blur keep separate kernels.

DoF still builds its own near/far mips. `scene_pyramid` is averaged color and cannot replace the CoC split.

### Passes that stay after Block 2

| Pass | What it needs from Block 2 |
|---|---|
| Exposure meter | Nothing from scene color. It reads diffuse light. |
| Vanilla bloom | Encoded scene. If Enhanced DoF already ran, this blooms the DoF’d scene. Current Enhanced DoF already has that order. |
| FFT bloom | Applied at tonemap, after DoF, matching Vanilla’s bloom combine. |
| Native DoF | Skipped when Enhanced DoF bypassed it. |
| `DRAW2D_SHRINK` composite | Encoded DoF result. Composite stays after the DoF slot. |
| Motion blur | Encoded scene after shrink composite. |
| Tonemap | Encoded scene plus bloom. |
| UI and `GammaControl` | Later. |

No scene-writing shader runs between Block 2 and the native DoF slot except Vanilla bloom, and that writes bloom images, not the scene.

### Toggle combinations

| Bloom | Enhanced DoF | Block 2 |
|---|---|---|
| Off | Off | Reconstruct, encode with rain, then Vanilla DoF and Vanilla bloom |
| On | Off | Working image, pyramid, bloom, encode with rain, then Vanilla DoF |
| Off | On | Working image, HDR DoF, encode without a second rain add, skip native DoF |
| On | On | Working image, pyramid, bloom, HDR DoF, encode without a second rain add |

`RecordPostProcess` cannot stay gated only on bloom. The working image and, if bloom is on, the pyramid must still build when only one of the two effects is on.

### Fallback, replay, and fill-only

If reconstruction fails or a list is replayed, native DoF was already skipped at record time. `CopyNative` fills the encoded output, then fallback DoF must still run. That path has no reconstruction linear image. Decode the copied encoded scene to linear, blur, and encode. Do not rebuild highlights from alpha.

Fill-only scenes already skip Enhanced DoF. Leave that as it is.

If Enhanced DoF is toggled off while a bypassed scene is still queued, keep the current rule: already-bypassed scenes still run Enhanced DoF, because native draws were already skipped.

### Failure cases that must not ship

- Block 2 writes linear DoF and skips encode. List 2 then reads the wrong domain.
- Rain is added in the working image and again at encode.
- Rain is added in linear light.
- DoF writes TAA history.
- Encode runs before DoF, then DoF reads the encoded scene again.
- Fallback leaves a bypassed scene with no DoF.
- `DRAW2D_SHRINK` droplets are folded into the working image and then blurred.
- Bloom’s FFT result is used as the DoF kernel.
- CoC, onset, or clamps change with the HDR move.

### Files

| File | Change |
|---|---|
| `reconstruction/d3d12.hpp` | Shared post order, working image, encode after DoF, fallback decode path |
| `reconstruction/analytical/mgsv_taa.cs_6_8.hlsl` | Stop encoding in the resolve |
| `reconstruction/analytical/runtime.hpp` | Call the shared post order |
| `reconstruction/fsr/runtime.hpp`, `dlss/runtime.hpp`, `xess/runtime.hpp` | Delay encode |
| `reconstruction/encode_reconstruction.cs_6_8.hlsl` | Encode the DoF result; skip rain when DoF already blended it |
| `postprocess/scene_pyramid.*` | Read the working image; drop the pyramid rain add |
| `postprocess/depth_of_field/enhanced.hpp` and `dof_*.hlsl` | Linear input and output; drop highlight rebuild |
| `reconstruction/README.md`, `notes/postprocessing-and-ui.md`, `docs/ARCHITECTURE.md` | New order and HDR rule |

### Build order

1. Add the working image and a no-op DoF slot. Encode after that slot. The picture must match current encode.
2. Point DoF at the working image, drop the highlight rebuild, composite linear, then encode.
3. Split Analytical TAA encode out of the resolve.
4. Make fallback decode, blur, and encode.
5. Build the pyramid from the working image when bloom is on, even if DoF is off.
6. Only after that, consider denser discs or Full Scatter layered convolution.

### Check

- Gameplay Extra High: focus, onset, and `9/30` px radius still match Vanilla. Discs may be brighter.
- Cutscene Full Scatter: large discs, no alpha rebuild.
- In-focus subjects stay sharp. Far windows become discs. Near blur covers the background.
- Near-camera rain defocuses with the scene. Lens droplets stay a later overlay.
- Bloom still reaches tonemap.
- Enhanced DoF off: native DoF unchanged.
- Bloom off, DoF on: DoF still runs.
- Reconstruction fallback and replay still produce DoF.
- Compare Vanilla, current Enhanced, and HDR Enhanced at Mother Base windows, a close-up, rain, and a cutscene.

### Out of scope

- Changing CoC, aperture, or onset
- Using bloom’s glare image as DoF
- Shipping Enhanced motion blur
- Shipping Full Scatter FFT convolution

## Open questions

- How often the engine skips drawing the cascades while keeping their matrices.
- Whether the G-buffer pass slows down when its targets are created shareable in a scene with a heavy G-buffer. At the ACC title, whose G-buffer is small, it did not.
- The world bounds of forward-drawn emissive models, needed to pair them with engine lights, and how bright they are next to those lights. Their shaders output an authored color times the exposure, so their values may not be on the scale of light intensities.
- Whether local-light shadow maps also store the far side of their casters.
- What selects which of two identical shader hashes the game runs; ports are registered under both.
- The licenses of SDKs not yet in the repository ([roadmap](../ROADMAP.md#rules-that-carry-through-every-stage)).

## How each claim is known

- **What the engine provides** was read in the game's shaders and executable and checked against RenderDoc captures of the unmodified game (2026-11-20 and 2026-11-21). That the cascades hold casters' far sides rests on 60 sampled shadow draws, 56 of which cull front faces.
- **The rules for D3D11 and D3D12** were measured on one RTX 5080. The sharing rules come from Microsoft's documentation.
- **SHaRC's update and termination rules and RTXDI's contents** were read in their documents. Screen probes, published costs, the Ray Reconstruction guide's input rules and what shipped path-traced games expose were reported from primary sources and not read again. So were the warnings about normal offsets and alpha testing.
- **Not tested yet:** the split between the near layer and the rays, the pairing of emissive models with engine lights, the ambient pair from a probe volume, and every cost estimate.
