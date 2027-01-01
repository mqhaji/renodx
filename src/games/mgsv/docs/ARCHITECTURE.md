# MGSV rendering architecture

Which file owns what, the order of a frame, and the rules that several features share. How a feature works is in its [guide](../README.md#guides), and the [render map](render-map.html) shows every stage and job of a captured frame.

## Files

Each feature's folder is described by the guide in it. This table covers the rest.

| File or directory | Responsibility |
|---|---|
| `addon.cpp` | Settings storage, the assembled menu, ReShade events, and device cleanup |
| `settings.hpp` | The menu's general controls (including Fire), Reset All and Preset Off. Each other feature's controls are in its folder's `settings.hpp`, except Bloom's, which live in `postprocess/bloom/bloom.hpp` |
| `shared.h` | The one settings layout that C++ and HLSL share |
| `shaders.hpp` | Which shaders are replaced, and what runs at their draws and dispatches |
| `licenses.hpp` | The third-party notices shown below the settings |
| `engine/build.hpp`, `engine/image.hpp` | Every address and structure field of the executable the mod relies on, and the check of them at startup ([engine table guide](../engine/README.md)) |
| `engine/shader_names.hpp` | Names for the game shaders that feature code recognizes, taken from their debug information |
| `engine/views.hpp` | Which renderer and view each command list belongs to |
| `engine/module_check.hpp` | Answers the engine's startup check of the Direct3D functions, so the game starts with ReShade from an unedited executable |
| `engine/render_targets.hpp` | Has the engine create its color targets as RGBA16F ([below](#render-targets)), and gives reconstruction the current scene, depth and velocity images |
| `engine/motion_vectors.hpp` | Keeps the engine drawing motion vectors without the game's motion blur, and reports each camera-velocity pass to the lighting history |
| `engine/post_filter.hpp` | The point where the engine starts a view's post-processing |
| `engine/game_frame.hpp` | The main loop's frame start and the build and submission of its command lists, which number the frames for Reflex and Streamline |
| `engine/draw_2d.hpp` | Gives each draw of the 2D renderer its object, which tells UI from the rest |
| `engine/local_lights.hpp` | The start of the engine's local-light pass, its light list, and each light's clipping box |
| `engine/fxaa.hpp` | Skips the game's FXAA while temporal reconstruction is on |
| `engine/sun_steps.hpp`, `engine/shadow_range.hpp`, `engine/level_of_detail.hpp` | Move the sun and moon smoothly ([shadows](../lighting/shadows/README.md#sun-movement)), and set the reach of the cascades and of objects' detail ([draw distance](../draw_distance/README.md)) |
| `engine/sky_state.hpp` | The engine's sun, moon, weather, sky level and fog exposure, and the light it hands to forward draws |
| `engine/exposure.hpp` | Holds scene rendering at a fixed exposure scale (`SCENE_SCALE`) while post-scene exposure is active, records true exposure per scene, and keeps fog and the light meter on true exposure |
| `engine/particle_materials.hpp` | The list of which particles burn, and which are shards of glass |
| `engine/river_scroll.hpp` | The latest scroll steps of the river textures, and the rain's strength |
| `rendering/inputs.hpp` | The selected device and swap chain, and the G-buffer and motion views kept from the game's draws |
| `rendering/producer_records.hpp` | Records of the camera, motion, diffuse copy, light source and material table, in the order the game submits them |
| `rendering/camera_state.hpp` | The camera each scene was set up with, and the previous one that passes reproject against |
| `rendering/surface_record.hpp` | FP32 surface depth and flow written by rivers (Enhanced) and the Fourier ocean (whenever reconstruction is on) for reconstruction |
| `rendering/submission.hpp` | Cuts a recorded command list where a feature schedules a job, and runs the job when the game executes the list |
| `rendering/d3d11_state.hpp`, `rendering/d3d11_resources.hpp`, `rendering/live_shaders.hpp` | Saved and restored D3D11 state, the images, samplers and compute shaders that the added passes set up alike, and live shader swaps |
| `rendering/game_shader_common.hlsli`, `rendering/geometry.hlsli`, `rendering/depth_trace.hlsli` | The constants and library functions the game's pixel shaders share, position reconstruction, and the depth-pyramid ray march of the reflections and the water |
| `rendering/terrain.hpp`, `rendering/terrain.hlsli` | The terrain's heights, kept from the game's terrain draws for the fog and the terrain's sun shadow |
| `rendering/scene_copy.hpp`, `rendering/linear_light_blend.hlsli` | A copy of the scene for ports that blend with it in linear light: clouds, flames and glass |
| `rendering/motion.hlsli` | The precise form in which ports write motion while reconstruction is on, and how to read both forms |
| `rendering/random.hlsli` | Random numbers for noise that must not repeat |
| `rendering/probe_api.hpp`, `rendering/probe_controls.hpp`, `rendering/d3d12_timing.hpp`, `rendering/cpu_timing.hpp`, `rendering/d3d12_capture.hpp`, `rendering/d3d12_dred.hpp` | What the [lighting probe](../../mgsv_lighting_probe/README.md) can read, change, capture and time (including DRED breadcrumbs). Zero cost unless requested |
| `rendering/rain_layer.hpp` | Direct-shared `RGBA16F` post-reconstruction overlay for near-camera rain streaks (`Primitive_TppFxRain_Boost`). Encode adds it in sRGB when bloom and Enhanced DoF are both off; otherwise the working image blends it in sRGB |
| `rendering/texture_maps.hpp` | What a compute pass makes once from one of the game's textures: where a cube map shows sky, and what the levels of a river's normal map lose |
| `materials/` | The material record, the BRDF, the ports of the materials that bake a cube map into albedo, and the wetness model ([material contracts](../materials/README.md)) |
| `lighting/native/` | Ports of the game's ambient and direct light draws: one source for the local lights and one for the sun and moon |
| `lighting/compose/` | The game's deferred composition with its fog and early tone curves. `specular_composition.hlsli` composes the light with Global Illumination on Enhanced |
| `lighting/indirect_lighting_mode.hpp` | The one check that decides whether a view gets Enhanced indirect lighting |
| `atmosphere/medium.hlsli`, `atmosphere/settings.hpp`, `atmosphere/rain_cover.hlsli` | The shared physical atmosphere medium math (HG-Draine Mie phase, Wrenninge multi-scattering, volumetric beam restoration, no cbuffer register bindings), unified `AtmosphereMode` / `AtmosphereDebugView` controls, and the rain-shelter lookup |
| `atmosphere/fog/near_field.hpp`, `fog_near_march.cs_5_0.hlsl`, `fog_near_temporal.cs_6_8.hlsl` | Tier B half-res D3D11 near-field volumetric raymarch (`0..140 m`) paired with Block 1's D3D12 SM 6.8 temporal/bilateral filter over shared `RGBA16F` + `RGBA32F` targets, with bridge drains before teardown or resize |
| `postprocess/scene_pyramid.hpp`, `postprocess/bloom/`, `postprocess/depth_of_field/`, `postprocess/motion_blur/` | Shared Block 2 SM 6.8 linear HDR scene mip pyramid (`1/2..1/16`) built from the exposed working image, FFT/near-field optical glare bloom with solar-edge headroom and temporal EMA, Enhanced Depth of Field (`enhanced.hpp`, `dof_*.cs_6_8.hlsl` D3D12 SM 6.8 compute pipeline), and ports for output-size post-processing ([bloom guide](../postprocess/bloom/README.md), [reconstruction guide](../reconstruction/README.md)) |
| `reconstruction/xess/`, `presentation/xess.hpp`, `presentation/antilag2.hpp`, `presentation/low_latency.hpp` | Intel XeSS SR/FG, Intel XeLL, AMD Anti-Lag 2, and unified Low Latency Mode dispatch alongside DLSS/Streamline and FSR ([reconstruction guide](../reconstruction/README.md), [frame generation guide](../presentation/README.md)) |
| `copy/`, `antialiasing/`, `ui/` | Ports of the game's image copies, FXAA and subtitles |
| `presentation/output/` | The encoding for the display (including 10-bit IS-FAST TPDF dithering via `FxDitherStrength`), the UI layer, and the blend of the UI at Present ([tone mapping](../tonemap/README.md), [frame generation](../presentation/README.md#how-it-works)) |

Shaders that the game builds from one source share one file here, with a small file per shader that defines its variant.

### Folders

- One folder knows the executable: `engine/`. It holds the table of addresses and the hook points that features build on. Feature logic that rides on a hook stays with its feature; camera jitter and render size stay in `reconstruction/`.
- Shared GPU infrastructure is in `rendering/`.
- Each feature has a folder named for what it does, and a port of a game shader sits with the feature that changes it.
- Folders include each other in one direction, so a stage can replace one without touching those before it: `engine/`, `rendering/`, `reconstruction/`, `lighting/shadows/`, `atmosphere/` (`medium.hlsli`, then sky, clouds and fog), `materials/`, `lighting/reflections/`, `lighting/indirect/`, `lighting/forward/`, `water/`, `draw_distance/`, `postprocess/`, `presentation/output/`, `presentation/`, then the addon files. What an earlier folder needs from a later one moves down to it or to `rendering/`, or the addon files pass it in.
- A feature is split by what its parts do, with what they share in `state.hpp` and its controls in `settings.hpp`.
- Folder names are lowercase, and a namespace follows its folder (`engine/views.hpp` is `mgsv::engine::views`).
- A folder appears with its first file. A move keeps shader file names, since they hold the shader's hash.

## Frame order

Some phases interleave or depend on the scene; this is the main path:

1. Camera and jitter, then the G-buffer and motion.
2. The game's AO, ambient light and direct light, with [Enhanced shadows](../lighting/shadows/README.md) inside the light draws.
3. The game's diffuse copy (`0xD71E843E`), then ours: Tier A volumetric fog (`fog_volume`), Tier B near-field fog raymarch (`fog_near_march`), the light source for the trace (`gtvbgi_source`), diffuse AO/GI (`gtvbgi`), and Block 1 on D3D12 (sky tables when needed, fused `gtvbgi_temporal` + NRD input packing, `fog_near_temporal`, reflection rays and NRD denoising), followed by `gtvbgi_add` on D3D11. This runs before the first skin scatter (`0x6DAF0C4A`), so both scatter passes and the later light meter read the new light ([placement](../lighting/indirect/README.md#the-games-inputs)).
4. Both skin scatter passes, with the game's bytecode.
5. Deferred composition with two-tier fog. It also exports the environment light that a reflection may replace and the fog in front of each receiver.
6. The sky, the clouds and forward models.
7. The scene as it stands is recorded for the next frame's reflections, and the finished reflections replace the environment light ([reflections](../lighting/reflections/README.md)).
8. The ocean, rivers, particles and the other transparent effects. When temporal reconstruction is active, near-camera rain (`Primitive_TppFxRain_Boost`) writes into the shared `rain_layer` instead of the scene target.
9. Block 2 at `DgDx11::StartPostFilter`: after the last scene writer and before the exposure meter ([contracts](../reconstruction/README.md#how-a-scene-is-reconstructed)). Runs reconstruction (Auto/TAA/FSR/DLSS/XeSS), `temporal_depth`, the exposed linear working image with `rain_layer` blended in sRGB when bloom or Enhanced DoF is on, `scene_pyramid` and FFT bloom from that working image, HDR Enhanced DoF composited and encoded in one pass, or a separate encode when DoF is off, inside one D3D12 submission.
10. Native depth of field when Enhanced DoF is off, motion blur, the tonemap pass (sampling the shared FFT bloom output when active), FXAA without reconstruction, UI, and the last pass (`GammaControl`), which tone maps, applies film grain and 10-bit IS-FAST TPDF dithering, and encodes.

Everything up to reconstruction works at render size, and everything after it at output size.

### Views and scenes

The game renders several views and prepares them on worker threads, for example a 512 × 512 rain map beside the main view, and they can share pooled textures. So `engine/views.hpp` follows each renderer's build into its views and worker jobs, and every record, job and route carries the scene and presentation it belongs to. That keeps a worker that serves the rain map from getting the main view's enlarged output. A job restores the scope it was recorded with when it runs.

Tracking runs as long as the device lives, and one add-on owns the hooks; the lighting probe reads the scopes through the shared add-on API. The presented view is found by COM identity, ReShade's unwrap interface and the back buffer's identity.

### Render targets

The engine creates scene color, its `TEMPORARY_OUTPUT` copy, both velocity targets, the color-grading LUTs and the bloom images as RGBA16F, on first creation and on every resize, because the mod changes their format where the engine creates them. The hooks install when the D3D11 device is created, before the first target. This works with any output mode and without reconstruction.

Depth of field and motion blur keep the scene in temporaries that other passes use as 8-bit. Those stay 8-bit, and hooks on the two plugins' constructors and on the engine's name lookup give them separate RGBA16F images instead. The mod keeps no copies of game textures and redirects no bindings. On an executable that does not verify, the targets stay 8-bit and the log says so.

## Shared layouts and color

- `ShaderInjectData` in `shared.h` is bound at `b13`. Shaders read it through the defines there. Effect-local copies carry scale, noise phase and light type without changing the user's settings.
- The lighting passes reuse the scatter pass's 64-byte geometry buffer at compute `b0`; pixel `b0` means something else. Keep the actual D3D11.1 buffer ranges when copying and restoring them.
- FSR and DLSS share a 112-byte preparation layout (including the post-scene exposure scale), and the post-processing copy helpers have a 32-byte one. Neither is a second settings buffer.
- The game's albedo decodes once, through its sRGB view. Diffuse and specular light and the trace's source are linear and pre-exposed; while post-scene exposure is active (RenoDX with reconstruction enabled), scene light stays at a fixed scale (`SCENE_SCALE`) until reconstruction applies `true_exposure / SCENE_SCALE`. Scene color from deferred composition on is sRGB-encoded, in the game's targets and in our float copies; a float target can hold encoded color. The render map lists the color domain of every pass.
- Image formats, markers for missing data, binding slots and filtering rules are in the feature guides. Do not infer them from a texture's format, and do not reuse an output as an unused fallback input.

## Submission and lifetime

- **One device.** The first accepted Present selects the device and swap chain. A resize or destruction invalidates their resources and records. A change of size rebuilds images and views, not shader pipelines.
- **References keep objects alive, not their pixels.** The game may overwrite a texture or constant buffer we kept. The records become available in the order the game submits its lists; neither CPU recording order nor a recent Present can stand in for that.
- **Replays.** The game executes some lists again. The submission bridge keeps the game's commands before and after a job, and each feature has its own rule for a replay:
  - The diffuse chain uses each diffuse copy once. A replay makes the copy again, so the chain runs again too, and never twice on one copy.
  - Contact shadows compute their masks again from that execution's depth.
  - A canceled reconstruction fills its output from the current scene before the list continues.
- **Material tables.** An immutable palette is used directly; a mutable one needs a GPU copy in submission order at each producer and replay.
- **A one-byte readiness image** says whether this frame's reflections are valid. The sun's light pass, material clears, the canceled game trace and each submission reset it in GPU order.
- **Restore everything displaced**, including empty bindings, class instances, render targets, depth-stencil and D3D11.1 constant-buffer ranges. Release replaced views outside shared-map locks, since destruction callbacks take those locks.
- **Registrations.** Explicit ones come before generated entries and win duplicate keys. Deferred composition's callbacks capture their inputs before the reflection composite; keep that order.

## D3D12 bridge

Analytical TAA, FSR, DLSS, XeSS, the diffuse light's temporal average and denoiser, near-field fog temporal filtering, Block 2's working image, scene pyramid, FFT bloom, temporal depth, Enhanced Depth of Field (`enhanced.hpp`, `dof_*.cs_6_8.hlsl`), and the reflections share one D3D12 device and direct queue, on the game's adapter. A frame makes two round trips between the APIs: Block 1 for the sky tables, diffuse light, near-field fog temporal filter, and reflections, and Block 2 for reconstruction, temporal depth, the working image, scene pyramid, FFT bloom, Enhanced DoF, and encode. Each has its own bounded command pool and descriptors.

| File | Responsibility |
|---|---|
| `rendering/d3d12_bridge.hpp` | Checks once for Shader Model 6.8, creates the device and queue, synchronizes the APIs, and retires command slots |
| `rendering/d3d12_compute.hpp` | Descriptors and constants per slot, private textures and buffers, compute pipelines, and the recording of a pass |
| `rendering/shared_texture.hpp` | Owns each shared texture's handle and caches its D3D12 import |
| `rendering/nrd.hpp` | Loads and checks NRD.dll, sets its cameras, and records a REBLUR denoiser with its pools |
| `lighting/indirect/chain.hpp` | The lighting block: hand-off and trace on D3D11, temporal average, denoising and packing in one D3D12 submission, and the application on D3D11 |
| `lighting/reflections/runtime.hpp`, `lighting/reflections/composite.hpp` | Records the reflections into that submission, and the scene for the next frame's rays |
| `reconstruction/input_capture.hpp`, `reconstruction/dispatch.hpp`, `reconstruction/d3d12.hpp` | Builds and checks the scene's inputs, schedules its job, and prepares, records and submits the selected method |

### Resource ownership

- One D3D11 dispatch decodes the scene and writes shared color (RGBA16F), motion (RG16F) and reverse-Z depth (R32F), so there is no separate copy of raw inputs. The images are reused across methods at the same input size.
- SDK scratch, linear output and TAA history stay on D3D12. DLSS, FSR, XeSS and TAA write a private unexposed linear output. Block 2 then builds the working image when bloom or Enhanced DoF is on, and either Enhanced DoF or the encoder writes the shared scene. TAA diagnostic views at 2.5 and above still write the shared output in the resolve, sRGB-encoded and without rain. A destination that is not shared needs one copy back.
- Scene alpha is kept for depth of field. It is resampled with the current jitter at scaled sizes, not accumulated or gamma-corrected.
- Each in-flight command slot keeps its images alive. Sharing gives both APIs the same allocation; it neither converts nor synchronizes it.
- The bridge bypasses only a confirmed ReShade D3D12 proxy for its private commands; other wrappers stay. Settings injection applies only to D3D11.

### Submission order

1. Prepare the scene's inputs on the immediate D3D11 context, and take a command slot whose previous use both APIs have finished. There are at most four. When all are busy the evaluation is skipped, without a CPU wait or a history commit.
2. Record the whole D3D12 evaluation before submitting it. Descriptors and constants belong to the slot and do not change until it retires. Shared resources enter and leave D3D12 in the `COMMON` state.
3. Signal the D3D11 fence, queue a D3D12 wait for it, then execute the list.
4. Signal the D3D12 fence, and queue a D3D11 wait before the game reads the result.
5. Commit the method's history and the scene's camera only after a successful submission. A discarded FSR recording recreates its context first, because the SDK's bookkeeping may already have advanced. A failed hand-off keeps its resources and rejects further work.

Each API signals its timeline through RenoDX's [GPU fence helper](../../../utils/gpu_fence.hpp). Ordinary frames neither wait on the CPU nor flush. A change of size or model and teardown first drain earlier work. Switching methods keeps one set of resources per method and resets its history when it resumes. The game submits its own D3D11 stream; a standalone test must submit it before waiting on the CPU.

## What evidence proves

RenderDoc captures of the unmodified game show the game's order and bindings, not the mod's work. Probe captures and local shader tests show single cases. A recorded command, or a view that was kept, proves neither that the GPU finished nor that the picture is right.
