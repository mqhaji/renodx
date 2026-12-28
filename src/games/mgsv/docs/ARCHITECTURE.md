# MGSV rendering architecture

This guide covers ownership and rules shared by multiple features. The [addon guide](../README.md) is the user entry point; the [lighting](../lighting/indirect/README.md), [shadow](../lighting/shadows/README.md), [sky](../atmosphere/sky/README.md), [cloud](../atmosphere/clouds/README.md), [fog](../atmosphere/fog/README.md), [reconstruction](../reconstruction/README.md), [bloom](../postprocess/bloom/README.md) and [water](../water/README.md) guides own their algorithms, controls, and detailed tests.

## Ownership

The [render map](render-map.html) follows these owners through the native frame, added lighting, worker recording, reconstruction, and display. It includes reference capture positions and a compact post-processing shader inventory.

| File or directory | Responsibility |
|---|---|
| `addon.cpp` | Settings storage, assembled controls, ReShade events, and device cleanup |
| `licenses.hpp` | The third-party notices shown below the settings |
| `shared.h` | The single CPU/HLSL settings layout |
| `settings.hpp` and feature settings headers | Controls, Reset All, and Preset Off policy |
| `shaders.hpp` | Explicit shader registrations and draw/dispatch callbacks |
| `engine/shader_names.hpp` | Generated names for the game shaders that feature code recognizes, taken from the engine source file in each shader's debug information |
| `engine/build.hpp`, `engine/image.hpp` | Every address in the game's executable the mod relies on, with the bytes that identify it and the references between entries, and every engine structure field it reads, with an instruction that uses it. All are verified once against the executable file. Features take their addresses and field offsets from here and stay off, named in the menu, when an entry or field they need does not verify. The [engine table guide](../engine/README.md) explains how to move the table to a new game build |
| `rendering/inputs.hpp` | Selected device/swapchain, reset versions, and retained native material/motion views |
| `rendering/producer_records.hpp` | Camera/exposure, motion, diffuse-copy, prepared-source, and material-table records published in submission order |
| `rendering/camera_state.hpp` | The camera each scene was set up with, and the previous camera that passes reproject against |
| `rendering/surface_record.hpp` | The water's depth and motion that the river draws leave for reconstruction |
| `engine/views.hpp` | Native renderer/view ownership, worker handoff, and copied scopes for submitted addon work |
| `engine/module_check.hpp` | The hook that answers the engine's startup check of the Direct3D functions, so the game starts with ReShade from an unedited executable |
| `engine/render_targets.hpp` | Hooks on the engine's render target creation that make it create selected targets as RGBA16F, the private float images of depth of field and motion blur, the scene-role tag, and the engine's current scene, depth and velocity images for reconstruction |
| `engine/motion_vectors.hpp` | Hooks that keep the engine drawing motion vectors without the game's motion blur, note which view builds drew them, and report each recorded camera-velocity pass to the lighting history |
| `engine/post_filter.hpp` | The hook where the engine starts a view's post-processing, and its start and cut counts |
| `engine/game_frame.hpp` | The hooks on the main loop's frame start, the build of a frame's command lists and their submission, which number the engine's frames for NVIDIA Reflex and Streamline |
| `rendering/submission.hpp` | The D3D11 submission bridge: cuts a recorded list where a feature schedules a job and runs the job when the game executes the list, with D3D11 state preserved; contact shadows, the diffuse gather, reflections and reconstruction use it |
| `rendering/d3d11_state.hpp`, `rendering/geometry.hlsli`, `rendering/depth_trace.hlsli` | D3D11 state preservation, copies of a draw's bound constants for later passes, native geometry reconstruction, and the depth-pyramid ray march that the reflection trace and water share |
| `rendering/game_shader_common.hlsli` | The constants, samplers and library functions that the game's pixel shaders share, for the ports written after the source embedded in them |
| `rendering/terrain.hpp`, `rendering/terrain.hlsli` | The terrain's tile map, height atlas and constants kept from the game's terrain draws, the mark of each main view build that drew terrain, and the height lookup; the fog and the terrain's sun shadow read them |
| `materials/capture.hpp`, `materials/native/`, `materials/rain_surface.hlsli` | Records for the 59 materials that bake a cube map into albedo, their ports (one source for the material graph, with a file per shader that defines its variant), the two rain ports with the wetness model they share, and the registration inventory |
| `materials/material_record.hlsli`, `materials/brdf.hlsli` | The material record (one decode of the G-buffer and palette) and the GGX lobe with its fitted integrals and energy compensation; [material contracts](../materials/README.md) describe producers, palette fields, and conversion limits |
| `lighting/native/` | Native direct/environment light ports: one source for the local lights and one for the sun and moon, with a file per shader that defines its variant |
| `engine/local_lights.hpp` | The hook where the engine's local-light plugin begins, the CPU light constants the shadow batch reads, and the light draw hooks that give each light's clipping box |
| `engine/fxaa.hpp` | The hook that skips the game's FXAA pass while temporal reconstruction is on |
| `engine/sun_steps.hpp` | The hook on the sun and moon direction update that moves them continuously instead of in steps |
| `engine/shadow_range.hpp` | The hooks where the weather sets the reach of the sun's and moon's cascades and its limit for zoomed views, which multiply both by Shadow Distance |
| `engine/level_of_detail.hpp` | The hooks on the main view's level of detail, which give it a native view's detail at output size and multiply its distances by Object Distance, and which replace the engine's distances for models, plants and lights |
| `draw_distance/settings.hpp` | The Shadow Distance and Object Distance controls |
| `engine/river_scroll.hpp` | The hook on the river texture scroll update. It keeps the latest steps, from which the river draws find how far their textures moved this frame, and the rain's strength and clock for the rings on the water |
| `lighting/shadows/` | PCSS, Bend kernels, per-draw state, the frame batch atlas, the terrain's sun shadow at a distance, and controls |
| `lighting/logging.hpp`, `lighting/indirect_lighting_mode.hpp` | The lighting features' log lines, and the one check that decides whether a view gets Enhanced indirect lighting |
| `lighting/indirect/runtime.hpp`, `chain.hpp` | At the first skin scatter, the input checks and the scheduling of one lighting chain; and the chain: its D3D11 passes, its D3D12 submission and the result's application |
| `lighting/indirect/passes.hpp`, `settings.hpp` | The chain's D3D11 compute passes, their layout and images; and the Global Illumination controls |
| `lighting/indirect/ambient_diffuse.hpp` | Native ambient snapshots and diffuse-copy observation |
| `lighting/indirect/source_preparation.hpp`, `CopyBuffer_0xD71E843E.ps_5_0.hlsl` | Shared outgoing diffuse radiance beside the native diffuse copy |
| `lighting/reflections/environment_specular.hpp` | Shared environment capture, material lookup tables, and scoped composition inputs |
| `lighting/indirect/trace/`, `compose/` | Diffuse estimator and its application |
| `lighting/reflections/` | GGX screen/environment estimation, NRD history and native reflection-chain bypass. `runtime.hpp` has the D3D12 passes, `composite.hpp` the hooks on the game's reflection composite, `result.hpp` the images both share and `probe.hpp` the development probe's requests. `local_reflection.hlsli` is the game's trace and `local_reflection_composite.hlsli` its composite, each with a file per shader that defines its variant |
| `lighting/compose/` | The game's deferred composition with its fog and early tone curves: one source, `composition.hlsli`, with a file per shader that defines its variant. `specular_composition.hlsli` composes the light with Global Illumination on Enhanced |
| `atmosphere/settings.hpp` | The Fog and Sky controls, which become one Atmosphere control in stage 5 |
| `atmosphere/fog/` | The enlarged fog volume's fill viewport, and with Fog set to Enhanced the passes that fill the main view's volume with the sun's shadows: from the cascade maps nearby and from the terrain's heights across the map, and with the view's local lights from the contact-shadow batch's light list. The share of the sun's light that shadows take is read at the fog's exposure from `engine/sky_state.hpp`. `volume.hpp` has the passes, `state.hpp` what the parts share, `spot_shadows.hpp` the copies of the spot lights' shadow maps and `particles.hpp` the lit particles' inputs |
| `atmosphere/rain_cover.hlsli` | The lookup into the game's top-down map of what shelters from the rain, for the fog, wet surfaces and the rivers' rain. The rivers keep the map and its place from the main view's fog draw (`water/river.hpp`) |
| `atmosphere/clouds/` | With Sky set to Enhanced: the game's cloud march shared by the generative clouds' port (in `atmosphere/clouds/native/`) and the shadow pass, the linear-light blend both cloud ports use, the pass that fills the cloud shadow map, and the hooks on the game's two cloud draws (scene copy for the blend, sky change map for the light) and on the sun draws (which read the shadow map) |
| `effects/particles/` | Ports of the lit particle shaders the game draws without sun shadows; they take the fog volume's sun visibility. One source, `lit_particle.hlsli`, with a file per shader that defines its variant |
| `atmosphere/sky/`, `engine/sky_state.hpp` | `runtime.hpp` has the sky's tables and draws, `environment.hpp` the sky environment map, `state.hpp` what the two share and `game_light.hpp` the game's sky light kept for comparison with the physical sky's. The hooks that keep the engine's sun, moon, weather and sky level and the exposure the engine gives its fog, installed with Sky or Fog set to Enhanced; while the physical sky is drawn and the ambient light follows it, one of them hands the deferred pass of the sun's and moon's light a share that falls with the weather's cloudiness, and the sky and the ambient light pass on what it takes off. With Sky set to Enhanced: the physical sky's table passes on D3D12, the sky draw's bindings, the sky change map, filled on D3D11 in the sky draw's list, which scales the clouds' light by the physical sky's light over the game's sky's, and the sky environment map with its far fog, ground and light, filled on D3D11 in the cloud draw's list, or the fog-only sky draw's in fog and sandstorm weather, and read by the reflections and the ambient light; the [sky guide](../atmosphere/sky/README.md) gives the reason for each choice |
| `water/` | Rivers, ponds, puddles and the sea: the ports of the game's shaders, and with Water set to Enhanced their reflections, refraction, light and the images those need. The [water guide](../water/README.md) lists the files and how the draws work |
| `atmosphere/sky/native/`, `atmosphere/clouds/native/`, `effects/` | Ports of the game's sky, cloud, and wormhole/sand-wind shaders. The two sky ports draw the physical sky from `atmosphere/sky/sky.hlsli` once its tables are bound, and the cloud ports blend through `atmosphere/clouds/cloud_blend.hlsli`; the wormhole and sand-wind ports are not new rendering models. Shaders the game builds from one source share a header (`sky_draw.hlsli`, `sky_primitive.hlsli`, `cloud_layers.hlsli`, `wormhole.hlsli`), with a file per shader that defines its variant |
| `copy/` | Native image-copy shader edits |
| `reconstruction/` | Methods, native camera and motion precision, sizing, backend lifecycle, submission, and output-sized post-processing support |
| `postprocess/`, `postprocess/bloom/` | Native DoF/motion-blur ports (the composites of the blur in front of and behind the focus share `depth_of_field/scatter_composite.hlsli`) and bloom, including the gate that limits the shared bloom shader replacements to the bloom chain; `depth_of_field/depth_of_field.hpp` steadies the far blur's coverage while temporal reconstruction is on |
| `tonemap/` | Two named late Tonemap/1DLUT shaders and shared curve/grading helpers |
| `presentation/output/`, `ui/` | Display state, SDR/HDR encoding, and native UI compatibility. `presentation/output/ui_layer.hpp` draws the game's UI into a layer of the finished image; the GammaControl port applies the final tone map and film grain in linear light, scales the scene to Game Brightness and writes the image without the UI, with the layer's color and share beside it; `presentation/output/ui_compose.hpp` runs ReShade's effects on that image at Present, keeps it for frame generation and blends the UI over it |
| `presentation/` | [Frame generation](../presentation/README.md): the stand-in swap chain the game receives through a hook on DXGI's `CreateSwapChain`, its D3D12 presentation queue, and the two providers that present through it, AMD FSR Frame Generation on AMD's swap chain and NVIDIA DLSS Frame Generation on Streamline's, both fed with the scene that reconstruction publishes, and NVIDIA Reflex (`reflex.hpp`) |

Feature headers are included at file scope and do not depend on hidden addon globals. A namespace follows its folder, and folders depend on each other in one direction (the [design](DESIGN.md#142-rules) lists it). Submission is `rendering/submission.hpp`; reconstruction's evaluation of the selected backend is its own job (`reconstruction/dispatch.hpp`). Native material decoding is the material record in `materials/material_record.hlsli`, and GGX is in `materials/brdf.hlsli`.

## Frame order

Native ownership follows each renderer build into its views and worker jobs. It records renderer and viewport lifetimes, active view membership, render sizes, and copied worker subcontexts. A node generation identifies each use of the native command pool. Worker scopes restore their previous association on exit. The submission bridge carries copied ownership with queued addon work through command-list submission and deferred merging. The local probe connects native recording and submission to its shader/resource inventory through command-list IDs and per-operation owner records.

Ownership tracking runs throughout the selected device's lifetime. One pinned addon owns the hooks and native allocations. The game addon and local probe exchange copied scopes through the shared addon API. Detailed probe observation starts on request and stops at a bounded Present interval. Unknown cached lists, missing worker associations, changed branch matrices, failed finishes, and capture limits have explicit counters. Presentation matching uses canonical COM identity, the supported ReShade unwrap interface, and an exact backbuffer-identity fallback. Native hooks require the verified executable timestamp, image size, and entry-point bytes. The render target creation hooks install when the D3D11 device is created, before the engine creates its first target; the engine then creates scene color, its `TEMPORARY_OUTPUT` copy, both velocity targets, the color-grading LUTs, and the bloom images as typed RGBA16F, on first creation and on every resize. Depth of field and motion blur also keep the scene in temporaries other passes use as 8-bit; hooks on their constructors and on the engine's name lookup give them separate RGBA16F images, created with the engine's `CreateResource` and resized where it resizes its temporaries. On an unverified executable none of these hooks install, the targets stay 8-bit, and the log reports it.

Camera and motion capture, submitted lighting input pairs, reconstruction jobs, and post-processing routes carry the native scene ID and presentation generation. A worker serving a 512×512 rain capture cannot acquire the main view's enlarged output even when both use the same pooled scene texture. Immediate reconstruction and indirect-lighting dispatches restore the scope copied into their recorded job. UI without a scene can still use compatible presentation storage after its actual resource bindings are checked.

The main path is camera/jitter setup and resource upgrades, native geometry/material data and motion, native AO, ambient/direct lighting, diffuse copy and source preparation, diffuse AO/GI with the reflection rays, both native skin scatters, deferred composition/fog, sky/forward effects, the scene record for the next frame's reflections and their native composition, ocean/remaining effects, exposure preparation, reconstruction, bloom/DoF/motion blur, late grading, FXAA, UI, and output encoding. Some phases are interleaved or conditional; this is not one fixed list of contiguous passes for every scene.

Custom indirect lighting runs after native diffuse copy `0xD71E843E` and before horizontal skin scatter `0x6DAF0C4A`. Both scatter stages use original game bytecode and run once; the horizontal callback supplies the insertion point without replacing that shader. The former horizontal port changed normal decoding and angle calculations. Updating native diffuse before these consumers also keeps later brightness measurements consistent. The [lighting guide](../lighting/indirect/README.md#native-inputs-and-placement) describes the individual producer bindings and application equations.

Enhanced shadows change direct lighting inside native light draws, before indirect lighting. Deferred composition exports the replaceable environment and receiver fog transmission. DX12 reflections are traced with the diffuse light, before composition, against this frame's depth; a hit takes its color from the previous frame's late scene, which a pass before native reflection composition records with visible sky and forward lighting. General and sortie-floor paths share one GGX estimator and NRD specular denoiser. The late compositor replaces environment light once in linear light. Enhanced skips redundant native traces and their dependent filters/copies; unavailable inputs retain environment. Vanilla restores native SSR. A tone curve inside a sky, ocean or material shader does not make that shader a late post-processing pass.

Reconstruction runs where the engine starts a view's post-processing (`DgDx11::StartPostFilter`, hooked in `engine/post_filter.hpp`): after the last scene writer and before the exposure meter, bloom, depth of field and motion blur. It has no other insertion point. Geometry, lighting, and reflections use render dimensions; later scene-color processing and UI use output dimensions. Routing checks the actual producer/resource role, not every use of a shared copy shader or every Draw2D shader. Native hardware depth/stencil and sampled geometry depth are separate consumers. See the [reconstruction contracts](../reconstruction/README.md#frame-and-resource-contracts).

## Shared layouts and color

- `ShaderInjectData` contains 62 floats: 248 CPU bytes and 256 bytes after GPU alignment at `b13`. Shader controls use its defines in `shared.h`. Effect-local copies carry scale, noise phase, and light type without modifying user settings.
- Lighting reuses the native scatter pass's 64-byte geometry buffer at compute `b0`. Pixel `b0` has a different meaning. The reflection passes use the same copy, on D3D12 and in the scene record at the compositor. Preserve actual D3D11.1 buffer ranges when copying and restoring them.
- FSR/DLSS share a 96-byte preparation layout. Post-processing copy helpers use their own 32-byte layout, not a second settings buffer.
- Native albedo's sRGB view decodes color once. Diffuse/specular lighting and prepared outgoing diffuse are linear and pre-exposed. Scene color from deferred composition on is sRGB-encoded, in the game's 8-bit target and in the mod's float copy alike; the render map lists the color domain of every pass. Depth, normals, visibility, motion, material record codes, and masks are data, not color.
- Feature guides own image formats, missing-data markers, binding slots, and filtering rules. Do not infer those contracts from texture format alone or reuse an output as an unused fallback input.

## Submission and lifetime

The first accepted Present selects one device/swapchain. Resize and destruction invalidate its resources and recorded versions. Texture-size changes rebuild images/views without rebuilding unchanged shader pipelines. Feature controls reference addon-owned storage for the lifetime of their callbacks.

Retained COM objects protect lifetime, not pixels. Native producers may overwrite retained textures and constants. Camera, motion, copy, prepared source, and table records become available in native submission order; CPU recording order or a recent Present cannot replace that association. Copy and material-table records do not advance lighting camera history.

The submission bridge preserves native prefixes and remainders around custom work. Diffuse lighting consumes the diffuse-copy association once per execution: a cached-list replay draws the native diffuse light and makes the copy again, which publishes the association again, so the chain applies on every replay as well, and never twice to one copy. Bend batches intentionally recompute masks on every replay from that execution's depth. Reconstruction cancellation fills the selected output from current native scene data before continuing the remainder. These different replay rules are deliberate.

Immutable palettes may be reused directly. Mutable palettes require ordered GPU snapshots on each producer/replay. The custom GGX path does not copy the native Fresnel lookup. Palette metadata belongs to the native specular accumulation allocation. A one-byte readiness image gates the paired reflection result. The sun lighting pass, material clears, the canceled native trace, and each submission reset readiness in GPU order. The old actual-composition mask is gone because native SSR no longer blends over custom output.

Every feature restores displaced graphics/compute state, including empty bindings, shader class instances, render targets, depth/stencil, and D3D11.1 constant-buffer ranges. Release replaced views outside shared-map locks so destruction callbacks cannot reenter a held lock.

Explicit registrations precede generated entries and win duplicate keys. `on_inject = false` disables settings injection, not supplied replacement bytecode. Deferred composition callbacks capture their native inputs before the environment composite; preserve that order. The scene color they write is the engine's float target, so no clone is activated.

## D3D12 bridge

DLSS, FSR, Analytical TAA, the diffuse light's temporal average and denoiser and the stochastic reflections use one D3D12 device and direct queue. A frame makes two round trips between the APIs: one for the diffuse light and the reflections, recorded together, and one for reconstruction. Each of the two owns a bounded command pool and descriptors. Reflection history uses scene-owned camera reservations and the native motion producer. `rendering/nrd.hpp` records the pinned SDK on that backend without NRI or another interop layer. Method switches preserve the shared backend. The game and native post-processing remain on D3D11; reconstruction insertion, executed scene identity and output ownership are unchanged.

| File | Responsibility |
|---|---|
| `rendering/shared_texture.hpp` | Own each exported texture handle and cache its D3D12 import |
| `rendering/d3d12_bridge.hpp` | Check once for the shader model the mod's D3D12 shaders target (6.8), create the same-adapter device and queue, synchronize the APIs, and retire command slots |
| `rendering/d3d12_compute.hpp` | Store per-slot descriptors and constants; create private textures, buffers, inputs shared from D3D11 and compute pipelines; record a pass with its views and constants |
| `lighting/indirect/chain.hpp` | Run the hand-off and the trace on D3D11, record the trace result's temporal average, REBLUR_DIFFUSE_SH and the result packing in one D3D12 submission, and apply the result on D3D11 |
| `lighting/reflections/runtime.hpp` | Record the reflection chain into the diffuse chain's submission and publish paired shared results |
| `lighting/reflections/composite.hpp` | Record the late scene for the next frame's rays, and mark the pixels that take the result |
| `rendering/nrd.hpp` | Load and check NRD.dll, set NRD's cameras, and record a REBLUR denoiser with its pools |
| `reconstruction/d3d12.hpp` | Prepare shared inputs, record a method's evaluation and encoding, and retain resources |
| `reconstruction/GBufferVelocity_*`, `GBufferMaskedVelocity_*`, `MotionBlurCameraVelocity_*`, `postprocess/motion_blur/MotionBlurTile_*`, `MotionBlurBakeVelocityDepth_*` | While temporal reconstruction is on, write object motion and the combined motion image in precise form in place of the game's 8-bit encoding, and read either form in the two motion blur passes that read the combined image (`rendering/motion.hlsli`) |
| `reconstruction/input_capture.hpp` | Build and check the scene's inputs where its post-processing starts |
| `reconstruction/dispatch.hpp` | Schedule the scene's job at that point, run the selected method when the list plays back, and commit history only after successful submission |
| `reconstruction/analytical/`, `dlss/`, `fsr/` | Own each algorithm, its private history, and its SDK lifecycle |

### Resource ownership

One D3D11 preparation dispatch decodes scene RGB and writes shared RGBA16F color, RG16F motion, and R32F reverse-Z depth. TAA also requests a shared texture for native motion diagnostics. These allocations are reused across methods at the same input size. The preparation pass retains current scene alpha for DoF. It combines the necessary conversion with the write into shared storage, so there is no additional raw-input transfer copy.

Private SDK scratch, linear output, and TAA history remain D3D12-only. TAA writes its linear history and encoded scene in the same resolve. DLSS and FSR evaluate into private linear output, then one encoder writes the shared scene destination directly. An unshared native destination needs one return copy. Alpha uses the existing current-jitter resampling at scaled sizes; it is not accumulated or gamma-corrected.

Each shared allocation owns one NT handle and caches its D3D12 import. Each in-flight command slot retains its images. The bridge accepts separate single-sample, single-mip RGBA16F or RGBA32F color images with independent input and output dimensions. Additional motion and depth images belong to reconstruction's input bundle. Sharing exposes the same allocation to both APIs; it does not convert or synchronize its contents.

Device checks resolve ReShade's proxy and native D3D11 interfaces to the same COM identity. The bridge creates D3D12 on the game's adapter. It bypasses only a confirmed ReShade D3D12 proxy for its private commands; other wrappers remain intact. MGSV settings injection applies only to D3D11 shader layouts.

### Submission order

1. Prepare the accepted scene's inputs on the immediate D3D11 context. Select a bridge slot whose previous D3D11 and D3D12 uses have completed. There are at most four slots; a busy pool rejects evaluation without a CPU wait or history commit.
2. Record the complete D3D12 evaluation and encoding before submitting it. Descriptors and constant uploads belong to the selected slot and remain unchanged until it retires. Shared resources enter and leave D3D12 in `COMMON` state.
3. Signal the D3D11 fence after preparation. Queue a D3D12 wait, then execute the recorded list.
4. Signal the D3D12 fence after encoding. Queue a D3D11 wait before native post-processing reads the result. An unshared destination also receives its return copy and a D3D11 completion signal protecting that intermediate.
5. Commit the method's history and the scene's camera only after successful submission. A discarded FSR recording recreates its context before retrying because SDK bookkeeping may already have advanced. A failed GPU handoff retains its resources and rejects further work.

Each API signals its own timeline through RenoDX's [GPU fence helper](../../../utils/gpu_fence.hpp). Ordinary frames use GPU waits and nonblocking completion checks, without a CPU wait or explicit flush. Size/model replacement and teardown drain prior work before releasing resources. Method switches retain one bounded resource set per method and reset its history when resumed. The game submits its D3D11 stream; standalone tests must submit it before waiting on the CPU.

The copy-only diagnostic slider and identity pass have been removed. Reconstruction now performs useful work in that same handoff. Local GPU tests check color, alpha, descriptor/state validity, distinct dimensions, shared output, and native copy fallback. The ACC check passed with all three methods and Native/Auto switches; see the [validation status](../reconstruction/README.md#known-limitations-and-validation-status). Broader gameplay and a controlled frame-time comparison remain separate checks.

## Verification limits

Native RenderDoc captures establish the inspected game's order and bindings but omit addon work. Completed probe readbacks and local API/shader fixtures verify specific custom operations and controlled cases. Neither a retained view nor a command-recording log proves GPU completion, matching scene contents, gameplay quality, or a performance gain.

The [addon build instructions](../README.md#build-and-deploy) own build/embed/deployment checks. Feature guides own visual checks; [reconstruction limitations](../reconstruction/README.md#known-limitations-and-validation-status) and the [roadmap](../ROADMAP.md) track open problems. Keep historical findings in the native references and local analysis rather than copying investigation history into implementation comments.
