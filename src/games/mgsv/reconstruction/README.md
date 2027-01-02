# Temporal reconstruction

Temporal reconstruction combines samples of several frames to smooth edges and recover detail. A small camera jitter changes which part of each pixel is sampled. Analytical TAA works at native resolution; AMD FSR, NVIDIA DLSS and Intel XeSS also work from a lower render resolution. It runs before every post pass, so bloom, depth of field, motion blur, grading and UI work at output resolution on the reconstructed image. The post-processing passes the mod changes for that, depth of field and motion blur, are described here too.

SDK files and versions are in the [FSR guide](fsr/README.md), `dlss/sdk/streamline/`, and `xess/sdk/`, and the device, queue and submission that all methods share are in the [architecture page](../docs/ARCHITECTURE.md#d3d12-bridge).

## Constraints

- **Off is the game.** Off restores the game's projection and FXAA, and presets never change the method.
- **One jitter sample per scene.** Every pass of a scene, and every depth-based position in it, uses the same sample, whichever thread or Present runs in between.
- **Motion is the engine's.** It keeps bone and object motion, never a substitute (a dummy, the last frame's, or camera motion alone). Verify the current and previous skin, object and camera transforms before choosing a fix, since register meanings differ between shaders with the same buffer names.
- **Canceling keeps the game's work.** A reconstruction that cannot run leaves the game's command lists intact and fills the output from the current scene.
- **Surfaces only.** Texture-detail bias goes to draws of surfaces, never to levels a shader chooses.
- **Unknown work is refused, not resized.** A post pass or depth-of-field path the mod does not know asks for native size instead.

## Settings

| Control | Behavior | Default |
|---|---|---|
| Temporal Reconstruction (`AntiAliasingMode`) | Off (the game's FXAA), Auto (Intel → XeSS, AMD → FSR, NVIDIA → DLSS), Analytical TAA, AMD FSR, NVIDIA DLSS, Intel XeSS | Auto |
| DLSS Model | Presets E, F and J to M, where the DLL supports them (Streamline no longer offers A to D). An unavailable one falls back to the DLL's default | F |
| Upscaling Quality | Auto, Native, Quality, Balance, Performance, Ultra Performance; for FSR, DLSS and XeSS on the supported executable | Auto |
| TAA Clip Tightness | From broad history bounds to a tighter cross-shaped neighborhood | `0.50` |
| TAA History Clip Strength | How strongly history is held to the current colors | `1.00` |
| TAA Current Frame Blend | The largest share of the current frame | `0.15` |
| TAA Diagnostic View, Velocity View Range | Views of motion and color that do not change the calculation | Temporal Resolve, `8 px` |

The TAA controls are in Temporal Anti-Aliasing (Advanced), collapsed by default. Renaming the key to `AntiAliasingMode` intentionally resets older `FxTemporalReconstructionMode` selections so adding `Auto` below `Off` does not shift previously chosen methods.

**Auto (method).** Picks `NVIDIA DLSS` on NVIDIA, `AMD FSR` on AMD, and `Intel XeSS` on Intel, falling back across the remaining available SDKs and then `Analytical TAA` / `Off` when DLLs are missing or fail. `Auto` checks sidecar DLLs on disk without initializing Streamline unless DLSS is chosen.

**Auto (quality)** follows NVIDIA's [UI guidelines](https://github.com/NVIDIA/DLSS/blob/main/doc/RTX%20UI%20Developer%20Guidelines.pdf) by total output pixels, so ultrawide displays are included: Native below 1920x1080, Quality through 2560x1440, Performance through 3840x2160, Ultra Performance above. It does not measure the frame rate.

**Sizes.** DLSS and XeSS query their SDKs for each quality's input size (rounded to even dimensions, since MGSV's render targets and camera checks require even sizes). FSR renders about 2/3, 1/1.7, 1/2 or 1/3 of each axis from Quality to Ultra Performance, rounded to even sizes. All three use `ceil(8 * (output width / render width)^2)` jitter phases, at least eight.

**Intel XeSS (`xess/runtime.hpp`).** Requires `libxess.dll` from Intel's [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) beside `mgsvtpp.exe` (dynamically loaded; minimal D3D12 headers and `license.txt` live in `reconstruction/xess/sdk/`). Uses inverted depth, linear HDR input, unjittered low-res motion vectors scaled to render pixels, and `post_scene_exposure_scale`.

**The output size is the size the game asks to render at**, which follows its resolution setting, not the window. In the borderless mode the window stays at desktop size, and the game's last pass scales the result to fit it, centered and with its aspect ratio kept.

**Recovery.** A failed allocation, an unsupported path, or eight upscaled frames in a row with complete inputs but no reconstruction ask for native size. The choice stays saved: select Native, then another quality, to retry. Missing camera or motion data at startup recovers by itself.

### Texture detail

FSR, DLSS and XeSS add `log2(render width / output width) - 1` to the mip level of a surface's textures, the amount the SDK guides ask for. Native therefore adds -1. Off and TAA keep the game's bias. [mip_bias.hpp](mip_bias.hpp) decides what gets it:

- **Samplers.** Each pixel shader is scanned once, at creation. Only samplers used at automatic levels alone get the bias. A level the shader chooses can stand for roughness or blur width, and Direct3D applies sampler bias even to `SampleLevel`, so a sampler that serves both kinds keeps the game's bias, as do unknown shaders. Reads of level 0 do not count as chosen, because a negative bias leaves them there. The terrain shaders, listed by name, compute the automatic level themselves, so theirs takes the bias. Biased linear and anisotropic surface samplers also enforce 16× anisotropic filtering; point, comparison and min/max samplers keep their native filter. Because D3D11 sampler states are immutable once recorded into a command list, a cached surface list replayed across a same-resolution mode switch (such as Native upscaling to Off or TAA) keeps its recorded mip bias and 16× anisotropic filter until the engine re-records that list.
- **Draws.** Those into color with a depth buffer of the render size, except the 2D renderer's. Shadow maps, depth-of-field sprites, the sky's reflection map and textures composed at run time are not reconstructed, and the UI is drawn at output size; a bias there only sharpens or aliases them.

The engine bases its level of detail on the view's width. [level_of_detail.hpp](../engine/level_of_detail.hpp) raises the main view's to what a native view at output size gets ([draw distance](../draw_distance/README.md)).

For fine detail that shimmers with DLSS, try Quality or Native and compare Preset K with M. K showed less variation on the prologue doctor's beard and glasses in a held shot, but it can dim bright highlights. Check moving detail separately. The [NVIDIA DLSS programming guide](https://github.com/NVIDIA/DLSS/blob/main/doc/DLSS_Programming_Guide_Release.pdf) suggests easing the negative mip bias for high-frequency textures. Offsets of half a mip and one mip on the diffuse texture reduced scalp shimmer but lost visible hair and barely affected the glasses, so the surface bias stays the same.

### Ordered alpha coverage

All 198 deferred and cutout pixel shaders that test alpha against an 8×8 screen-space texture (`g_tex_mesh`, `t15`)—including skin, hair, foliage, cloth, decals, cube materials, masked velocity (`0x58C10658`), base G-buffer passes and camouflage—share the same mechanism. At Ultra Performance, one repeat spans 24 output pixels.

While temporal reconstruction is on, [mesh_coverage.hpp](mesh_coverage.hpp) detects every pixel shader whose bytecode contains `discard` and reads `t15.w`, then redirects any eligible 8×8 `D3D11_USAGE_DEFAULT` or `D3D11_USAGE_IMMUTABLE` texture (single mip, single slice, non-multisampled, no CPU access, render-target, or UAV bind flags, viewed as `B8G8R8A8_UNORM` or `R8G8B8A8_UNORM`) bound at `t15` to a mutable 8×8 proxy texture. For varying-alpha tiles, the proxy alpha channel holds that tile's own rounded mean (for example, `8..134` to `71/255`, or the `1..127` decal pattern to `64/255`), while RGB channels, including the red vertex and distance-fade dither, stay verbatim. Immutable constant-alpha textures (such as a flat `64/255` mask) stay native once inspected; mutable `D3D11_USAGE_DEFAULT` constant-alpha textures keep exact native pixels in their proxy on deferred and cached lists so a later write to varying alpha still activates filtering on replay. The proxy is synchronized on the immediate context before draw or command-list execution (including replays), switching in place to exact native pixels when reconstruction turns Off. Deferred writes invalidate at execution time, and when a deferred list writes a texture before an in-list draw or nested list reads it, that read receives post-write native pixels while marking the texture dirty for subsequent executions. Transient readback failures copy native fallback pixels and retry after a short backoff or the next write. A cached list recorded while Off keeps its native binding until re-recorded.

This trades partial texture coverage for a stable cut at each tile's mean with no extra shader instructions. Changing the threshold every frame left visible crawl, averaging the red channel turned vertex fades into hard cuts, and porting individual shaders covered only specific draws instead of all 198.

## How a scene is reconstructed

1. **Jitter.** When the engine commits a gameplay projection (`SetViewMatrixState`), the scene reserves one sample, saves its unjittered matrices, and offsets the projection. Repeated setup and worker paths reuse it.
2. **Start.** `DgDx11::StartPostFilter` is the one insertion point, without a fallback. The engine calls it once per view, on the build thread, after the last scene writer (the transparent effects) and before the first post pass. No command list is open then, so [post_filter.hpp](../engine/post_filter.hpp) marks the scene, and the mod cuts the next list as soon as it begins.
3. **Inputs.** [input_capture.hpp](input_capture.hpp) builds them and holds every check they must pass, in one list. The images are the engine's targets, found by name: scene color (`PRIMARY_COLOR_BUFFER`), G-buffer depth (`DEPTH_BUFFER`), composed motion and object motion. The camera is the one recorded for the same view build, and motion counts only if that build ran its camera-velocity pass.
4. **Outcome.** A scene with complete inputs is reconstructed. A scene without motion or a camera is filled while upscaling, as on startup screens: the native image is scaled into the output and history starts fresh. This is needed because the engine's own render-size path shows a wrong picture then, with depth of field and motion blur combining images of two sizes. Otherwise nothing is scheduled. The log names a cause once, when it changes.
5. **History.** Before evaluation the dispatcher derives reprojection from the last scene that was installed successfully. A consecutive scene with the same camera, viewport and size continues. A gap starts fresh history, and so does a camera cut: a turn past half the vertical field of view, or a move of more than 5 m. Frame generation restarts at the same cuts. Only a successful evaluation moves the history on, and a replayed list refreshes the output without evaluating a second time.
6. **After it.** FXAA is skipped in the engine ([fxaa.hpp](../engine/fxaa.hpp)), and the Tonemap port writes the zero alpha FXAA would leave. The exposure meter keeps measuring the render-size image: its first image (`0x80726D23BE27`) is tagged at creation, and the copy that feeds it is never enlarged.

Changes of size, method or a relevant setting restart accumulation, not the game's commands.

| Signal | Form |
|---|---|
| Scene color | Render-size RGBA16F with sRGB-encoded color; decoded before any light math |
| Alpha | The current frame's, for depth of field and highlights; resampled when the output is larger |
| Depth | Render-size reverse-Z; larger values are nearer |
| Motion | Two RGBA16F images, object and composed ([below](#motion)) |
| SDK inputs | Linear RGBA16F color, signed RG16F motion, R32F depth |
| Output | At native size the scene target itself; upscaling uses a separate output-size target. TAA needs equal sizes |
| Camera history | Unjittered matrices in double precision, saved after a successful output |

### Files

| File | Responsibility |
|---|---|
| [dispatch.hpp](dispatch.hpp) | Schedules the scene's job, runs the method, commits history |
| [runtime.hpp](runtime.hpp), [settings.hpp](settings.hpp) | Requested and effective methods, resets, controls |
| [frame_inputs.hpp](frame_inputs.hpp), [resolution.hpp](resolution.hpp) | Render and output sizes, and the engine's resize request |
| [dxbc.hpp](dxbc.hpp), [mesh_coverage.hpp](mesh_coverage.hpp), [mip_bias.hpp](mip_bias.hpp) | Shared DXBC scanner, ordered-alpha `t15` coverage filtering, surface mip bias and 16× anisotropic filtering |
| [projection_jitter.hpp](projection_jitter.hpp) | The jitter and every engine path that needs it |
| [scene_records.hpp](scene_records.hpp) | The camera and motion each scene used, also for the lighting's history |
| [output_size/](output_size/runtime.hpp) | Post-processing at output size |
| `GBufferVelocity_*`, `GBufferMaskedVelocity_*`, `MotionBlurCameraVelocity_*`, `postprocess/motion_blur/` | Precise motion, and the motion blur passes that read it |
| [depth_of_field.hpp](../postprocess/depth_of_field/depth_of_field.hpp) | Steady edges of the far blur |
| [provider_utils.hpp](provider_utils.hpp) | Shared GPU vendor detection, DLL directory lookup and sidecar file checks |
| [rain_layer.hpp](../rendering/rain_layer.hpp) | Direct-shared `RGBA16F` post-reconstruction overlay for near-camera rain streaks (`Primitive_TppFxRain_Boost`) |
| [analytical/](analytical/mgsv_taa.cs_6_8.hlsl), [dlss/](dlss/runtime.hpp), [fsr/](fsr/README.md), [xess/](xess/runtime.hpp) | One method each, with its private history |

[motion_vectors.hpp](../engine/motion_vectors.hpp) keeps the engine drawing motion vectors while reconstruction or enhanced indirect lighting is on, so neither depends on the game's motion blur setting.

## Jitter

Setters change only `P[8] += 2 * jitter_uv.x`, `P[9] -= 2 * jitter_uv.y` and the dirty flags. A path validates the scene, camera, viewport, original matrices, size and reset generation first, and passes anything else through unchanged: orthographic, secondary, stale or already offset cameras.

Positions rebuilt from depth need the same projection center as the geometry. The scene constant bank gets `+2 * jitter_uv.x, -2 * jitter_uv.y` in its camera center (register 28), in a private upload copy, and the skin scatter's 64-byte geometry block gets the same. Lighting, AO, GI and reflection rays subtract that center once when they rebuild a position and restore it once when they project; they must not handle jitter themselves. Motion is separate: preparation removes the jitter from object motion, because the SDKs expect motion between unjittered positions.

Velocity, thermography, forward, model, alpha model and overlay model draws reapply the saved sample through the projection setter. These paths hold copies of the camera and are corrected there; the engine table names the functions:

| Path | Where the sample goes in |
|---|---|
| Local lights | `RequestDrawAllLocalLightOnJob`, called from `PluginLocalLight::MainExec`: the packet's render projection at `+1A0`, before the game copies it for its workers. Culling matrices and frustum planes stay |
| Sun volume | `DrawShadowBox`: a private copy of the view-projection |
| Probe lighting (SH) | `RegisterDrawOnJob` attaches the packet; its render projection at `+160` gives both the volume's coverage and the inverse position. The immediate path, `CalculateLightVolume`, gets its clip positions offset by jitter times W |
| Terrain decals | `SetInputBuildParameters`: the packet's projection at `+160`, which the decal inverts |
| Sky | `CalcShaderParameters`: the inverse projection rows, so the view rays match the jittered image |

The correction holds in a worker because it is in the packet. One publication lock covers the check and the write and is released before the game's code runs; lock order is transition, execution, camera data. The local-light selection worker never reads the packet's view-projection, and the 2D renderer switches cameras while it handles billboards and glyphs, so both stay as they are.

The hooks stay installed for the process's lifetime. Install them at device initialization, never from a settings callback, and restart the game before replacing the addon.

## Motion

The game encodes motion for an 8-bit image: B and A map -64..64 render pixels to 0..1, `(ba * 2 - 1) * 64 / render_size` is the current minus the previous UV, and R of the object image masks moving objects. In 16-bit targets this still rounds small motion to 1/32 or 1/16 of a pixel.

**Precise motion.** While a method is on, ports of the velocity shaders write signed render pixels (y down) in B and A, unrounded and without the 64-pixel limit, marked with 1 in G (`rendering/motion.hlsli`). The game's shaders, clears and 8-bit tiles leave G at 0, so each pixel says which form it holds, and every reader decodes by that mark. `GBuffersBase_ps`, `GBuffersBase2_ps` and the sprint blur's material write the game's form.

- The G-buffer pair writes object motion. The camera-velocity port writes the composed image: camera motion from depth, replaced by object motion under the mask.
- Input and reflection preparation read object pixels from the object image, and the composed image only where camera motion cannot be computed from depth.
- Motion from behind the camera plane is written as none. Motion longer than twice the larger render dimension is shortened to that, which still points off screen.
- **Motion blur's tile pass and velocity bake** read either form and apply the game's 64-pixel limit. `MotionBlurBakeVelocityDepth` samples render-size velocity at the jittered coordinate and subtracts the projection jitter from `m_cameraCenterOffset` before scaling to output pixels, so static scenes do not blur from camera jitter. `MotionBlurMcGuire` scales the shutter by `1/N`, where `N` is the total number of frames presented per game frame.
- **Water surface depth and flow.** Rivers (on Enhanced) and the Fourier ocean (whenever reconstruction is on, on both Enhanced and Vanilla Water) write FP32 reverse-Z depth to `surface_record` using `[earlydepthstencil]`, and `prepare_reconstruction.cs_5_0.hlsl` writes that depth into the shared depth input so upscalers, frame generation and `temporal_depth` see water instead of the bed or sky plane behind it. River pattern flow is gated immediately on `pause_mask` and scroll updates while keeping water depth active.

**Exact previous positions.** The two character-motion vertex shaders multiply a previous model-to-world matrix (b2 c12-c15) by a previous world-to-clip matrix (c16-c19) in single precision, which loses subpixels at large world coordinates. The constant upload combines the two in double precision and sends the result with an identity. It applies only where that vertex and pixel shader pair is bound at the verified upload, since the same registers mean other things in lighting shaders. It stays on with reconstruction Off.

**Sampling.** TAA takes depth, motion and mask together from the nearest of the center and four diagonal pixels, and applies that motion to the output pixel's position. FSR and DLSS take the center, as their SDKs expect.

## Post-processing at output size

The engine sizes every post pass from its render size. The mod leaves that as it is and redirects each post draw's bindings ([output_size/runtime.hpp](output_size/runtime.hpp)) to enlarged images it owns ([output_size/resources.hpp](output_size/resources.hpp)).

- **What is enlarged.** Depth of field, motion blur's color work, grading and UI. Geometry, lighting and the game's reflections stay at render size, and search reaches convert from output to render pixels. A draw qualifies by its scene, its viewport and the images it reads; matching sizes or a stale binding are not enough, because the game uses the same shaders and pooled textures for small captures such as the 512 x 512 rain map.
- **All or nothing.** A draw's targets, depth, rectangles and constant buffers are checked before anything changes. A rejected draw leaves the images, the bindings and the producer roles as they were.
- **UI.** Draws of the 2D renderer, and the outline of marked enemies (`tpp3dfw_TargetMaker`), which is a skinned mesh drawn over the finished image. The 2D renderer's normal, normal-encoding and roughness blends write packed data and are not UI. UI can record before the tonemap on another worker, or without a new scene, as on loading screens; both reach the scene's allocation.
- **Depth and stencil.** On reconstructed upscaled frames, and on native reconstructed frames when Enhanced DoF is active (writing a private output-size texture), `temporal_depth.cs_6_8.hlsl` builds output-size geometry depth inside Block 2's D3D12 submission from the shared render-size depth, unjittered motion and `R32G32_UINT` history packing previous depth with a signed 11-bit Q2.8 2D sub-pixel sample offset, an 8-bit motion staleness penalty and a 2-bit ring-confirmation counter (using a 1-tap lookup with deterministic equal-radius tie-breaking when static, 2x2 foreground-motion advection within the pixel's 0.5 px disc with an unclamped 1.25x motion penalty when moving, a motion-gated outer 5x5 confirmation ring capped at three confirmations with gradual local recovery, and non-finite depth guards); `post_depth_align` remains only for fill-only and fallback frames. `encode_reconstruction.cs_6_8.hlsl` uses the static bilinear clamp sampler for upscaled alpha, guards linear output against non-finite values and FP16 overflow, and guards alpha against non-finite values. UI depth takes one fullscreen draw and the stencil eight masked ones, so all bits survive.
- **Constants.** Size fields come from one immutable set per reduction level. Values that change on the GPU's timeline are adjusted there with a small compute pass, because a buffer's address does not prove its contents. Depth-of-field sprites come in many small batches, so [post_sprite](output_size/post_sprite.vs_5_0.hlsl), a port of their vertex shader, reads the shared constants instead.
- **Bloom** keeps its 246x138 working region ([bloom](../postprocess/bloom/README.md)).
- **Lens flares** (`0x93A0C8D8`) draw into a separate half-size layer that keeps its role between frames, because another worker may record its copy before the flares draw.
- **Depth of field** is the scatter version only. The plugin supplies its viewport, camera and effect instance, which must match the scene; radius limits, rectangles and the sprite grid follow the output size. Post Processing Extra High is the only preset whose shipped `PluginDof` row sets `QualityType = 1`, which selects Limited Scatter. Enhanced always promotes `EnableFilter` and `QualityType` to those Extra High values, then authors that Vanilla Extra High look on D3D12, independent of the Post Processing preset. Gameplay uses Limited Scatter; a cutscene or camera can still request Full Scatter.
- **Enhanced DoF and Enhanced bloom need a successful reconstruction.** If reconstruction fails or a list is replayed, Block 2 skips those effects for that scene. Enhanced DoF blurs the exposed linear working image after rain is blended in sRGB, then composites and encodes in one pass. It does not rebuild highlights from scene alpha.
- **Bokeh** uses the same circular scatter style as Vanilla: each source spreads over a disc of its own CoC, with energy `1 / (pi * r^2 * 0.93)`. The sample pattern can differ from the native sprite chain. Gameplay discs may be brighter than Vanilla Limited Scatter. Both layers gather a circular disc on a regular mip grid. Large far discs use a finer mip so a moving highlight steps less. Background pixels use the local half-resolution far CoC; foreground pixels use the dilated far radius so background blur can continue under the edge. The near search uses the dilated tile radius so a foreground disc can extend past its silhouette. The composite lays the near layer over that background with the gathered coverage, after removing the blur onset mask from foreground pixels, so a defocused foreground edge can show the background beside it while the interior stays opaque. When both surfaces are behind focus, the closer silhouette limits how far background light can reach across the edge. The gather clips each disc to the local radius but keeps the source radius for its energy. A mixed half-resolution texel leans toward the closer far CoC, which keeps a thin background wire from taking the larger neighbor radius. This approximates visibility from a single depth image. A surface hidden behind an opaque foreground object is not in the frame, so it cannot be revealed. Mixed depths in a mip can still soften edges. A fully covered coarse mip texel stores the light centroid, so a moving highlight is not locked to the coarse texel center. Isolated highlights that never fill a coarse texel stay on the texel grid. Both layers stay premultiplied through bilinear filtering. The host keeps the mips the gather can sample. Polygonal blades, cat-eye, and color fringing stay off so the discs remain the Vanilla circular shape.
- **Lifetime.** Each scene reserves its own output and intermediates, and the workers that record it share them. An allocation returns to the pool when the recording contexts, open sequences and kept command lists have let go of it. Clears are recorded by resource and scene and replayed on the enlarged image at their place in the order.

### Steady far blur

Jitter moves depth edges by up to half a render pixel, and the first bake takes each half-size pixel's far radius from the farthest of its four depths, so the far blur over an in-focus rim would switch on and off between frames. While reconstruction is on, `DOF_ScatterCompositeFar` draws the far layer into a private image, and the final composite averages that layer's coverage over time: an output-size R16F history, clamped to the neighboring half-size texels and moved 1/8 toward the current frame. Where the coverage holds still, the result settles to the game's. It is not reprojected, so a moving edge can trail by up to one half-size texel for a few frames.

## Methods

**Analytical TAA** keeps linear RGBA16F history on D3D12. Each 8x8 group shares a 10x10 tile of current color, and sixteen point reads give the signed Catmull-Rom history filter without decoding repeatedly. It writes the unexposed linear history. Block 2 encodes after bloom and Enhanced DoF. Diagnostic views at 2.5 and above still write the shared output directly. It has no previous-depth test or history locks.

**FSR** is described in [its guide](fsr/README.md).

**DLSS** runs through NVIDIA's Streamline. It needs `sl.interposer.dll`, `sl.common.dll` and `sl.dlss.dll` from `bin/x64` of the [Streamline SDK 2.14.16 release](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16), and `nvngx_dlss.dll`, beside the game executable. The addon does not bundle them. It receives the shared 1x1 `R32_FLOAT` `exposure` texture (`true_exposure / SCENE_SCALE` when post-scene exposure is active, `1.0` otherwise) with automatic exposure off, pre-exposure `1.0`, and no sharpening.

- One Streamline instance serves the upscaler (viewport 1) and DLSS Frame Generation (viewport 0) ([dlss/streamline.hpp](dlss/streamline.hpp)), with frame tokens from the engine's frame numbers and duplicate per-frame `set_constants` calls guarded. When projection column 0 is negative, `cameraViewToClip` and `clipToCameraView` negate column 0 so they match `GetPose()`'s left-handed screen-right basis. While frame generation holds no swap chain of Streamline's, the mod hands each Present to Streamline's bookkeeping itself.
- Streamline makes the feature for its optimal render size and takes nothing larger, so the render size is that size rounded down to even.
- Its warning that VRAM is over budget comes after DLSS has run, so that evaluation counts as a success.

### Switching and loading

- An SDK loads only when it is selected, at Present and outside draws. Until DLSS is ready, the current method, history and render size stay; at startup that is Off. The user's choice is read again after initialization, so a cancellation holds. A support failure is explained until restart.
- A switch must not pass through Off, because the engine takes Off as a request for display-size rendering.
- Leaving a method waits for its submitted GPU work and frees its resources: DLSS its feature and output, FSR its context and output, TAA its pipeline and history. The libraries stay loaded until the device goes, so returning needs no new capability check. An idle SDK does no work.
- If completion or a release fails, the resources stay and the failure is reported.
- At device teardown Streamline shuts down once frame generation has let go of it too.

## Decisions

- **Post-processing is redirected, not switched to output size in the engine.** Its sizes are shared state: 3 to 17 scene jobs (geometry, decals, shadows, lights) still record when the build thread enters post-processing, and their level of detail reads the same view rectangle. Switching it would race with them.
- **One insertion point in the engine instead of recognizing draws.** The former trigger watched for the first post draws and depended on bloom, depth of field or motion blur being on. A build that ran both found the same inputs and camera with every method.
- **Our motion encoding, because rounding was visible.** Slow characters wobbled, clearest on the idle character of the title screen. The two causes were the 8-bit encoding and single-precision previous positions; both fixes are needed.
- **No motion vectors for particles, rain or grass.** A prototype redrew every particle draw into the motion image. Upscaled and generated frames measured the same with and without it, in rain and with flies, and it cost far more than it could give back.
- **No reactive masks or sharpening; explicit exposure texture for post-scene exposure; post-reconstruction rain overlay.** Both DLSS and FSR receive the shared 1x1 `R32_FLOAT` exposure texture (`true_exposure / SCENE_SCALE` while post-scene exposure is active, `1.0` otherwise) with automatic exposure off and pre-exposure `1.0`, and Block 2 applies that same factor once, in the working image when bloom or Enhanced DoF is on, otherwise at encode. FSR automatic exposure and `preExposure`-only were tested and dropped because the explicit exposure texture matched closer with less chroma shift. A DLSS `kBufferTypeBiasCurrentColorHint` mask was tested and dropped because DLSS Preset M still dropped peak rain streak excess to ~26–46% and smeared diagonal streaks; instead, near-camera rain (`Primitive_TppFxRain_Boost`) renders exposed sRGB-encoded additive rain matching `DrawParticle` into a direct-shared `RGBA16F` overlay (`rendering/rain_layer.hpp`). When bloom or Enhanced DoF is on, that overlay is blended in sRGB into the working image; otherwise it is composited at encode. Temporal history stays rain-free.
- **DLSS model F by default**, for speed. NVIDIA marks it as deprecated, so choose again when the DLLs are updated; Preset K is avoided as the default because it dims peak HDR highlights compared to L and M. The FSR version is AMD's choice.
- **The D3D12 work does not overlap the game's.** Running the depth and stencil copies beside it needs an explicit D3D11 flush that costs more than the overlap gains.
- **Dropped:** separate jitter scales, other motion signs and sampling with jitter off, which served only to find the two causes above.
- **Post-processing errors.** If recording the working image, bloom, DoF or encode throws, discard the unfinished command list and invalidate history. Keep the selected upscaler available. Clear the FFT result on skipped scenes and direct TAA diagnostic output so tonemap cannot reuse a previous frame.
- **Far blur visibility.** Sampling an outer ring let bright backgrounds show through opaque surfaces beyond the blur radius of the closer edge. Using the clipped disc area for the weight instead made small highlights flare at the silhouette.
- **Foreground sampling and highlight motion.** The rotated near spiral changed a small light's brightness as it moved, and coarse far mips jumped isolated discs by the mip texel size. A regular disc grid stabilizes the foreground energy. Storing the light centroid in a fully covered coarse mip texel keeps that disc attached to the highlight. The centroid is measured from the original pixels so a one-pixel move is not lost in the half-resolution downsample.
- **Dropped:** Enhanced DoF on reconstruction failure or replay. Native scatter is already skipped at record time, and recovering DoF from the encoded fallback needed a second path for native and scaled output. Enhanced bloom and Enhanced DoF now require a successful reconstruction.
- **Temporal depth tracks quantized 2D sample offsets with separate motion-penalty and ring-counter fields.** Unconditional per-frame error decay and an edge-only history gate were dropped because static silhouette depth flipped periodically across Halton cycles and shifted jitter centers reset history whenever a 3x3 became temporarily flat. Packing signed 11-bit Q2.8 2D offsets with a separate 8-bit motion staleness penalty and a 2-bit ring-confirmation counter keeps geometric reprojection separate from confidence, deterministically resolves equal-radius static ties while refreshing identical repeating offsets, locks static silhouettes that stay confirmed in the local 3x3 neighborhood without adding motion penalty to clean static pixels, caps outer 5x5 ring confirmations at three with gradual per-frame local recovery, and limits moving advection to samples within the pixel's 0.5 px disc under an unclamped 1.25x motion penalty.

## Limits

- The camera test misses a cut to a nearby, similar view, and takes a very fast turn as a cut. The engine gives no cut signal.
- Thin detail, transparency, bright effects and newly exposed surfaces remain the hard cases. Near-camera rain streaks are handled via the post-reconstruction `rain_layer` overlay across all methods.
- Sub-pixel geometry thin enough to miss every sample in a jittered 5x5 render neighborhood on some phases falls back to current depth on those phases, because retaining unconfirmed depth cannot be distinguished from disocclusion without leaving trailing silhouettes.
- An occasional flash when rain starts was reported once and not reproduced. When it is investigated, track the writers that were really submitted.
- FSR 4 has not been tested on AMD hardware.
- Cached surface command lists replayed across a same-resolution mode switch keep their recorded immutable sampler state (mip bias and 16× anisotropic filtering) and any native `t15` binding recorded while Off until the engine re-records them; lists recorded while reconstruction is on update their `t15` coverage proxy in place when switching Off.

## Checking a change

Follow the [build notes](../README.md#build-and-deploy). These cover reconstruction; the [lighting guide](../lighting/indirect/README.md#build-and-gameplay-checks) covers its history and filtering.

1. Fresh defaults are Auto (vendor selection), Auto quality, and DLSS F. Presets do not change reconstruction, and Off restores FXAA and the projection without a shift.
2. With TAA or FSR, and Frame Generation Off or on AMD FSR, Streamline is not loaded.
3. Compare still detail, characters, hair, foliage, wires, camera motion, binoculars, cuts, menus, fog, rain, bright moving lights, skin, depth of field, motion blur and night vision. Tell wobble apart from ghost trails.
4. Go through every method, quality and DLSS model, and start once with DLSS Auto saved. Cancel a switch, remove a DLL, resize the window, load a save.
5. Compare Performance with Native: depth edges, near and far blur, flares, the bloom crop, UI clipping and subtitles.
6. In the log, `first cut at the engine's post-processing start` and `reconstruction inputs are complete` mean normal work; `reconstruction inputs are incomplete: <cause>` says why scenes are filled or skipped. Without frame generation, Streamline warns that it ignores `sl.dlss_g` and `sl.reflex` when their DLLs are there. Any other `MgsvStreamline` warning or error is a defect.
7. For Enhanced DoF, check a dark silhouette against a brighter background with both surfaces behind focus. Background light should stop at the closer edge instead of filling the foreground. Move a small HDR light along the edge to check for bright spikes. Compare against aperture rays that stop at the first surface. Independent disc scatter misses occlusion.
8. On mission 10010, compare the doctor in `Seq_Demo_FewDaysLater1` and the following look-up prompt, and on Afghanistan (`30010`), check hillside foliage cutouts and oblique ground or road textures. Compare Off, DLSS Preset M Performance and Ultra Performance at the pre-effects output with Enhanced DoF. Check the scalp, beard and foliage for a repeating 8×8 grid, check oblique surfaces for sharper filtering without point-sampled material artifacts, then let the doctor move and check the glasses and hairline for trails. Confirm `mesh coverage texture filtered` and `kept native` appear once per distinct alpha range per device in the log and that Off restores the game's stipple.
