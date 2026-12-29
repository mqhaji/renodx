# MGSV RenoDX

RenoDX for Metal Gear Solid V: The Phantom Pain adds HDR output and color grading, higher-precision textures, temporal reconstruction, improved shadows, screen-space lighting, realistic water and fire, and a new sky and fog.

## Guides

| Guide | Contents |
|---|---|
| [Render map](docs/render-map.html) | Frame explorer (every stage and job with its shaders, targets, and RenoDX cuts), engine plugins, RenoDX lighting handoffs, resource sizes, CPU/GPU dependencies, native shader chains, and current validation |
| [Engine plugins](docs/render-engine.html) | Plugin explorer: what each engine render plugin records, its jobs, branches, and shaders, read from the executable with evidence addresses |
| [Temporal reconstruction](reconstruction/README.md) | Reconstruction methods, upscaling quality, controls, compatibility, and testing |
| [Indirect lighting](lighting/indirect/README.md) | Diffuse AO/GI, diagnostics, and limitations |
| [Reflections](lighting/reflections/README.md) | DX12 stochastic SSR, environment replacement, and native-pass bypass |
| [Direct lighting](lighting/shadows/README.md) | Shadow-map filtering, contact shadows, controls, and testing |
| [Sky](atmosphere/sky/README.md) | The physical sky, the sun and moon, the sky environment map, and why each part of the game's sky was kept or replaced |
| [Clouds](atmosphere/clouds/README.md) | The linear-light cloud blend and the cloud shadows |
| [Fog](atmosphere/fog/README.md) | The enlarged fog volume, shadows and local lights in the fog, controls, and limits |
| [Water](water/README.md) | Rivers, ponds, puddles and the sea: files, how the draws work, and how to check changes |
| [Bloom](postprocess/bloom/README.md) | Vanilla and Enhanced bloom, color handling, and testing |
| [Frame generation](presentation/README.md) | AMD FSR and NVIDIA DLSS Frame Generation, installation, settings, how frames reach the screen, and limits |
| [Engine table](engine/README.md) | What the mod relies on in the game executable, and how to move it to a new game build |
| [Rendering architecture](docs/ARCHITECTURE.md) | File ownership, frame order, shared layouts, and submission rules |
| [Roadmap](ROADMAP.md) | What is not done yet, in order, with the checks still open and the decisions that wait for the owner |
| [Planned design](docs/DESIGN.md) | How the planned lighting methods, atmosphere, water, frame generation and settings are meant to work, how the mod should survive game updates, the planned folder layout, and how each claim is known |

## Temporal reconstruction

**Temporal Reconstruction** selects Off (Vanilla FXAA), Analytical TAA, FSR, or NVIDIA DLSS. Analytical TAA runs at native resolution. FSR and DLSS can reconstruct a lower-resolution scene at the output resolution, which is the size the game renders at for its resolution setting. In the game's borderless mode the window stays at desktop size and the picture is scaled to fit it, as the game does. New profiles use FSR with Auto quality. FSR requires AMD's matching `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` beside the game executable; see [FSR installation](reconstruction/fsr/README.md). DLSS requires NVIDIA's Streamline DLLs `sl.interposer.dll`, `sl.common.dll` and `sl.dlss.dll` and a compatible `nvngx_dlss.dll` beside the game executable; model F is the default when supported.

All three reconstruction methods run on a shared D3D12 backend before bloom and DoF. Input preparation decodes scene color while writing shared textures; output encoding preserves the game's scene format and alpha. Native game rendering remains on D3D11.

Reconstruction stays independent of RenoDX presets. Off restores the original camera projection and FXAA. Rain flashes and some special-view issues remain unresolved; see the [current limitations](reconstruction/README.md#known-limitations-and-validation-status).

## Frame generation

**Frame Generation** selects Off, AMD FSR or NVIDIA DLSS, with Off selected by default. Either shows generated frames between the game's frames, and the HUD and menus stay sharp. NVIDIA DLSS can show up to six frames for each of the game's where the GPU allows, and keeps NVIDIA Reflex on while it generates. An NVIDIA Reflex Low Latency control in the same section (On by default) shortens the time from input to display, also without frame generation. Motion blur is halved while generated frames are shown. Frame generation needs temporal reconstruction (Analytical TAA, FSR or DLSS) and the provider's DLLs beside the game executable: AMD's matching `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_framegeneration_dx12.dll`, or NVIDIA's Streamline DLLs with `nvngx_dlssg.dll`. Restart the game after turning it on or changing the provider; after that it can be turned off and on while playing. See the [frame generation guide](presentation/README.md).

## Indirect lighting

**Global Illumination** selects Vanilla or Enhanced for diffuse AO/GI and reflections together, with Enhanced selected by default. It runs in the presented main view only and needs the RenoDX tone mapper, NRD.dll 4.18 in the game folder, Direct3D 12 Shader Model 6.8 and temporal reconstruction (Analytical TAA, FSR or DLSS): if any is missing it is off, and its controls are grayed out with a red note saying why. GT-VBGI supplies diffuse AO/GI on D3D11 before skin scattering, and NRD denoises it on DX12. The DX12 reflection rays run in the same DX12 submission and take each hit's color from the previous frame's scene, recorded at the native late reflection compositor after deferred composition and intervening sky/forward draws. AO affects supported ambient diffuse; direct light keeps its own shadows. In rain, porous surfaces darken and wet ones reflect the sky and the scene in place of the game's fixed reflection image. With Sky on Enhanced, windows and lenses reflect the sky, sun and lamps as they are at that moment, where the game shows a clear noon at any hour. Splashes and raindrops do too, where the game's glow gray at night.

Screen reflections replace the saved native environment term in linear light while preserving receiver fog transmission. General surfaces and the sortie floor use one GGX estimator with NRD specular denoising on the shared DX12 backend. Enhanced skips the corresponding native traces and their dependent filters/copies. Missing inputs retain environment light. Ambient occlusion, bounce light, reflection and specular occlusion strengths remain separate under Indirect Lighting (Advanced). Install the matching NRD.dll beside the game executable; see the [reflection guide](lighting/reflections/README.md) for inputs, dependency packing, debug views and limitations.

## Direct lighting

**Shadows** selects Vanilla or Enhanced under Direct Lighting, with Enhanced selected by default. Enhanced combines contact-hardening shadow-map filtering with Bend screen-space contact shadows, and lets hills and mountains cast the sun's and moon's shadow beyond the reach of the game's shadows. At dawn and dusk Enhanced lights surfaces from the sun's true height, where the game holds the light at least 29 degrees up, so shadows grow long and line up with the sun in the sky. It affects direct diffuse and specular lighting while preserving native environment reflections, masks, fades, and alpha. **Sun / Moon Movement**, shown with Enhanced and set to Continuous by default, moves the sun and moon smoothly instead of in the game's steps, so their shadows glide instead of hopping. **Shadow Softness** controls the shared source size. Softness, Contact Shadow Length, the Contact Shadow Spotlight Limit, and diagnostics are under Direct Lighting (Advanced). See the [shadow guide](lighting/shadows/README.md).

## Atmosphere

**Sky** selects Vanilla or Enhanced, with Enhanced selected by default. Enhanced draws a physically based sky for the time of day and weather, close to the game's sky colors, shows the sun and moon as bright discs that clouds and fog hide, blends the clouds with the sky in linear light, which keeps their bright edges, and lets the clouds cast moving shadows on the world and in the fog. With Global Illumination on Enhanced, the sun's and moon's light under an overcast sky, in rain, fog and sandstorms arrives as soft light from the sky, without shadows. Reflections show the sky and its clouds where the screen has nothing to reflect, and with Global Illumination on Enhanced, shade takes the color of the sky. It needs Direct3D 12 Shader Model 6.8; without it the game's sky stays. See the [sky guide](atmosphere/sky/README.md) and the [cloud guide](atmosphere/clouds/README.md).

**Fog** selects Vanilla or Enhanced, with Enhanced selected by default. Enhanced makes the fog react to light: shadows cut through it, lamps light it, it thins out higher up, and thick fog drifts. Each weather and time of day keeps the game's fog colors and amount. Restart the game after changing it. See the [fog guide](atmosphere/fog/README.md).

## Water

**Water** selects Vanilla or Enhanced, with Enhanced selected by default. Enhanced makes rivers, ponds and puddles look like water. Shallow water shows its bed, darker and bent by the surface, and deep water hides it. The surface reflects what is on screen, the banks, trees, people and sky, more at a low angle and less when looking down into it, and with Sky on Enhanced it reflects the sky beyond the screen too. It also keeps what the screen has shown around you, so reflections carry on behind your character and past the screen's edge where you have looked before. Sunlight on water follows the clouds, the weather and the shadows around it, far away too with Shadows on Enhanced. Far water blurs what it reflects as its ripples do, rain leaves rings, and fog over water is as smooth as over land. In sunlit shallow water the ripples cast moving bright patches on the bed; **Caustics** under Water (Advanced) sets how strong they are. With Sky on Enhanced, the sea at Mother Base takes its color from the sun, the moon and the sky instead of staying one blue: gray under an overcast sky, golden toward a low sun, dark at night. It mirrors the sky, more toward the horizon, its waves show far out and break into white foam with turquoise water around it, and the sun and the moon glitter on them. The platforms cast their shadows on it, far ones too. It needs the RenoDX tone mapper. The marsh is unchanged.

## Fire

**Fire**, under Effects, selects Vanilla or Enhanced, with Enhanced selected by default. The game's flames are much dimmer than the light they cast, and some look pink. Enhanced gives flames, fireballs, embers and scorch marks the color and brightness of real fire, and lets you see through thin flames. Fires that are not meant to look real, such as blue flames, keep the game's look. It needs the RenoDX tone mapper.

## Draw distance

**Shadow Distance** sets how far from the camera objects cast shadows in sunlight and moonlight, and **Object Distance** how far objects, plants and lights stay visible and keep their detailed models. Both are multiples of the game's distances, with 3.0x for shadows and 2.0x for objects by default. Shadows close to the camera stay as sharp at any distance; the rest get coarser as it grows. Both work with Shadows on Vanilla or Enhanced, and both use more CPU time as they go up. For Shadow Distance, 1.0x is the distance the game sets in each area. For Object Distance, 1.0x is the game's distance at Extra High, and the slider replaces what the game's options or another mod set. Preset Off leaves both alone.

## Bloom

**Bloom Type** selects Vanilla or Enhanced, with Enhanced as the default. Both reuse the game's passes. Enhanced blends the scene with filtered linear light; native lens flares remain additive. **Bloom** controls strength. See the [bloom guide](postprocess/bloom/README.md).

## Precision and presets

Precision upgrades work independently of HDR output and reconstruction. The engine itself creates scene color, its `TEMPORARY_OUTPUT` copy, both velocity targets, the color-grading LUTs, and the bloom images as RGBA16F: RenoDX changes their format where the engine creates them, by name, on the verified executable. Depth of field and motion blur keep the scene in temporaries that SSAO, DoF parameters, and rain's material layer use as 8-bit, so those stay 8-bit: the two plugins instead receive separate RGBA16F images, which the engine creates and resizes beside its temporaries and hands over when each plugin looks its temporaries up. RenoDX keeps no copies of game textures and redirects no bindings. Float storage can still contain encoded color.

Preset Off selects Vanilla for Shadows, Global Illumination, Fog, Sky, Water and Fire and the game's draw distances. Reset All restores defaults. Both leave Temporal Anti-Aliasing and Frame Generation as they are. Vanilla/0 tonemapping is not full Preset Off; other selected effects and grading controls can remain active.

**UI Visibility**, under Output, selects Hide or Show for native menus, text, and HUD. This is a session control: it is not saved and starts at Show each launch. The RenoDX overlay remains available, and the game still handles menu input while hidden. Reset All and Preset Off select Show again.

## Game executable

The game checks its Direct3D functions at startup and closes without a message when ReShade has replaced them. The mod answers that check, so the original `mgsvtpp.exe` works and does not need to be edited. An executable already edited to skip the check works too, and so does another mod that edits or hooks the check. With ReShade but without this mod, or after a game update that the mod does not support yet, the original executable still closes at startup.

## Build and deploy

Build the `mgsv` target through CMake Tools with the approved configuration. Builds may run while MGSV is open. Stop the game before deploying `renodx-mgsv.addon64` beside `mgsvtpp.exe`, then restart. Camera hooks remain installed until the process exits; do not unload or replace the addon while playing. Replace the DLSS DLL only with the game stopped too.

After shader or shared-layout changes, compare the compiled shaders under `build/mgsv.include/embed`, generated header payloads, and final addon embeds. A successful build alone can leave stale embeds. Tests, captures, and analysis artifacts remain local-only. The lighting probe (`src/games/mgsv_lighting_probe`) is a separate development addon outside the standalone addon build; it is tracked on the development branch and removed before an upstream pull request.

## Manual validation

1. Confirm RenoDX loads and saved settings survive restart. Exercise Reset All and Preset Off; reconstruction must remain independently selected.
2. Follow the [lighting checks](lighting/indirect/README.md#build-and-gameplay-checks) for AO/GI, native reflections, skin, foliage, fog, and missing-input fallback.
3. Follow the [shadow checks](lighting/shadows/README.md#diagnostics-and-verification) for sun/moon, local lights, contact edges, and different rendering resolutions.
4. Follow the [reconstruction matrix](reconstruction/README.md#manual-validation) for method and quality changes, animation, loading, menus, resizing, and special views. Include bloom, DoF, motion blur, SDR/HDR, and UI clipping in the same visit.
5. Check the fresh ReShade log for repeated setup failures. Command-recording messages do not prove GPU completion, valid history, or performance. Compare performance at a fixed camera with clean On / Off / On runs and diagnostics/capture copies disabled.

The existing On/Off RenderDoc captures establish native order and resource relationships but omit addon work. Local API tests and completed probe captures cover specific cases, not every game path. Fresh gameplay checks are still required after structural changes.
