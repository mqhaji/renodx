# Reflections

With Global Illumination on Enhanced, one ray per pixel is traced through the scene's depth in a direction that suits the surface's roughness, and NVIDIA's NRD denoises the result. It replaces the game's screen-space reflections, general and sortie floor. A ray that finds nothing takes the environment: the sky, or what the game's cube maps gave the surface. Rays and denoising run in the [diffuse chain's](../indirect/README.md) D3D12 submission. Water has [its own reflections](../../water/README.md).

## Constraints

- **They replace both of the game's screen-space reflections.** Do not add the sortie floor's shaded image to them, and do not restore the game's as a second fallback.
- **An unresolved ray keeps environment light.** A blocker whose color is unknown darkens only that fallback, never accepted screen light.
- **Direct light, diffuse light and the fog's in-scattering stay as they are.**
- **No mode of their own:** they switch with [Global Illumination](../indirect/README.md#constraints), in the presented main view only.
- **NRD is pinned to 4.18.0** with the bundled interface files; other versions and packings are refused.

## Settings and debug views

**Reflection Strength** blends the whole replacement. **Specular Occlusion Strength** sets how much a blocker closes the environment's share, and restarts the history. Both are under Indirect Lighting (Advanced), default to 100% and do not change the work done.

| Debug view | Shows |
|---|---|
| Reflected Light | The denoised result |
| Raw Reflections | The same before NRD, whose history continues |
| Environment Weight | The sampling weight; it can exceed one |
| Reflection Coverage | Green: the pixel has valid inputs and a result, which may be a miss. Magenta: inputs are missing |
| Game Environment Reflection | The saved environment light from deferred composition before the replacement |
| Specular Visibility | Black: the ray hit geometry. White: sky, or unknown |
| Sky Openness | How much of the sky the surface reflects |
| NRD Validation | NRD's view of history, motion, normals and jitter |

A black pixel in Reflected Light can be a valid dark hit.

## How it works

The rays run at the first skin scatter, where this frame's G-buffer exists but its lit scene does not. So a hit takes its color from the previous frame, through the hit surface's motion. A pass just before the game's reflection composite (0xDC3A84C3 or 0x93B69040) records the scene with sky, forward lighting and camera fog but without reflections, so a result never feeds back into itself. What a moving object reflects is therefore one frame old, and a surface the previous frame did not show reflects the environment for one frame.

1. **Hand-off.** The diffuse chain's [hand-off pass](../indirect/trace/gtvbgi_source.cs_5_0.hlsl) writes each pixel's normal, roughness, F0 and motion. It leaves out cube materials changed after their draw, pixels without environment light, and surfaces that reflect nothing: the denoiser would blur their black into the pixels beside them.
2. **Depth pyramids** (`reflection_mips.cs_6_8.hlsl`), one of the nearest and one of the farthest depth in each cell.
3. **Trace** (`sssr_trace.cs_6_8.hlsl`):
   - Directions come from the visible GGX normals, bounded to those that mostly reflect above the surface. At the highest roughness 2% to 5% of the rays still go below it, against 16% to 33% without the bound.
   - A surface is taken to be 0.05 units deep (`REFLECTION_SURFACE_THICKNESS`) plus a pixel's footprint. A ray skips a cell when it stays in front of its nearest surface or behind its farthest, and gets 96 steps.
   - A hit takes the color of the one pixel that showed the surface in the last frame, if the depths match; a filtered color would mix in the background at silhouettes. Screen light fades out near the screen's edge.
   - Back faces block and give no color. Sky in view gives the sky's light without the sun and moon discs, because the light draws already give surfaces those highlights.
4. **Denoise.** REBLUR_SPECULAR gets the light divided by the surface's response, without exposure, and the distance to the first hit. It keeps NRD's defaults except its final stabilization pass, which is off because a temporal method always follows. A ray below the surface counts as zero light at zero distance, as NRD expects.
5. **Resolve** (`sssr_resolve.cs_6_8.hlsl`) multiplies the response and this frame's exposure back in, with the receiver's own roughness. Surfaces without a response are valid black.
6. **Compose** (`record_reflection_scene.cs_5_0.hlsl`, `composition.hlsli`) records the scene for the next frame and blends the replacement minus the environment light into it, under the fog in front of the receiver. A pixel that a forward layer covers (scene depth nearer than the G-buffer's by more than 0.05 units) keeps its environment light. A thinner cover, such as a lamp's or the coat of an eye, counts as part of the surface.

Noise comes from the shared FAST atlas, whose 32 layers advance with the scene's camera samples. The jitter can repeat every 32 samples too, so each cycle also moves the tile. Positions subtract the camera center, which already includes the jitter.

### The environment

Composition gives each surface its environment light, and the rays spread it over directions.

- **With Sky on Enhanced** it is the [sky environment map](../../atmosphere/sky/environment.hpp) blurred over the mirror lobe, times the surface's response and how open the sky is over it, per color. The [diffuse application](../indirect/compose/gtvbgi_add.cs_5_0.hlsl) measures macro `sky_openness` from the game's light probes against the sky so rooms and shelters keep their probe balance, and exports the per-pixel bent normal and AO (`bent_ao`). `specular_composition.hlsli` then applies normalized bent-cone specular occlusion from the pixel's GGX roughness cone and that bent normal + AO cone, keeping open sky at `1.0` while closing recessed ceilings and bridges. Along each ray the trace reads the map in the ray's direction, and what the saved light holds beyond the sky stays. A cube map baked into albedo stands in where it is brighter.
- **With Sky on Vanilla** the game's reflection stays with its AO, and in rain its wet cube. Dividing by the response takes it as even light, which cannot recover directions.

### Energy

Let `E` be the integrated material response times the game's reflection rate, `T` the fog's transmission to the receiver, `B` the saved environment light, `w = BRDF * cosine / (PDF * integrated_response)`, `h` the accepted screen light's share and `V` the environment's visibility.

- The estimate is `w * (h * screen_radiance + (1 - h) * B / (E * T) * V)`, with `B`, `E` and `T` from one pixel of the previous frame.
- Resolve restores this frame's `E` and composition its `T`; the change to the scene is `strength * (replacement - B)`.
- With the sky map, the openness is `O`, the saved light over the map's in the same lobe, at most one, and the environment term becomes `O * map(direction) + max(B / (E * T) - O * expected, 0)`.
- Channels without a response use zero instead of dividing by it. Weights above one are not clamped. The response is one shared directional-albedo lookup, `GetSpecularResponse` ([brdf.hlsli](../../materials/brdf.hlsli)), in trace, resolve and composition; roughness follows the [material contracts](../../materials/README.md).

The estimate preserves uniform light on average. NRD's filtering and its removal of fireflies can bias it.

### Inputs

| Input | Source |
|---|---|
| Depth, normal, material | The G-buffer at the scatter, with rain and decals |
| Cube-material records, palette | [Material contracts](../../materials/README.md): color without the baked cube, F0 tint and second roughness |
| Captured environment | The environment light this frame's light draws added. It marks pixels that can reflect, and stands in where the previous frame did not show the surface |
| Saved environment | Deferred output 1: the specular light already in the scene, with the fog's transmission in alpha, written by the compositions 0x410AE8C5, 0xC973024D, 0x2EA8F13F, 0x59B44963, 0xBDE1F4CD and 0x6E29F0AB |
| Late scene and depth | The reflection composite's t0, and the depth bound to it, which holds the forward draws |

The late scene is sRGB-encoded and decoded once, when it is recorded.

### Files and lifetime

`runtime.hpp` holds the passes and history, `result.hpp` the images handed to D3D11, `composite.hpp` the hooks on the game's composite, and `rendering/nrd.hpp` NRD itself.

- **NRD's cameras.** The game's projection mirrors X, which confuses NRD's handedness test, so the mirror moves into the view matrix. Both views are expressed relative to the current camera in double precision, which keeps subpixel motion at large coordinates. Jitter goes in as input pixels with the opposite sign, and motion as previous minus current UV without jitter. The game's previous matrices, reconstruction's history and NRD's last camera are separate records; never swap one for another.
- **History** advances after a successful submission of consecutive camera samples. A cut, resize, change of scene ownership, a live shader reload or a change of Specular Occlusion Strength restarts it. A replay of the same scene reuses the result.
- **Failures.** Without NRD the raw result is shown with a warning. An error while recording drops that frame's submission and turns reflections off until the device ends, so it cannot take the diffuse light with it each frame. The scene then keeps its environment light, as does a scene without a camera record.
- **The game's passes.** Its traces (0xD6714838, 0xBC4665A3, 0xB301C16D, 0xA621C684) are skipped, and its blur and reduction passes (0x7B69DE2B, 0xE135BBD1, 0x051711F2, 0xA8529A23) only when they follow a skipped trace.

## Decisions

- **The previous frame's color, not a second round trip.** Tracing before composition lets reflections share the diffuse light's submission; tracing after it would need this frame's scene and another trip between the APIs.
- **The environment is divided by the response of the surface it was composed for.** With the receiver's, a grass blade's low response made the ground's light many times too bright where jitter swaps the two, and white sparkles spread over shaded ground.
- **The sky's openness is measured per color**, because a room's light comes from probes and is warmer than the sky; one share for all colors gave metal in rooms the sky's blue. Keeping `sky_openness` purely macro from the probes while handling local occlusion through normalized bent-cone overlap (`bent_ao`) avoids washing out open ground or double-darkening recessed areas under bridges.
- **The game's sky reflection is not used with Sky on Enhanced.** Its strength follows the weather's data: it vanishes on rough surfaces and in rain, and held 0.1 to 0.35 of the sky's light on cloudy days.
- **Thin covers count as the surface.** Left out, a mirror-like panel under a cover 3 mm in front kept the raw environment, about four times that of its neighbors.
- **A farthest-depth pyramid beside the nearest.** Without it a ray behind foreground geometry crossed it one pixel at a time.
- **One ray per pixel.** With the denoiser and an upscaler behind them, more rays made no visible difference.
- **Full-resolution reflections.** A prototype tracing and denoising reflections at Diffuse Resolution (1/4 pixels) with bilateral upsampling was noticeably noisier on glossy materials (such as Quiet's gold boots in the ACC) and was dropped; a combined diffuse-and-specular denoiser would have required that resolution and is ruled out too.
- **Not half a ray.** NRD's checkerboard mode saved a few percent of the frame, since the denoiser runs on every pixel either way, and made mirror edges about twice as wide.
- **Hit-distance reconstruction is off**, since diffuse and specular are not selected at random.
- **GGX on the sortie floor too.** The game mirrors it with a fixed plane and its own gain, bias and blur, which did not match the rest.

## Limits

- Only what the screen shows can be reflected, with the camera's fog in it. Hidden geometry needs [ray tracing](../../docs/DESIGN.md#ray-traced-method).
- A known blocker without a color can come out too dark.
- Under clutter such as gratings many rays run out of steps: about a fifth under a Mother Base bridge at 128 steps, one in seventy on an open deck. They take the environment.
- Curved glossy surfaces can still show slight artifacts in motion.

## The NRD library

The addon needs NRD.dll [4.18.0](https://github.com/NVIDIA-RTX/NRD/releases/tag/v4.18.0) beside `mgsvtpp.exe`, distributed separately. The interface files and packing configuration are bundled in [third_party/nrd](../../third_party/nrd/README.md), so building the addon needs neither the SDK nor an import library.

To build the DLL, configure an NRD 4.18.0 checkout as a shared Release library and build the `NRD` target from an x64 Visual Studio developer shell:

`-DNRD_STATIC_LIBRARY=OFF -DREBLUR_PERFORMANCE_MODE=OFF -DNRD_NRI=OFF -DNRD_EMBEDS_DXIL_SHADERS=ON -DNRD_EMBEDS_DXBC_SHADERS=OFF -DNRD_EMBEDS_SPIRV_SHADERS=OFF -DNRD_NORMAL_ENCODING=2 -DNRD_ROUGHNESS_ENCODING=1`

Then confirm that the SDK's `Include/NRD.h`, `Include/NRDDescs.h`, `Include/NRDSettings.h`, `Shaders/NRD.hlsli` and the configured `Shaders/NRDConfig.hlsli` are identical to the bundled copies; a matching version number does not prove the same layout. Ship the [license](../../third_party/nrd/LICENSE.txt) beside the DLL as `NRD_LICENSE.txt`.

## Checking a change

Compare raw, denoised and validation views, then Vanilla and Enhanced: ACC metal and skin, the sortie floor, Mother Base rails and puddles, rain, decals, a moving camera, and native and upscaled reconstruction. The [probe](../../../mgsv_lighting_probe/README.md) can change NRD's accumulation, stabilization and pre-pass live, record NRD's cameras beside the game's, and reload the shaders. A shorter history can hide trails without fixing their cause, so put it back to `Default` afterwards.

## References

The BRDF's are in the [materials guide](../../materials/README.md#references).

- [Tokuyoshi and Eto, Bounded VNDF Sampling for the Smith-GGX BRDF (2024)](https://gpuopen.com/download/publications/Bounded_VNDF_Sampling_for_the_Smith-GGX_BRDF.pdf): the ray directions and their density.
- [NRD integration guide](https://github.com/NVIDIA-RTX/NRD/tree/v4.18.0): packing, guides, REBLUR and validation panels.
- [AMD stochastic screen-space reflections](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/stochastic-screen-space-reflections/): hierarchical tracing reference.
