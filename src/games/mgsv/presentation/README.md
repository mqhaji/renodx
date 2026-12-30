# Frame generation

**Frame Generation** shows generated frames between the game's. AMD FSR Frame Generation runs through AMD's signed DLLs, NVIDIA DLSS Frame Generation through NVIDIA's Streamline DLLs, and Intel XeSS Frame Generation through Intel's XeSS-FG and XeLL DLLs, one per session. The section also holds the unified **Low Latency Mode**, which selects NVIDIA Reflex, Intel XeLL, or AMD Anti-Lag 2 automatically based on the active provider and GPU vendor.

## Constraints

- **Off at startup means the game's presentation.** The mod then installs no presentation hook.
- **No GPU rules of the mod's own.** Whether frames are generated, and how many, is what Streamline and NVIDIA's DLLs report.
- **No UI in the image the generator reads.** UI is what the 2D renderer draws into the finished image after the tone map: menus, the HUD, the iDroid, subtitles and binoculars, splash screens and the loading icon. A hook on that renderer (`engine/draw_2d.hpp`) gives each draw its object, so nothing else counts as UI. Screen fades, camera filters (damage, sleep, reflex, grenade shock) and weather on the lens are scene, even when drawn after the tone map. ReShade's effects are scene, and its overlay is UI.
- **One history.** All three providers share the camera history (`generation.hpp`) and restart at the same [camera cuts](../reconstruction/README.md#how-a-scene-is-reconstructed) as the upscalers.
- **One Streamline.** The DLSS upscaler and DLSS Frame Generation share one instance (`reconstruction/dlss/streamline.hpp`) and the engine's frame numbers. The headers under `reconstruction/dlss/sdk/streamline` stay as released.
- **Lighting histories count the game's frames**, not the presented ones: the lighting never runs on a generated frame.
- **HDR10 and borderless.** HDR output is HDR10, since two providers refuse scRGB. Frame generation is supported in the borderless mode; the windowed modes only need to work.

## Installation

**AMD FSR** needs `amd_fidelityfx_loader_dx12.dll`, which FSR upscaling already uses, and `amd_fidelityfx_framegeneration_dx12.dll` beside `mgsvtpp.exe`, both from the [release the upscaler uses](../reconstruction/fsr/README.md#installation). AMD chooses the generator, and the log names it.

**NVIDIA DLSS** needs these beside `mgsvtpp.exe`:

- `sl.interposer.dll`, `sl.common.dll`, `sl.dlss_g.dll`, `sl.reflex.dll` and `sl.pcl.dll`
- `nvngx_dlssg.dll`

Take them from `bin/x64` of the [Streamline SDK 2.14.16 release](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16), not from `bin/x64/development`. The upscaler [needs two more](../reconstruction/README.md#methods). NVIDIA asks for a GeForce RTX 40-series GPU or newer (50-series for more than one generated frame), Windows 10 version 2004 or newer, and hardware-accelerated GPU scheduling turned on in Windows' graphics settings.

**Intel XeSS** needs `libxess_fg.dll` and `libxell.dll` from Intel's [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) beside `mgsvtpp.exe` (dynamically loaded; minimal D3D12 headers and `license.txt` live in `reconstruction/xess/sdk/`). Works on Intel GPUs and non-Intel GPUs supporting Shader Model 6.4 (non-Intel GPUs support 2x / 1 generated frame).

Select the provider and restart the game. A red note under the setting says what is missing, and `ReShade.log` records failures under `MgsvPresent`.

## Settings

| Control | Key | Values | Default |
|---|---|---|---|
| Frame Generation | `FrameGenerationMode` | Off (0), AMD FSR (1), NVIDIA DLSS (2), Intel XeSS (3) | Off |
| DLSS Mode | `FrameGenerationDlssMode` | Fixed, Auto, Dynamic | Fixed |
| Generated Frames | `FrameGenerationFrames` | 2x, 3x, 4x, 5x, 6x | 2x |
| Low Latency Mode | `LowLatencyMode` | Off (0), On (1), On + Boost (2) | On |
| Debug View | `FrameGenerationDebugView` | Off, Tear Lines, Reset Indicators, Pacing Lines, Inputs | Off |

These are saved outside the presets, so Preset Off and Reset All leave them as they are.

- **Frame Generation** is read at startup, because the game's swap chain is created for it: turning it on or changing the provider takes a restart. After a start with it on, it can be turned off and on while playing. It needs a temporal reconstruction method, which prepares the depth and motion.
- **DLSS Mode.** Fixed generates what Generated Frames asks for. Auto does too, but stops while that would lower the frame rate. Dynamic lets DLSS choose, frame by frame, to reach the display's refresh rate. Where Streamline refuses Dynamic (`bIsDynamicMFGSupported`), the mod asks for Auto, as NVIDIA's guide suggests.
- **Generated Frames** is how many frames are shown for each of the game's. A value above what the DLLs report (`numFramesToGenerateMax`) gives that maximum.
- **Low Latency Mode** (`low_latency.hpp`) replaces `FrameGenerationReflex` and picks the backend automatically:
  - **NVIDIA Reflex** (`reflex.hpp`) — used with NVIDIA DLSS Frame Generation (via Streamline) and when Frame Generation is Off on NVIDIA GPUs (via NVAPI on D3D11). Supports `Off`, `On`, and `On + Boost`.
  - **Intel XeLL** (`xess.hpp`) — used automatically with Intel XeSS Frame Generation (on Intel and SM 6.4+ non-Intel GPUs). Supports `Off` and `On` (`On + Boost` is disabled).
  - **AMD Anti-Lag 2** (`antilag2.hpp`) — used on AMD RDNA 1+ GPUs via driver exports (`amdxx64.dll` on DX11 when Frame Generation is Off, `amdxc64.dll` on DX12 with `MarkEndOfFrameRendering` and `IID_IFfxAntiLag2Data` when AMD FSR Frame Generation runs). Supports `Off` and `On` (`On + Boost` is disabled). Minimal MIT headers and `license.txt` live under `presentation/sdk/antilag2/`.
  - While NVIDIA DLSS or Intel XeSS Frame Generation is active, `Off` is disabled because both generators require low latency active. The dropdown preview shows the active backend name (e.g. `On (NVIDIA Reflex)`, `On (Intel XeLL)`, `On (AMD Anti-Lag 2)`).
- **Debug View** draws AMD's marks, after a start with AMD FSR. Inputs shows what the generator reads and builds.

## How it works

Every frame generation SDK generates and paces inside a D3D12 swap chain it creates, a window takes one flip swap chain, and MGSV presents through D3D11. So the game gets a stand-in:

1. **The stand-in** (`stand_in.hpp`). The mod hooks DXGI's `IDXGIFactory::CreateSwapChain` at the game's device creation. It reads the function's address from the DXGI file on disk, so the hook sits below ReShade's and any other on the method table. The hook returns a swap chain object of the mod's, which ReShade wraps and the engine uses like any other. Its one back buffer is a D3D11 texture shared with the mod's D3D12 device.
2. **Present.** The stand-in signals a D3D11 fence and flushes. A D3D12 queue waits for it, copies the texture into the output swap chain and presents with a snapshotted engine frame ID and the game's sync interval (clamped to `1` for Streamline), allowing tearing without vertical sync. The next frame's D3D11 work waits on that queue, because it draws into the textures the queue reads.
3. **The output swap chain** is the provider's, on the game's window. Without the provider's DLLs it is a plain D3D12 one, and if D3D12 fails a D3D11 one; neither generates.
4. **The generator's inputs.** Reconstruction publishes each scene's depth, motion and camera (`reconstruction/presented_scene.hpp`), the textures the upscalers read. A frame without a reconstructed scene, such as a loading screen, turns generation off for that frame, and history starts again at the next scene. On the first frame after a restart AMD shows the real frame twice.
5. **The UI**, below.

### The image without the UI

The game's last pass, the [GammaControl port](output/GammaControl_0x1FF96E86.ps_5_0.hlsl), writes the encoded image without the UI, and the [UI layer's](output/ui_layer.hpp) color and transparency beside it. At Present, before ReShade draws its overlay, [`ui_compose.hpp`](output/ui_compose.hpp) runs ReShade's effects on that image, copies the result for the generator, and blends the UI over it on encoded values, as the game does. The path is the same with frame generation Off.

- **AMD** takes both images, generates from the one without the UI, and puts the finished frame's UI on the generated frame.
- **NVIDIA** also takes a single-channel `R16_FLOAT` UI alpha image (`kBufferTypeUIAlpha`), made after ReShade's overlay, and puts the UI over each generated frame. It blends after the swap chain's encoding and the game before it, so the mod writes an alpha from which Streamline derives `color = presented - (1 - alpha) * image`:
  - Alpha is one minus the slope of the straight line through the UI over black and the UI over this frame's scene, so little of this frame's scene stays under semi-transparent UI.
  - Where the finished frame differs from the image without the UI, as under additive UI or the overlay, alpha is at least the smallest nonzero value, so NVIDIA still finds it, and it rises where the frame is darker than that allows.
  - Because `color` stays non-negative, Streamline recovers the same premultiplied UI color from the finished frame and HUD-less image without storing RGB in a second four-channel buffer.

- **Intel XeSS** uses `XEFG_SWAPCHAIN_UI_MODE_AUTO` with UI composition enabled (`XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED`) and passes the clean HUD-less buffer, keeping thin reticles (such as the binoculars crosshair) and HUD text sharp during fast pans.

### AMD FSR (`fsr.hpp`)

AMD's contexts take one call at a time, so one mutex covers a whole Present, resize or release. A resize destroys the generator, after AMD's swap chain has finished the frames it holds, and the next scene creates one for the new size. The DLLs stay loaded until the process ends.

### NVIDIA DLSS (`dlss.hpp`)

Streamline starts when the stand-in creates its output. The presentation queue and swap chain are created through Streamline's objects, and every other call goes to D3D12's and DXGI's, as its manual hooking asks. Before the first `SetOptions`, the generator queries `numFramesToGenerateMax`, `bIsDynamicMFGSupported` and `minWidthOrHeight`. Generation pauses while the engine reports `loading` or `faded_out` (retaining resources), guards duplicate per-frame `set_constants` calls, and registers a non-blocking `onErrorCallback` to report async Present API errors. At each Present the mod gives Streamline the camera, each matrix transposed to its row-vector layout, and tags depth, motion and the image without the UI. Nothing is copied: Streamline reads the textures inside Present, and the queue waits on its fence before the D3D11 device may draw into them again. It shuts down after its swap chain is released, unless the upscaler still uses it; `sl.interposer.dll` stays loaded until the process ends.

### Intel XeSS (`xess.hpp`)

Dynamically loads `libxell.dll` and `libxess_fg.dll`. Creates XeLL first (enabling low-latency sleep and feeding all six required markers from `engine/game_frame.hpp` and `StandIn::Present`), creates XeSS-FG with inverted depth and connects XeLL, then wraps the swap chain with `xefgSwapChainD3D12InitFromSwapChainDesc`. Each Present passes row-major un-mirrored view/projection matrices, jitter, render-space motion scale, depth, motion vectors, and HUD-less color. Teardown releases the proxy swap chain and back buffers, destroys XeSS-FG first, and destroys XeLL second.

### Reflex (`reflex.hpp`)

**The game's frame.** `GameFrame::EnterFrame` reads input, the frame's jobs simulate, and `Render::BuildRenderingALL` records the command lists. `DgDx11::Kick` executes them early in the next frame and wakes the presenting thread. `engine/game_frame.hpp` hooks the three and numbers the frames; Streamline's frame tokens use the same numbers.

**Sleep and markers.** The sleep runs before `EnterFrame`, and the simulation start marker follows it. Simulation end is marked at `BUILD_END` and render submit start at `KICK`. Submission end and present start come together just before the Present, using the snapshotted frame ID for that Present. Each marker carries its frame's number, so the last ones come during the next frame. Sleep and markers are sent also while Reflex is Off, as NVIDIA's guides ask. `slReflexSetOptions` preserves `idThread` for PC Latency Stats. DLSS generates only for frames that started with Reflex running, since Streamline reports an error for others.

**Latency tools** follow the frames through PC Latency Stats. Through Streamline, a thread receives its ping message and the next frame sends the ping marker. Through NVAPI, the mod writes the same events itself (`pcl_stats.hpp`), with a ping every 100 to 300 ms while a tool listens and the game has focus. A left click sends Reflex's flash marker.

**The hold** (`pacing.hpp`). The driver's sleep sees the work of one device, and the mod's GPU work runs on two. It sees a D3D11 device that idles while the D3D12 work runs, takes the CPU for the limit, and hardly sleeps. So while Reflex is On the mod also holds each frame's start:

- A D3D11 fence signaled with each frame's last work comes after the frame's rendering on both devices, and a thread notes when the GPU reaches it.
- At a frame's start, the frame two before is on the GPU and the frame before is not submitted yet. The main thread waits until the frame three before has finished, plus the time between two finished frames, less the time it takes to reach the next Present (both averaged), less a small margin. The frame before then reaches the GPU just before it runs dry.
- Where the CPU is the limit, that time has passed already and nothing waits.

### Motion blur

A generated frame shows the blur of the frames around it, and each frame is shown for a shorter time, so the blur would look longer. The motion blur shader scales its shutter by `1/N`, where `N` is the total number of frames presented per game frame (`frame_generation` in `shared.h`: `1` while off, `2` at 2x, `3` at 3x, `4` at 4x, and so on).

## Decisions

- **A D3D12 swap chain behind a stand-in.** No provider documents a D3D11 path. The stand-in sits behind ReShade, whose factory order allows that, and answers the frame-latency calls itself, because Streamline forbids forwarding them. Two alternatives were kept only in case it failed: running the generator alone and presenting ourselves, and a second window over the game's.
- **Motion blur scales by `1/N` presented frames**, matching each frame's shorter display interval across 2x and Multi Frame Generation while keeping the game's look.
- **AMD's default pacing.** Measured on the swap chain's presents, it spaces real and generated frames evenly and releases the game at even intervals. AMD's alternative tuning (a 0.75 ms margin with a 0.9 variance factor) was less even.
- **Streamline's swap chain stays while Frame Generation is Off** after a start with NVIDIA DLSS, so it can be turned on again without a restart. NVIDIA's checklist asks to recreate the swap chain without it. The price is a little GPU time; a start with Off removes it.
- **Generation continues under menus.** The pause menu and the iDroid still render the scene.
- **No third-party DLL is refused.** NVIDIA's checklist asks for signature checks; players may use the DLLs they want.
- **Traps for a stand-in**, from a published implementation: stale references and newer swap-chain interfaces, a resize with a buffer count of zero, a camera from the wrong pass (it shows as stutter), and pacing that needed several rounds.

## Limits

- UI that `ui_layer.hpp` cannot keep out of the image (its header lists the cases) is generated with the image.
- Particles have [no motion vectors](../reconstruction/README.md#decisions); the generators follow them by optical flow.
- A generated frame's film grain is its two neighbors' blended, not a new pattern.
- AMD FSR adds no latency reduction or frame limiter, and its swap chain shows a frame about one game frame later.
- NVIDIA's pacing was not measured, because Streamline's swap chain does not give its presents' times.
- If Streamline reports a status other than OK, the log names it, and after 60 presents in a row generation stops for the session, as NVIDIA's guide asks. A window that is too small only pauses it.
- Not run: a change of the game's resolution while a generator exists, the windowed modes, and cutscenes. SDR output and changes of quality while generating were run only with NVIDIA DLSS; vertical sync and the fallback to D3D11 only with AMD FSR.

## SDK headers

The Streamline headers in `reconstruction/dlss/sdk/streamline/include` are unchanged from the Streamline SDK 2.14.16 release, with NVIDIA's MIT license in `license.txt` beside them. The repository's Streamline submodule holds an older release and is not used. AMD's are with the [upscaler's](../reconstruction/fsr/README.md#source-and-license).

## Checking a change

Deploy with the game stopped, set `FrameGenerationMode` and restart. `ReShade.log` must hold no `MgsvPresent` warning or error beyond those named here.

**With AMD FSR:**

1. The log shows `hooked DXGI's CreateSwapChain`, `the game's frames are shown through AMD's FSR swap chain`, then at the first scene `created FSR frame generation, provider ...` and `frame generation on at frame ...`.
2. Tear Lines: generated frames carry a green bar at the left edge, about half the time, standing still and turning.
3. Inputs, while turning: depth shows the scene's shapes, the game's motion agrees with AMD's optical flow where there is texture, and the bottom middle tile (what it generates from) has no HUD while the bottom right one has.
4. With a Debug View on, the log names each history restart. A steady turn logs none; an instant half turn logs `the scene does not continue the one before`.

**With NVIDIA DLSS:**

1. The log shows `the game's frames are shown through Streamline's swap chain`, then `frame generation on at frame ...` and `DLSS showed ... frames for 120 of the game's`: 240 on 2x (a few less on the first start), 360 on 3x, and so on. Two Streamline warnings are expected: `cloneResource ... unsupported alignment that is being overridden to 0`, and `Frame rate over 100ms, resetting frame timer` when generation turns back on.
2. Change Generated Frames, then turn generation off and on: the next count follows, up to the GPU's limit.
3. To see the inputs, use the SDK's development DLLs with `sl.imgui.dll` for one session, and a `sl.interposer.json` beside the game with `"loadAllFeatures": true`. Ctrl+Shift+Insert opens Streamline's buffer view and Ctrl+Shift+End steps through it. In the alignment view the depth edges lie on the picture's. In the dynamic objects view only the player and other moving things are red while the camera follows a walk; a red world means wrong motion or a wrong camera. Put the production DLLs back.

**With either:**

1. Open the iDroid and the pause menu, turn generation off and on, change the reconstruction method, open the ReShade overlay: the picture stays correct.
2. Select the other provider: generation stops and the note asks for a restart. Selecting the first again resumes it.
3. Exit: the log ends with ReShade's runtime and swap chain destruction.
4. Start with Off: no `MgsvPresent` line appears, and the picture, HUD and film grain are as before.
5. With a ReShade effect that changes colors, the scene changes and the HUD does not.

**With Reflex:**

1. After a start with Off, step through On + Boost, Off and On while playing: the log shows `installed the frame stage hooks` and no `MgsvReflex` warning, and the frame rate does not change where the CPU is the limit.
2. After a start with NVIDIA DLSS, turn generation off, set Reflex Off, and turn generation back on: no `eDLSSGStatusFailReflexNotDetectedAtRuntime` appears.
