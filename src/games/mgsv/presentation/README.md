# Frame generation

**Frame Generation** shows generated frames between the game's frames. Two providers are built: AMD FSR Frame Generation, through AMD's signed DLLs, and NVIDIA DLSS Frame Generation, through NVIDIA's Streamline DLLs. One runs per session. The section also holds NVIDIA Reflex's control, which works with frame generation Off as well.

## Installation

**AMD FSR.** Place these two matching DLLs beside `mgsvtpp.exe`:

- `amd_fidelityfx_loader_dx12.dll`, the loader FSR upscaling already uses
- `amd_fidelityfx_framegeneration_dx12.dll`

Use the signed files from [`Kits/FidelityFX/signedbin` in AMD's FSR SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v2.4.0/Kits/FidelityFX/signedbin), the release the [FSR upscaler](../reconstruction/fsr/README.md) uses. AMD chooses the generator: the log names the provider when it is created. We do not force a version.

**NVIDIA DLSS.** Place these six DLLs beside `mgsvtpp.exe`:

- `sl.interposer.dll`, `sl.common.dll`, `sl.dlss_g.dll`, `sl.reflex.dll` and `sl.pcl.dll`
- `nvngx_dlssg.dll`

The DLSS upscaler also needs `sl.dlss.dll` and `nvngx_dlss.dll` ([reconstruction](../reconstruction/README.md#sdk-lifecycle)). Use the files from `bin/x64` in the [Streamline SDK 2.14.16 release](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16), not the ones in `bin/x64/development`. NVIDIA asks for a GeForce RTX 40-series GPU or newer (a 50-series GPU for more than one generated frame), Windows 10 version 2004 or newer, and hardware-accelerated GPU scheduling turned on in Windows' graphics settings.

Select the provider under Frame Generation, below Temporal Anti-Aliasing, and restart the game. A red note under the setting says what is missing; failures are recorded in `ReShade.log` under `MgsvPresent`.

## Settings

| Control | Key | Values | Default |
|---|---|---|---|
| Frame Generation | `FrameGenerationMode` | Off (0), AMD FSR (1), NVIDIA DLSS (2) | Off |
| DLSS Mode | `FrameGenerationDlssMode` | Fixed, Auto, Dynamic | Fixed |
| Generated Frames | `FrameGenerationFrames` | 2x, 3x, 4x, 5x, 6x | 2x |
| NVIDIA Reflex Low Latency | `FrameGenerationReflex` | Off, On, On + Boost | On |
| Debug View | `FrameGenerationDebugView` | Off, Tear Lines, Reset Indicators, Pacing Lines, Inputs | Off |

The section's controls are dropdowns, saved outside the presets like Temporal Anti-Aliasing's, so Preset Off and Reset All leave them as they are. `FrameGenerationMode` is read at startup, because the game's swap chain is created for it: turning it on or changing the provider takes a restart. After a start with it on, generation can be turned off and on while the game runs. With it Off at startup the mod installs no presentation hook and presentation is the game's.

Frame generation needs the scene's depth and motion, which temporal reconstruction prepares, so it needs Analytical TAA, FSR or DLSS selected. With Reconstruction Off, a missing DLL, or after a failure, no frames are generated and the red note says why.

DLSS Mode is shown with NVIDIA DLSS and sets Streamline's mode. Fixed generates the frames Generated Frames asks for. Auto does too, but DLSS stops generating while that would lower the frame rate. Dynamic lets DLSS choose how many frames to generate, frame by frame, to reach the display's refresh rate, and hides Generated Frames. Streamline refuses Dynamic where the GPU or driver does not run it (`bIsDynamicMFGSupported`), so there the mod asks for Auto, as NVIDIA's programming guide suggests.

Generated Frames is shown with NVIDIA DLSS in Fixed and Auto: how many frames are shown for each of the game's. The installed NVIDIA DLLs report the highest value (`numFramesToGenerateMax`), and a setting above it gives that one. The mod has no rule of its own about GPUs: whether frames are generated, and how many, is what Streamline and NVIDIA's DLLs report.

Debug View draws AMD's marks and is shown only after a start with AMD FSR. Inputs replaces the picture with AMD's grid of what the generator reads and builds.

NVIDIA Reflex holds each frame's start until the GPU needs the frame, so less time passes between input and display; On + Boost also asks the driver to keep the GPU's clocks high. Without frame generation it runs through NVAPI on the game's D3D11 device. As NVIDIA's guides ask, the sleep and markers are sent also while it is Off. The control is hidden on other GPUs, and grayed where the driver does not run Reflex. After a start with NVIDIA DLSS it runs through Streamline, whose generator needs it: while DLSS generates, Reflex is On and the control is grayed. It does not run after a start with AMD FSR, and a red note says so. If Reflex cannot run after a start with NVIDIA DLSS, the Frame Generation note gives the reason, since DLSS then generates no frames.

## How it works

Every frame generation SDK generates and paces frames inside a D3D12 swap chain it creates, and a window takes one flip swap chain. MGSV presents through D3D11. So the game does not get a DXGI swap chain:

1. **The stand-in** (`stand_in.hpp`). At the game's device creation the mod hooks DXGI's `IDXGIFactory::CreateSwapChain`. It reads the function's address from the DXGI file on disk, so the hook sits below ReShade's and any other hook on the method table. The hook returns a swap chain object the mod implements. ReShade wraps it, and the engine, ReShade and RenoDX use it as they use any swap chain. Its one back buffer is a D3D11 texture shared with the mod's D3D12 device.
2. **Present.** The stand-in signals a D3D11 fence and flushes. A D3D12 queue of its own waits for the fence, copies the shared texture into the output swap chain's back buffer and presents with the game's sync interval, allowing tearing without vertical sync. The next frame's D3D11 work waits on the queue's fence, because it draws into the textures the queue reads.
3. **The output swap chain** on the game's window is the provider's: AMD's, created through the FSR API, or Streamline's. Either generates and paces inside its Present. Without the provider's DLLs it is a plain D3D12 flip swap chain, and if the D3D12 path fails, a D3D11 flip swap chain. Neither fallback generates frames.
4. **The generator's inputs.** Reconstruction publishes each reconstructed scene's depth, motion and camera (`reconstruction/presented_scene.hpp`): reverse-Z device depth and unjittered motion from the current frame to the previous one in UV units, the textures the upscalers read. At Present the generator takes them with the camera's jitter, distances, field of view, position and axes. A frame without a reconstructed scene, such as a loading screen, turns generation off for that frame, and the generator's history starts again at the next scene. It also starts again at a camera cut, together with the upscalers' history (`reconstruction/dispatch.hpp`): when the frame before did not show the middle of this one (the camera turned by more than half its vertical field of view) or the camera moved more than 5 m in one frame. On the first frame after a restart AMD shows the real frame twice instead of a blend.
5. **The UI.** The game's last pass, the [GammaControl port](output/GammaControl_0x1FF96E86.ps_5_0.hlsl), writes the image without the UI, encoded as the back buffer is, and beside it the [UI layer's](output/ui_layer.hpp) color and the share of the image the UI leaves. At Present, before ReShade draws its overlay, [`ui_compose.hpp`](output/ui_compose.hpp) runs ReShade's effects on that image, copies the result into the texture the generator reads, and blends the UI over it on the swap chain's encoded values, as the game blended. ReShade's effects are therefore scene, and its overlay is UI. The path is the same with frame generation Off. AMD takes the image without the UI with the finished frame, generates from it, and puts the finished frame's UI on the generated frame. NVIDIA also takes a UI image, made after ReShade's overlay, and puts it over each generated frame (UI recomposition). The game blends before the swap chain's encoding and NVIDIA after it, so where the layer holds UI, alpha comes from the straight line through the UI over black and the UI over this frame's scene, on the swap chain's values: one minus its slope. Generated frames then keep little of this frame's scene under semi-transparent UI. Where the finished frame differs from the image without the UI, as under additive UI or the overlay, alpha is at least the smallest nonzero value so NVIDIA still finds it, and it rises where the frame is darker than that allows. The color is then what NVIDIA's blend, color + (1 - alpha) x the image without the UI, needs to give the finished frame on the swap chain's values.

**AMD FSR** (`fsr.hpp`). AMD's contexts take one call at a time, so one mutex covers a whole Present, resize or release. A resize destroys the generator, and the next scene creates one for the new size. Before it destroys a generator the mod asks AMD's swap chain to finish the frames it still holds. The DLLs stay loaded until the process ends.

**NVIDIA DLSS** (`dlss.hpp`). Streamline starts when the stand-in creates its output. The mod gives it the D3D12 device and creates the presentation queue and the swap chain through Streamline's objects; every other call goes to D3D12's and DXGI's objects, as Streamline's manual hooking asks. At each Present the mod gives Streamline the camera, with each matrix transposed to Streamline's row-vector layout, and tags the scene's depth and motion and the image without the UI for that frame. Nothing is copied: Streamline reads the textures inside the swap chain's Present and keeps the presentation queue waiting until it has, and the queue also waits on Streamline's fence before the D3D11 device may draw into them again. Streamline reports the most frames the GPU and driver generate, and the mod asks for no more. Streamline shuts down after its swap chain is released, unless the DLSS upscaler still uses it; `sl.interposer.dll` stays loaded until the process ends.

**NVIDIA Reflex** (`reflex.hpp`). Reflex needs to know when each frame is simulated, recorded, submitted and presented. The engine's main thread runs one frame per pass of its loop: `GameFrame::EnterFrame` reads input, the frame's jobs simulate the game, and `Render::BuildRenderingALL` records the frame's command lists. `DgDx11::Kick` executes those lists early in the next frame and then wakes the thread that presents. `engine/game_frame.hpp` hooks the three functions and numbers the frames. Reflex's sleep runs before `EnterFrame`, before input is read, and the simulation start marker follows it; the simulation end and submission start markers are at `BuildRenderingALL`, and the submission end and present start markers come together just before the Present, because `Kick` wakes the presenting thread before it returns. Each marker carries the number of the frame it belongs to, so a frame's submission and Present markers come during the next frame. The DLSS upscaler and DLSS Frame Generation take Streamline's frame tokens from the same numbers. DLSS Frame Generation takes part only in frames that started with Reflex running: Streamline reports an error for a frame that did not, as when generation is turned on while the control is Off. Tools that measure latency from input to display follow the frames through PC Latency Stats. Through Streamline, a thread of the mod receives its ping message and the next frame sends the ping marker. Through NVAPI, the mod writes the same events itself (`pcl_stats.hpp`), under the provider name and GUID the tools listen for, from the interface alone: it sends the markers, and while a tool listens and the game has focus, a ping every 100 to 300 ms. A left click in the game sends Reflex's flash marker, with which the driver can show its flash indicator.

**Reflex and the mod's D3D12 work** (`pacing.hpp`). The driver's Reflex sleep sees the work of one device, and the mod's GPU work runs on two: the game's D3D11 device, and the D3D12 device that runs the lighting, reflections and DLSS, which the D3D11 work waits for. The driver then sees a device that idles part of each frame, takes the game to be limited by the CPU, and its sleep stays near zero. While Reflex is On, the mod therefore also holds each frame's start itself. A D3D11 fence signaled with each frame's last D3D11 work comes after the frame's rendering on both devices, and a thread of the mod notes when the GPU reaches each signal. At a frame's start the frame two before is on the GPU and the frame before is still to be submitted. The main thread waits until the frame three before has finished, plus the time between two finished frames, less the time it takes to reach the next Present, both averaged over recent frames, and less a small margin: the frame before then reaches the GPU just before the GPU finishes the frame two before. Where the CPU is the limit, that time has passed when the frame starts, and nothing waits.

**Motion blur.** A generated frame shows the blur of the frames around it, and each frame is shown for a fraction of the time, so the blur would look longer than without generation. As NVIDIA's DLSS Frame Generation guide asks, the motion blur shader halves its strength while generated frames are shown (`frame_generation` in `shared.h`).

## Bundled SDK headers

The Streamline headers in `reconstruction/dlss/sdk/streamline/include` are unchanged public API headers from the Streamline SDK 2.14.16 release, with NVIDIA's MIT license beside them in `reconstruction/dlss/sdk/streamline/license.txt`. The DLSS upscaler uses the same headers and the same Streamline instance ([reconstruction](../reconstruction/README.md#sdk-lifecycle)). The repository's Streamline submodule holds an older release, and the mod does not use it. AMD's frame generation headers are with the [FSR upscaler's](../reconstruction/fsr/README.md).

## Limits

- Generation continues under the pause menu and the iDroid, where the scene still renders.
- A camera cut is found from the camera alone, for the upscalers and the generators together. A cut to a nearby view that still shows the middle of the frame before is not found, and a turn faster than half the vertical field of view in one frame is taken as a cut.
- UI that `presentation/output/ui_layer.hpp` cannot keep out of the image (its header lists the cases) is generated with the image. ReShade's effects run before the UI is blended, so they change the scene and not the UI, also with frame generation Off.
- Rain and other particles have no motion vectors; the generator follows them by optical flow.
- Film grain is part of the image the generator reads, so a generated frame carries the grain of its two neighbors blended, not grain of its own pattern.
- AMD FSR adds no latency reduction and no frame limiter. AMD's swap chain holds the game's Present until the frame before has been shown, so a frame reaches the screen about one game frame later than without generation.
- AMD's default pacing settings are kept. Measured on the swap chain's presents, they space real and generated frames evenly and release the game at even intervals, so the engine's time steps stay even; AMD's alternative tuning (a 0.75 ms margin with a 0.9 variance factor) spaced them less evenly. NVIDIA's pacing was not measured: Streamline's swap chain does not give the mod its presents' times.
- The driver's sleep still runs after the mod's hold, and stays near zero; On + Boost's clock request still goes to the driver. Reflex does not run with AMD FSR.
- If Streamline reports DLSS Frame Generation's status as other than OK, the log names the status on the first present, and generation stops for the session after 60 presents in a row, as NVIDIA's guide asks. A window too small for it pauses generation until the window is resized.
- After a start with NVIDIA DLSS, the game's frames are shown through Streamline's D3D12 swap chain also while Frame Generation is Off, which costs a little GPU time. NVIDIA's DLSS Frame Generation checklist asks to recreate the swap chain without Streamline in that case; the mod does not, and keeps it so generation can be turned back on without a restart. Start with Frame Generation Off to remove the cost.
- SDR output and changes of the upscaling quality while generating were run with NVIDIA DLSS only. Not run: a change of the game's resolution while a generator exists, the game's windowed modes, and cutscenes. Vertical sync and the fall back to D3D11 after a D3D12 failure were run only with AMD FSR and only by forcing them in a test build: with sync on, frames were still generated and evenly spaced, and after the failure the game went on without generated frames.

## Verification

Build the `mgsv` target, deploy with the game stopped, set `FrameGenerationMode` and restart.

With AMD FSR:

1. `ReShade.log` shows `MgsvPresent: hooked DXGI's CreateSwapChain`, then `the game's frames are shown through AMD's FSR swap chain`, then at the first scene `created FSR frame generation, provider ...` and `frame generation on at frame ...`, with no `MgsvPresent` warning or error.
2. Debug View on Tear Lines: generated frames carry a green bar on the left edge. Sampling the screen's left edge should find it about half the time, standing still and while turning the camera.
3. Debug View on Inputs while turning: depth shows the scene's shapes, the game's motion field and AMD's optical flow field agree where the picture has texture, and the bottom middle tile (what AMD generates from) has no HUD while the bottom right tile (the finished frame) has it.
4. With a Debug View on, the log names each history restart and its reason. Turning the camera steadily logs none; an instant half turn logs `the scene does not continue the one before`.

With NVIDIA DLSS:

1. `ReShade.log` shows `MgsvPresent: hooked DXGI's CreateSwapChain`, then `the game's frames are shown through Streamline's swap chain`, then at the first scene `frame generation on at frame ...` and `DLSS showed ... frames for 120 of the game's`: 240 with Generated Frames on 2x (a few less on the first start), 360 on 3x, and so on. Two Streamline warnings are expected: `cloneResource ... unsupported alignment that is being overridden to 0`, and `Frame rate over 100ms, resetting frame timer` when generation turns back on. Any other `MgsvPresent` or `MgsvStreamline` warning or error is a defect.
2. Change Generated Frames, then set Frame Generation to Off and back: the log's next count follows the setting, up to the GPU's limit.
3. To check the inputs, use the SDK's `bin/x64/development` DLLs with `sl.imgui.dll` for one session, and a `sl.interposer.json` beside the game with `"loadAllFeatures": true`. With the game in front, Ctrl+Shift+Insert opens Streamline's buffer view and Ctrl+Shift+End steps through it. In the alignment view the depth edges lie on the picture's edges. In the dynamic objects view, while the player walks and the camera follows, only the player and other moving things are red and the world stays black; a red world means the camera or the motion vectors are wrong. The bottom right tile, the image without the UI, has no HUD. Put the production DLLs back afterwards.

With either:

1. Open the iDroid and the pause menu, set Frame Generation to Off and back, switch Reconstruction between its modes, and open the ReShade overlay: the picture stays correct, and the log shows `off` and `on`. Generation stops while Reconstruction is Off and returns with it.
2. Select the other provider without restarting: generation stops and the red note asks for a restart; selecting the first again resumes it.
3. Exit the game: the log ends with ReShade's runtime and swap chain destruction and no `MgsvPresent` error.
4. Start once with Frame Generation Off: no `MgsvPresent` line appears, and the picture, HUD and film grain are as before.
5. With a ReShade effect that changes the picture's colors, the scene changes and the HUD keeps the game's colors, with Frame Generation Off and with each provider. With NVIDIA DLSS, a test build with Streamline's `eShowOnlyInterpolatedFrame` flag shows the same on generated frames, and the ReShade overlay over them.

With NVIDIA Reflex:

1. After a start with Frame Generation Off, set NVIDIA Reflex to On + Boost, Off and On while playing: `ReShade.log` shows `MgsvEngine: installed the frame stage hooks.` and no `MgsvReflex` warning or error, and the picture and frame rate do not change where the game is limited by the CPU.
2. After a start with NVIDIA DLSS, the control is grayed while frames are generated. Set Frame Generation to Off: the control is available. With it Off, set Frame Generation back to NVIDIA DLSS: the log shows `frame generation on` and no `eDLSSGStatusFailReflexNotDetectedAtRuntime`.
3. After a start with AMD FSR, a red note under the control asks for a restart with Off or NVIDIA DLSS.
