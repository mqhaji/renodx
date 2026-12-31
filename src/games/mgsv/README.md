# MGSV RenoDX

RenoDX for Metal Gear Solid V: The Phantom Pain adds HDR output and color grading, higher-precision textures, temporal reconstruction, frame generation, improved shadows and lighting, realistic water and fire, and a new sky and fog.

## Files to install

Place `renodx-mgsv.addon64` beside `mgsvtpp.exe`, with ReShade and the DLLs of the features you use:

| Feature | DLLs beside `mgsvtpp.exe` |
|---|---|
| AMD FSR (upscaling) | `amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_upscaler_dx12.dll` ([where to get them](reconstruction/fsr/README.md)) |
| NVIDIA DLSS (upscaling) | `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll` |
| Intel XeSS (upscaling) | `libxess.dll` ([where to get it](reconstruction/README.md#settings)) |
| Global Illumination | `NRD.dll` 4.18 ([how to build it](lighting/reflections/README.md#the-nrd-library)) |
| Frame generation | [The provider's DLLs](presentation/README.md#installation) |

A feature whose DLL or GPU support is missing stays off; the menu shows a red note where a control is disabled for it, and Sky falls back to the game's sky when Shader Model 6.8 or its engine hooks are unavailable.

The original `mgsvtpp.exe` works and does not need to be edited. The game checks its Direct3D functions at startup and closes without a message when ReShade has replaced them; the mod answers that check. An executable already edited to skip the check works too, and so does another mod that edits or hooks it. With ReShade but without this mod, or after a game update that the mod does not support yet, the original executable still closes at startup.

## Features

Shadows, Global Illumination, Atmosphere, Water, Fire and Bloom Type each switch between Vanilla and Enhanced, with Enhanced as the default. Global Illumination, Water and Fire need the RenoDX tone mapper.

### Temporal reconstruction

**Temporal Reconstruction** (`AntiAliasingMode`) replaces the game's FXAA with Auto (the default: Intel → XeSS, AMD → FSR, NVIDIA → DLSS), Analytical TAA, AMD FSR, NVIDIA DLSS, or Intel XeSS. FSR, DLSS, and XeSS can also render the scene at a lower resolution and rebuild it at the one set in the game with Auto quality; with DLSS, model F is the default where it is supported. Off restores FXAA. When temporal reconstruction is active, near-camera rain streaks composite through a dedicated post-reconstruction `RGBA16F` overlay (`rendering/rain_layer.hpp`) so rain keeps native opacity and sharpness while temporal history stays rain-free. Some special views and edge cases still have [limits](reconstruction/README.md#limits). See the [reconstruction guide](reconstruction/README.md).

### Frame generation

**Frame Generation** (Off by default) shows generated frames between the game's frames, with AMD FSR, NVIDIA DLSS, or Intel XeSS, while the HUD and menus stay sharp. NVIDIA DLSS can show up to six frames for each of the game's where the GPU allows. **Low Latency Mode** (`LowLatencyMode`, On by default) automatically selects NVIDIA Reflex, Intel XeLL, or AMD Anti-Lag 2 based on the active provider and GPU vendor to shorten input-to-display latency, including without frame generation. Frame generation needs temporal reconstruction. Restart the game after turning it on or changing the provider; after that it can be turned off and on while playing. See the [frame generation guide](presentation/README.md).

### Global illumination

**Global Illumination** makes nearby surfaces shade and light each other, and reflects the scene and the sky on every material that shines. In rain, porous surfaces darken and wet ones reflect the sky and the scene in place of the game's fixed image. With Sky on Enhanced, windows and lenses reflect the sky, sun and lamps as they are at that moment, where the game shows a clear noon at any hour, and splashes and raindrops no longer glow gray at night. The strengths of occlusion, bounce light and reflections are under Indirect Lighting (Advanced). It needs temporal reconstruction and Direct3D 12 Shader Model 6.8. See the guides for [indirect light](lighting/indirect/README.md) and [reflections](lighting/reflections/README.md).

### Shadows

**Shadows** softens shadows with their distance from what casts them, adds fine contact shadows, and lets hills and mountains cast shadows beyond the reach of the game's. At dawn and dusk, light comes from the sun's true height, so shadows grow long and line up with the sun in the sky. **Sun / Moon Movement**, Continuous by default, moves the sun and moon smoothly instead of in steps, so shadows glide instead of hopping. Softness and contact shadow controls are under Direct Lighting (Advanced). See the [shadow guide](lighting/shadows/README.md).

### Atmosphere (sky, clouds, and fog)

**Atmosphere** (`AtmosphereMode`) unifies the physically based sky, linear-light clouds with shadows, and two-tier volumetric fog: an enlarged `7680 x 540` froxel volume with `128^3` Perlin-Worley 3D noise, ground/valley/sea/canopy mist, HG-Draine Mie phase, two-octave multi-scattering, optical self-shadowing, and restored direct volumetric sunlight in fog, broken clouds, and sandstorms, plus half-resolution near-field volumetric shafts (`0..140 m`, requires Global Illumination on Enhanced) temporally filtered inside Block 1 on D3D12 SM 6.8. With Global Illumination on Enhanced, shade takes the color of the sky, and an overcast sky lights the ground softly without shadows. See the guides for the [sky](atmosphere/sky/README.md), [clouds](atmosphere/clouds/README.md), and [fog](atmosphere/fog/README.md).

### Water

**Water** makes rivers, ponds and puddles look like water. Shallow water shows its bed, darker and bent by the surface, with moving bright patches in sunlight; deep water hides it. The surface reflects the banks, trees, people and sky, more at a low angle, also where you have looked before and no longer see. Rain leaves rings. With Sky on Enhanced, the sea at Mother Base takes its color from the sun, the moon and the sky instead of staying one blue. Its waves show far out and break into white foam, the sun and moon glitter on them, and the platforms cast their shadows on it. The marsh is unchanged. See the [water guide](water/README.md).

### Fire

**Fire**, under Effects, gives flames, fireballs, embers and scorch marks the color and brightness of real fire, and lets you see through thin flames. The game's are much dimmer than the light they cast, and some look pink. Fires that are not meant to look real, such as blue flames, keep the game's look. See the [effects guide](effects/README.md).

### Draw distance

**Shadow Distance** sets how far from the camera objects cast shadows in sunlight and moonlight, and **Object Distance** how far objects, plants and lights stay visible and keep their detailed models. The defaults are 3.0x and 2.0x the game's distances. Shadows close to the camera stay as sharp at any distance; the rest get coarser as it grows. Both use more CPU time as they go up. For Object Distance, 1.0x is the game's distance at Extra High, and the slider replaces what the game's options or another mod set. See the [draw distance guide](draw_distance/README.md).

### Image and output

- **Tone Mapper**, brightness, 10-bit IS-FAST TPDF output dithering (`FxDitherStrength`), and color grading are in the [tone mapping guide](tonemap/README.md).
- **Bloom Type** blends bloom in linear light, without the haze of the game's. **Bloom** sets its strength. See the [bloom guide](postprocess/bloom/README.md).
- **UI Visibility**, under Output, hides the game's menus, text and HUD for this session. The game still takes menu input while they are hidden.

### Presets

Reset All restores the defaults. Preset Off selects Vanilla for every feature and the game's draw distances. Both leave Temporal Anti-Aliasing and Frame Generation as they are, and show the UI again.

## Guides

| Guide | Contents |
|---|---|
| [Temporal reconstruction](reconstruction/README.md) | Reconstruction methods and upscaling, with depth of field and motion blur at output size |
| [Frame generation](presentation/README.md) | FSR, DLSS, and XeSS Frame Generation, Low Latency Mode (Reflex, XeLL, Anti-Lag 2), and how frames reach the screen |
| [Indirect lighting](lighting/indirect/README.md), [reflections](lighting/reflections/README.md) | The two halves of Global Illumination |
| [Direct lighting](lighting/shadows/README.md) | Shadow filtering, contact shadows, terrain shadows and the sun's movement |
| [Materials](materials/README.md) | What the G-buffer holds, how materials are decoded, and wet surfaces |
| [Sky](atmosphere/sky/README.md), [clouds](atmosphere/clouds/README.md), [fog](atmosphere/fog/README.md) | The atmosphere |
| [Water](water/README.md) | Rivers, ponds, puddles and the sea |
| [Glass](lighting/forward/README.md) | What windows and lenses mirror |
| [Effects](effects/README.md) | Fire, splashes and raindrops, and the light on smoke and dust |
| [Draw distance](draw_distance/README.md) | Shadow Distance and Object Distance |
| [Bloom](postprocess/bloom/README.md) | Vanilla and Enhanced bloom |
| [Tone mapping and grading](tonemap/README.md) | The final tone map, the game's color LUT in HDR, and output brightness |
| [Engine table](engine/README.md) | What the mod relies on in the game executable, and how to move it to a new game build |
| [Architecture](docs/ARCHITECTURE.md) | File ownership, frame order, and rules that features share |
| [Render map](docs/render-map.html) | A captured frame, stage by stage, with its shaders and targets |
| [Engine plugins](docs/render-engine.html) | What each of the engine's render plugins does, read from the executable |
| [Engine and game notes](notes/README.md) | Verified notes on how the unmodified game works |
| [Roadmap](ROADMAP.md) | What is not done yet, in order |
| [Design](docs/DESIGN.md) | How the parts that are not built yet are meant to work |

## Build and deploy

Build the `mgsv` target through CMake Tools. Builds may run while the game is open. Close the game before copying `renodx-mgsv.addon64` or a DLL beside `mgsvtpp.exe`: the mod's hooks stay installed until the process exits.

After shader or shared-layout changes, compare the compiled shaders under `build/mgsv.include/embed` with what the add-on embeds, since a successful build can leave stale ones. Tests, captures and analysis files stay local. The lighting probe (`src/games/mgsv_lighting_probe`) is a separate development add-on that also holds the offline analysis and verification scripts under `tools/`; it is tracked on the development branch and removed before an upstream pull request.

## Checking a build in the game

1. RenoDX loads, and saved settings survive a restart. Reset All and Preset Off leave reconstruction as it was.
2. The [lighting](lighting/indirect/README.md#build-and-gameplay-checks), [shadow](lighting/shadows/README.md#diagnostics-and-verification) and [reconstruction](reconstruction/README.md#checking-a-change) checks. Include bloom, depth of field, motion blur, SDR and HDR in the same visit.
3. `ReShade.log` shows no repeated setup failures.
4. Compare performance at a fixed camera with On, Off and On again, with debug views and captures off.
