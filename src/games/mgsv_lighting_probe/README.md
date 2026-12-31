# MGSV Lighting Probe

A development add-on that inspects the running game beside the MGSV add-on: it changes settings, swaps shaders, moves the player, captures D3D11 and D3D12 data, and records what the renderer did. It is not part of a release. It does nothing until asked, except enabling D3D12 DRED breadcrumbs and page-fault tracking when attached.

- **Build & deploy:** `deploy.ps1` builds `mgsv` and `mgsv_lighting_probe` (`Release` by default; pass `-Config Debug` when attaching a debugger), checks that the game is closed, verifies embedded `.h` vs `.cso` shader sizes, copies both `.addon64` files to the Steam install folder, and verifies SHA256 hashes. Pass `-VerifyOnly` or `-SkipBuild` as needed.
- **Control:** `control.ps1 -Action <action>`, or the one-shot capture buttons in ReShade's Add-ons tab. The game must be presenting frames.
- **Results** go to folders under `build/analysis/mgsv`; `Status` gives the path. Do not commit them.

An accepted request is not a finished one. Wait until `Status` reports the capture as saved, or a new shader as submitted, before judging it.

## Actions

| Action | What it does |
|---|---|
| `Status` | Reports every subsystem below. After a stability or watch capture it also copies ReShade's log beside it |
| `Setting` | Changes any numeric setting without saving it: `-Key <key> -Value <n>` or batch `-Settings 'Key1=Val1','Key2=Val2'` |
| `EngineState` | Returns a JSON snapshot of sky/weather state, fog exposure, active camera and pose, submitted frame, post-filter cut counts, and presentation owner |
| `Dred` | Returns D3D12 Device Removed Extended Data status, removal reasons, auto-breadcrumbs, and page-fault allocations |
| `D3D12Capture` | Captures named D3D12 intermediate textures (`-Shader name1,name2` or all) and generates PNG previews via `screenshot.py --d3d12-manifest` |
| `ShaderHit` | Lightweight pixel-shader draw counter over `-Frames` with zero pixel copies (optional `-PixelShader 0x...` filter). Reports hit counts, twin CRC, target size/format, and whether the mod replaced the shader |
| `Highlight` | Replaces selected `-PixelShader 0x...` hashes with a solid diagnostic color (optional `-Color r,g,b,a`), or `-Clear` to restore |
| `Lua -Code '<chunk>'` | Runs Lua in the game and returns the first result |
| `Gamepad -Code '<steps>'` | Plays controller input without the window in front |
| `Screenshot -Label <name>` | Saves the next presented frame as a PNG from `GammaControl`'s `SV_Target0` staged at `reshade_begin_effects` before ReShade FX effects, UI composition, and ReShade's overlay (`source: pre_effects`), falling back to `ui_compose`'s UI-free scene (`scene_without_ui`) when ReShade FX does not run or the pre-overlay back buffer (`back_buffer_pre_overlay`) if `ui_compose` is inactive. Add `-PreTonemap` for linear scene color before tonemap (also writes `.npy`), `-Layers` for UI separation/Frame Generation debugging (`_hudless`, `_final_pre`, `_final_post`, `_ui`), and `-KeepRaw` to keep `.bin`/`.json` |
| `Compare` | Captures multiple named `-Presets 'Name=K1=V1,K2=V2'` (optional `-FreezeClock`, `-PreTonemap`, `-KeepRaw`), saves `state.json` per preset, restores original settings, and runs `compare_captures.py` for metrics + diff/heatmap PNGs |
| `LiveShaders`, `Reload`, `Restore`, `Compile`, `Watch` | [Shaders in the running game](#shaders-in-the-running-game) |
| `Measure`, `FrameTimeline`, `D3D12Timing`, `CpuTiming`, `PluginTiming`, `Profile` | [Timing](#timing) |
| `Stability`, `PresentWatch`, `Mark` | [Image and draw captures](#image-and-draw-captures) |
| `Ownership`, `SceneCensus` | [Engine captures](#engine-captures) |
| `ConfigureDenoiser`, `ReflectionCamera` | [Reflections](#reflections) |
| `CancelStability`, `CancelPresentWatch`, `CancelOwnership` | Stop a capture. No unfinished report is written |

**Lua.** Useful calls: `TppPlayer.Warp{pos={x,y,z}, rotY=degrees}`, `WeatherManager.SetCurrentClock(h, m, s)`, `TppClock.Stop()`, `TppWeather.ForceRequestWeather(type, 0)`, `Player.RequestToSetTargetStance(PlayerStance.STAND)`, `Player.RequestToSetCameraRotation{rotX=-pitch, rotY=yaw, interpTime=0}` and `return vars.playerPosX`. The first use hooks `lua_pcall`, and the probe then stays loaded until the game exits.

**Gamepad.** `'[{"ms":800,"left_trigger":255},{"ms":80,"left_trigger":255,"right_trigger":255}]'` aims and fires once. A step holds `buttons` (`XINPUT_GAMEPAD_*` bits), `left_trigger` and `right_trigger` (0 to 255), and `left_x`, `left_y`, `right_x` and `right_y` (-32768 to 32767) for `ms` milliseconds; what it leaves out is at rest. Once a script finishes, calls pass through to a real connected first controller; if none is connected, it stays idle so the game does not pause for a disconnect.

## Shaders in the running game

- **Single-file hot reload:** `Reload -File <path.hlsl>` compiles one `.hlsl` file (`*_0xXXXXXXXX.ps_5_0.hlsl`, `prepare_reconstruction.cs_5_0.hlsl`, or any `*.cs_5_0.hlsl` / `*.cs_6_8.hlsl`) and pushes it directly into the running game without rebuilding `mgsv-shaders`.
- **Auto-watch:** `Watch [-WatchPath <dir>]` watches `*.hlsl` and `*.hlsli` under `src/games/mgsv`, automatically recompiling and reloading changed shaders (and `.hlsl` files that `#include` a modified `.hlsli`).
- **Batch rebuild:** `LiveShaders [-BuildConfig Debug|Release] [-Shader name1,name2] [-Prebuilt]` builds `mgsv-shaders` and sends the compiled compute shaders. The default list covers Block 1 (`gtvbgi_source`, `gtvbgi`, `gtvbgi_temporal`, `gtvbgi_nrd_output`, `gtvbgi_add`), fog (`fog_volume`, `fog_visibility`, `fog_terrain_heights`, `fog_light_bins`, `fog_local_lights`, `fog_spot_shadow`, `fog_near_march`, `fog_near_temporal`), sky/clouds/shadows (`cloud_shadow`, `sky_environment`, `sky_change`, `sky_transmittance`, `sky_multiple_scattering`, `sky_view`, `terrain_sweep`), Block 2 (`scene_pyramid`, `bloom_downsample`, `bloom_kernel`, `bloom_fft_h`, `bloom_fft_v`, `bloom_near_upsample`), and water (`ocean_reflection_mips`, `ocean_deck_map`, `panorama`, `panorama_shadow`, `river_depth_mips`).
- **Feature sets:** `Reload -Feature <feature>` compiles and swaps one set, and `Restore -Feature <feature>` brings the built-in shaders back. `-SourceDirectory` takes variants from another folder, and `-PixelShader 0x...,0x...` narrows a set. `Compile` only checks.

| Feature | Shaders |
|---|---|
| `Reflections` | The whole D3D12 chain with its D3D11 preparation; history restarts |
| `ReflectionPixels` | The two reflection compositors |
| `MaterialPixels` | The material shaders of the host's `MATERIAL_SHADERS` table, the two rain writers, and deferred composition |
| `Pixels` | Any other pixel shader the mod replaces, by the game's hash; needs `-PixelShader` |
| `ShadowPixels` | The direct lights that read the contact shadow |
| `Bend` | The contact shadow's setup, clear and trace |
| `Reconstruction` | Reconstruction's input preparation; history restarts |

- **Only the code can change.** Another binding, resource, constant or thread-group size needs a build and a restart. A set that does not fit is refused, and the current shaders stay.
- **Command lists the game replays keep the shader they were recorded with.** Check which shader ran with `ShaderHit` or a capture.
- **Reference files.** The probe knows the mod's shaders by their bytes in `build/mgsv.include/embed`, read at startup. Build both add-ons before starting the game, or shaders go unrecognized.

## Timing

Measure before any image capture in the same launch, because the copies stay in the game's cached command lists until it replaces them.

| Action | Use |
|---|---|
| `Measure -Configurations 'EE','EV','VV','EE' -Label <name>` | Compares `EE`/`EV`/`VV` presets or arbitrary `'Name=Key1=Val1,Key2=Val2'` definitions (reuse `'Name'` to repeat for A/B/A drift). Runs `PluginTiming`, `FrameTimeline` (when `-IncludeTimeline` or `-Frames >= 60`), `CpuTiming`, `D3D12Timing`, and timed inventories, restores settings, and prints a delta table via `summarize_measure.py` (including p95/p99/max, GPU gaps, top plugins, D3D12 CPU submission parts, and CPU lock contention) |
| `FrameTimeline -Frames 60` | Whole-frame GPU and CPU command-list spans plus D3D11↔D3D12 `handoffs` wait, return-copy timestamps, and `list_index` on the same GPU clock |
| `D3D12Timing -Frames 120 [-NoWait]` | Both Block 1 (`diffuse`) and Block 2 (`reconstruction`) D3D12 GPU spans and per-part CPU submission timings (`signal11`, `wait12`, `execute12`, `signal12`, `wait11`, `return_copy`); waits for active streams to complete unless `-NoWait` is passed |
| `CpuTiming -Frames 120 [-NoWait]` | Opt-in CPU spinlock wait/hold/contention counts (`ExecutionGuard`), `ImmediateContextStateGuard`, `d3d11_compute_state` capture/restore (including redundant captures), and `output_size` per-draw routing overhead; zero cost when inactive |
| `PluginTiming -Frames 60` | CPU enter/exit marks per engine plugin on every thread plus worker job spans (`worker`/`end_worker`) |
| `Ownership -DrawInventory -Timing -Frames 1` | GPU time of every draw and dispatch in one frame |
| `Profile` | Draws, dispatches and lists of one frame's immediate context |

Every capture records the settings it ran under (`provenance.settings`, or `settings` in timing files).

## Image and draw captures

`Stability` records several whole frames without changing anything. Start it before reproducing the problem: it does not look back.

| Form | Records |
|---|---|
| `-Frames 120` | A timeline without images: known passes and all dispatches with their bindings and state, list execution order, copies, clears and writes. At most 600 frames |
| `-DrawInventory -Frames 1` | Every direct draw's shaders, arguments, targets and viewports. At most 2 frames |
| `-Pixels -Frames 2 -SnapshotShader <names>` | The selected draws' inputs, constants and outputs, before and after. Without a selection, a default set |
| `-Patches -Pixels -SnapshotShader <names>` | Six small rectangles of the selected draws over many frames. `-PatchRegion 0.48,0.48,0.64,0.70` records one region instead |

- **Selecting.** `-SnapshotShader` takes a pass name such as `prepare_reconstruction` or a hash. `-SnapshotRole 'ps_t18','rt0_after'` limits the textures; constant buffers are always saved with `-Pixels`. `-BudgetMiB` (default 512, up to 2048) limits the images. `-Lean` leaves the event lists out of the manifest, which otherwise takes tens of MB a frame.
- **Marking.** `Mark -Label <text>` puts a note in a running timeline.
- **Analysis.** `node analyze_stability.mjs <folder>` writes `stability-analysis.json` and `frames.tsv`. Its flags are leads, not diagnoses.

`PresentWatch -Frames 1800` watches for a rare flash at little cost: six 32 x 32 patches of the back buffer every frame. `node analyze_present_watch.mjs <folder>` lists brightness changes; add `--pq` only for HDR10 output.

### Reading a capture

- **Check what is missing first.** Limits on events and memory are strict, and the manifest lists what was left out under `omitted`.
- **A cached list recorded before the capture is reported as unknown**, not guessed. Indirect draws are not seen.
- **A bound input is not proof that the shader reads it**, and an executed dispatch is not proof that its image is right.
- **For D3D12 intermediates**, use `D3D12Capture` with named resources (`diffuse_temporal_history`, `diffuse_denoiser_signal`, `diffuse_denoiser_out`, `diffuse_output`, `reflection_depth_mips`, `reflection_raw`, `reflection_hit_info`, `reflection_normal_roughness`, `reflection_viewz`, `reflection_filtered`, `reflection_output`, `reflection_response`, `recon_fft_bloom`, `recon_scene_pyramid`, `recon_aligned_depth`, `recon_color`, `recon_motion`, `recon_depth`, `recon_rain_layer`, `recon_encoded_output`).
- **Two shaders with the same bytes** are listed as aliases, so a name alone does not tell which method ran.
- **Do not run two captures at once**, and do not call a problem fixed because a heavy capture made it disappear.

## Engine captures

**`Ownership -Frames 3`** connects each draw to what the engine was doing: the scene, view and camera it belongs to, the command node and worker job that recorded it, and the plugin that was running. It pairs with an inventory of the same frames; join the two by finished-list ID.

**`SceneCensus -Frames 60`** counts the engine's scene objects at the point where the frame's lists are locked: models, arrays, instance streams and lights, with every object's file and placement in the first frame. `-Pixels` keeps the bones of moving models, to compare with a `Stability` capture of `vs_b6` from the same frames.

## Reflections

- `ConfigureDenoiser -DenoiserMode <mode>` changes NRD's settings: `Default`, `NoStabilization` (the same as `Default` now), `SpatialOnly`, `TrackingPrepassOnly` or `ShortHistory`. It restarts history and is not saved.
- `ReflectionCamera -Frames 4` records the matrices given to NRD beside the game's. All are column-major except `current_to_previous_clip`, which is row-major. `-Pixels` adds the preparation's constants.

## One-shot captures

The buttons under the probe's entry in the Add-ons tab freeze one draw or chain, also when it is in a deferred list: the diffuse lighting chain, or the pixel draw chosen in **Pixel draw** (direct lights, composition, reflections, bloom, tone map, display). Tools can set the auto-reset event `Local\RenoDX.MGSV.LightingProbe.<process ID>.Capture`, with `.Pixel_<decimal hash>` for a pixel draw or `.DisplaySmaller` for a display draw whose input is smaller than its target.

- Lighting goes to `mgsv-specular-probe` and pixel draws to `mgsv-scaling-probe`, as tightly packed rows with a `manifest.json`.
- `analyze.py <folder>` classifies what the diffuse chain rejected and why, and writes maps. Add `--surface-sides` for captures made after the specular-facing correction of November 6, 2026.

`RunStabilityFixture` is an export that checks the capture code in a separate process, on hardware and WARP, without the game.

## Offline tools

The offline Python and PowerShell scripts for shader verification and the engine reference notes in [../mgsv/notes/README.md](../mgsv/notes/README.md) live under [tools/README.md](tools/README.md), so all development scripts stay out of `src/games/mgsv/` and are removed together with this add-on before an upstream pull request.
