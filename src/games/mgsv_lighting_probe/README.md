# MGSV Lighting Probe

A development add-on that inspects the running game beside the MGSV add-on: it changes settings, swaps shaders, moves the player, and records what the renderer did. It is not part of a release. It does nothing until asked, and never at startup.

- **Build:** target `mgsv_lighting_probe`, together with `mgsv` and from the same tree. The two share structures, and most features refuse an add-on that does not match.
- **Install** both while the game is closed. Restart the game to add or remove the probe.
- **Control:** `control.ps1 -Action <action>`, or some captures from its entry in ReShade's Add-ons tab. The game must be presenting frames.
- **Results** go to folders under `build/analysis/mgsv`; `Status` gives the path. Do not commit them.

An accepted request is not a finished one. Wait until `Status` reports the capture as saved, or a new shader as submitted, before judging it.

## Actions

| Action | What it does |
|---|---|
| `Status` | Reports everything below. After a capture it also copies ReShade's log beside it |
| `Setting -Key <key> -Value <n>` | Changes a setting as the menu does, without saving it. Takes `DirectLighting*`, `IndirectLighting*`, `FxTemporalReconstructionMode` and `FxUpscalingQuality`. Changing anything in the menu afterwards saves the current values, this one included |
| `Lua -Code '<chunk>'` | Runs Lua in the game and returns the first result |
| `Gamepad -Code '<steps>'` | Plays controller input without the window in front |
| `Screenshot -Label <name>` | Saves the next presented frame as a PNG, HUD included |
| `LiveShaders`, `Reload`, `Restore`, `Compile` | [Shaders in the running game](#shaders-in-the-running-game) |
| `Measure`, `FrameTimeline`, `D3D12Timing`, `PluginTiming`, `Profile` | [Timing](#timing) |
| `Stability`, `PresentWatch`, `Mark` | [Image and draw captures](#image-and-draw-captures) |
| `Ownership`, `SceneCensus` | [Engine captures](#engine-captures) |
| `ConfigureDenoiser`, `ReflectionCamera` | [Reflections](#reflections) |
| `CancelStability`, `CancelPresentWatch`, `CancelOwnership` | Stop a capture. No unfinished report is written |

**Lua.** Useful calls: `TppPlayer.Warp{pos={x,y,z}, rotY=degrees}`, `WeatherManager.SetCurrentClock(h, m, s)`, `TppClock.Stop()`, `TppWeather.ForceRequestWeather(type, 0)`, `Player.RequestToSetTargetStance(PlayerStance.STAND)`, `Player.RequestToSetCameraRotation{rotX=-pitch, rotY=yaw, interpTime=0}` and `return vars.playerPosX`. The first use hooks `lua_pcall`, and the probe then stays loaded until the game exits.

**Gamepad.** `'[{"ms":800,"left_trigger":255},{"ms":80,"left_trigger":255,"right_trigger":255}]'` aims and fires once. A step holds `buttons` (`XINPUT_GAMEPAD_*` bits), `left_trigger` and `right_trigger` (0 to 255), and `left_x`, `left_y`, `right_x` and `right_y` (-32768 to 32767) for `ms` milliseconds; what it leaves out is at rest. The controller stays connected until the game exits, and a real first controller does nothing meanwhile.

## Shaders in the running game

`LiveShaders` builds `mgsv-shaders` and sends the compute shaders of the diffuse gather, the fog, the cloud shadow, the sky's maps and the water's panorama. `-Prebuilt` sends the compiled files as they are. The names are listed in `control.ps1`.

`Reload -Feature <feature>` compiles and swaps one set, and `Restore -Feature <feature>` brings the built-in shaders back. `-SourceDirectory` takes variants from another folder, and `-PixelShader 0x...,0x...` narrows a set. `Compile` only checks. Every compile keeps its source, bytecode, log and hashes in `mgsv-probe-control`.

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
- **Command lists the game replays keep the shader they were recorded with.** Check which shader ran with a capture. Captures name a live shader by its original hash and record the edited bytes' hashes.
- **Revisions.** `revision` is the last accepted, `active_revision` the one installed, `submitted_revision` the one the GPU was given.
- **Reference files.** The probe knows the mod's shaders by their bytes in `build/mgsv.include/embed`, read at startup. Build both add-ons before starting the game, or shaders go unrecognized.

## Timing

Measure before any image capture in the same launch, because the copies stay in the game's cached command lists until it replaces them.

| Action | Use |
|---|---|
| `Measure -Configurations 'EE','EV','VV','EE' -Label <name>` | Compares settings at a fixed camera |
| `FrameTimeline -Frames 60` | The cost of a change in whole frames |
| `D3D12Timing -Frames 120` | The D3D12 passes |
| `PluginTiming -Frames 60` | CPU time per engine plugin on the build thread |
| `Ownership -DrawInventory -Timing -Frames 1` | GPU time of every draw and dispatch in one frame |
| `Profile` | Draws, dispatches and lists of one frame's immediate context |

- **`Measure`.** Each configuration is a letter for Shadows and one for Global Illumination, E for Enhanced and V for Vanilla. Builds from before the single Global Illumination mode take three, for Shadows, Diffuse Lighting and Reflections. For each it waits `-WarmupSeconds`, records plugin timing without GPU queries, then D3D12 timing, then `-Captures` timed inventories, and it puts the settings back even after an error. Repeat the first at the end to see drift. `-Overrides 'Key=Value'` holds other settings.
- **`FrameTimeline`** puts two timestamps around each command list and none around draws, so the frame keeps its length. Time between two lists is immediate work, a hand-over to D3D12, or idle.
- **`D3D12Timing`** lists the spans of each stream in order. A stream's total against the gap it leaves on the D3D11 side is the cost of the hand-over.
- **Timed inventories** add work to every draw and their spans can overlap. Compare stages within one capture, and do not add them up.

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
- **Useful sets.** Reflections: `0xDC3A84C3` with `ps_t18`, `ps_t19`, `ps_t20` and `rt0_after`, which are the reflected light, the environment's weight, the game's environment and the result. The gather's surface: `gtvbgi_source` with `cs_u5_after` to `cs_u7_after`, which are normals and roughness, F0, and motion. Materials: ask for `ps_t30` (albedo) and `ps_t31` (diffuse energy) by name.
- **Marking.** `Mark -Label <text>` puts a note in a running timeline.
- **Analysis.** `node analyze_stability.mjs <folder>` writes `stability-analysis.json` and `frames.tsv`. Its flags are leads, not diagnoses.

`PresentWatch -Frames 1800` watches for a rare flash at little cost: six 32 x 32 patches of the back buffer every frame. `node analyze_present_watch.mjs <folder>` lists brightness changes; add `--pq` only for HDR10 output. A flash can fall outside the patches.

### Reading a capture

- **Check what is missing first.** Limits on events and memory are strict, and the manifest lists what was left out under `omitted`.
- **A cached list recorded before the capture is reported as unknown**, not guessed. Indirect draws are not seen.
- **A bound input is not proof that the shader reads it**, and an executed dispatch is not proof that its image is right.
- **D3D12 work is not captured**: upscaling, frame generation, denoising and reflections. Capture what goes in and comes out on D3D11.
- **Two shaders with the same bytes** are listed as aliases, so a name alone does not tell which method ran.
- **A draw without a color target is often normal**: depth, stencil and UAV work, and the mod's enlarged depth. So is a read of an original whose clone is active.
- **Do not run two captures at once**, and do not call a problem fixed because a heavy capture made it disappear.

## Engine captures

**`Ownership -Frames 3`** connects each draw to what the engine was doing: the scene, view and camera it belongs to, the command node and worker job that recorded it, and the plugin that was running. It pairs with an inventory of the same frames; join the two by finished-list ID.

- `plugins` holds enter and exit marks with names and depth. With `-DrawInventory` each draw carries its plugin path and its views' formats. `native_format` is the game's format where a clone replaced it.
- `engine_render_targets` lists the engine's render target table by name hash.
- `projections` holds the matrices the engine used for light volumes, terrain decals and the sky's rays.
- Before trusting coverage, check `missing_workers`, `unknown_work`, `unknown_executions`, `matrix_mismatches`, `identity_failures`, `failed_finishes`, `dropped_events` and `capture_failed`. The first frame can have begun before the capture, so ask for two frames when you need a whole one.
- It copies no pixels. Use one frame in busy outdoor scenes.

**`SceneCensus -Frames 60`** counts the engine's scene objects at the point where the frame's lists are locked: models, arrays, instance streams and lights, with every object's file and placement in the first frame. `-Pixels` keeps the bones of moving models, to compare with a `Stability` capture of `vs_b6` from the same frames. It only reads, and an object freed meanwhile counts in `failed_reads`.

## Reflections

- `ConfigureDenoiser -DenoiserMode <mode>` changes NRD's settings: `Default`, `NoStabilization` (the same as `Default` now), `SpatialOnly`, `TrackingPrepassOnly` or `ShortHistory`. It restarts history and is not saved. Less trailing with a short history does not prove that the input is right.
- `ReflectionCamera -Frames 4` records the matrices given to NRD beside the game's. All are column-major except `current_to_previous_clip`, which is row-major. `-Pixels` adds the preparation's constants.

## One-shot captures

The buttons under the probe's entry in the Add-ons tab freeze one draw or chain, also when it is in a deferred list: the diffuse lighting chain, or the pixel draw chosen in **Pixel draw** (direct lights, composition, reflections, bloom, tone map, display). Tools can set the auto-reset event `Local\RenoDX.MGSV.LightingProbe.<process ID>.Capture`, with `.Pixel_<decimal hash>` for a pixel draw or `.DisplaySmaller` for a display draw whose input is smaller than its target.

- Lighting goes to `mgsv-specular-probe` and pixel draws to `mgsv-scaling-probe`, as tightly packed rows with a `manifest.json`.
- `analyze.py <folder>` classifies what the diffuse chain rejected and why, and writes maps. Add `--surface-sides` for captures made after the specular-facing correction of November 6, 2026.
- Direct lights include the contact mask (t18) and its dispatch data (t19). After `Reload -Feature Bend`, spare words of that data record the reach, the light's position and the setup's generation.
- **Capture reflection resolve** belongs to the retired D3D11 reflections. Use `Stability` for the current ones.

`RunStabilityFixture` is an export that checks the capture code in a separate process, on hardware and WARP, without the game.

## Offline tools

The offline Python and PowerShell scripts for shader verification and the engine reference notes in [../mgsv/notes/README.md](../mgsv/notes/README.md) live under [tools/README.md](tools/README.md), so all development scripts stay out of `src/games/mgsv/` and are removed together with this add-on before an upstream pull request.
