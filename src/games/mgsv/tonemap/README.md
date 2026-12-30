# Tone mapping and grading

The game tone maps in many places: deferred composition, the sky, the clouds, the sea and some effects each apply a curve to their own color and encode it, so nothing brighter than white is left for an HDR display. With Tone Mapper on RenoDX the mod leaves those curves out, keeps the scene's full range to the end of the frame, and tone maps the finished image once.

## Constraints

- **One final tone map, in the last pass.** The RenoDX grading and roll-off, or the Vanilla clamp, and the scale from UI Brightness to Game Brightness exist only in the [GammaControl port](../presentation/output/GammaControl_0x1FF96E86.ps_5_0.hlsl). The Tonemap pass leaves the scene sRGB-encoded and untonemapped, for the passes after it.
- **The game's color LUT always runs.** It holds the look the artists gave each place and time, so HDR grades an SDR copy and carries the grade back. It is never skipped.
- **The roll-off works on each channel.** A very bright color moves toward white. Do not add a step that restores its hue or luminance.
- **A port keeps the game's curve for Vanilla only.** `ApplyTppTonemap` does that by itself; the filmic deferred composition skips `ApplyUnchartedFilmicTonemap` with the RenoDX tone mapper.

## Files

| File | Contents |
|---|---|
| `tonemap.hlsli` | The game's two curves, the color LUT and its upgrade to HDR, the grading, and the final tone map |
| `uncharted2extended.hlsli` | The filmic curve continued in a straight line past its inflection point. No pass uses it now, since the filmic composition skips its curve |
| `Tonemap_0xE04D1471.ps_5_0.hlsl` | The game's tonemap pass: bloom and the color LUT |
| `Tonemap_1DLUT_0xC0C26E46.ps_5_0.hlsl` | Its other variant, which grades with a matrix and a curve per channel. Its output stays SDR |

The encoding for the display is in `presentation/output/swap_chain_encoding.hlsli`, and the output mode and brightness values are in `presentation/output/output.hpp`.

## How it works

1. **Scene passes.** Each port leaves out the game's curve and writes the scene sRGB-encoded into a float target.
2. **The Tonemap pass** adds [bloom](../postprocess/bloom/README.md) and the color LUT (`Sample2DLUTWithScaling`). The LUT is 16 texels a side and takes SDR, so its input is a copy whose smallest and largest channels are compressed below 1, with the middle one keeping its place between them. The upgrade then adds back what the compression took from those two channels, times the grade's gain on each, measured from the LUT's black. The LUT is read tetrahedrally, which blends grays from its gray entries only.
3. **The last pass** decodes the image, which now also holds what the game draws after post-processing, such as target markers, and runs `ApplyFinalTonemap`: exposure, the 2.2 emulation, contrast and the other tonal controls around middle gray (0.18), a roll-off that leaves everything up to middle gray alone and approaches the peak smoothly, and last the saturation controls in BT.2020. The tonal controls and the roll-off work in custom primaries that the HITMAN mod uses too. Colors are clamped to BT.2020, without gamut compression.
4. **Film grain and 10-bit dithering.** Film grain is added in linear light, the scene is scaled to Game Brightness, and the image is encoded as gamma 2.2 for SDR or BT.2020 PQ for HDR. `GammaControl` then applies 10-bit TPDF output dithering in encoded code-value space by subtracting the two uncorrelated uniform channels of the shared `128x128x32` IS-FAST blue-noise array (`assets/noise/`) with decorrelated RGB offsets, `CUSTOM_SHADOW_NOISE_FRAME` animation, and a `2x` endpoint guard that preserves exact `0.0` blacks and `1.0` peak whites (`Output Dithering` scales the step: `100` is one 10-bit step, `0` turns it off, up to `200`). At Present, `ui_compose` passes non-UI pixels through bit-for-bit untouched and applies variance-matched uncorrelated dithering (`sqrt(1 - share^2)`, layer offset `16`) only where UI blends over the scene at UI Brightness ([frame generation guide](../presentation/README.md#how-it-works)).

On Vanilla every pass keeps its curve, the LUT is read as the game reads it, the last pass clamps the scene to 1, and the encoding applies the game's gamma curve.

## Settings

| Control | Key | Default |
|---|---|---|
| Output Mode | `OutputMode` | HDR |
| Peak Brightness | `ToneMapPeakNits` | The display's reported peak, 100 nits if RenoDX upgraded the swap chain, else 1000 |
| Game Brightness, UI Brightness | `ToneMapGameNits`, `ToneMapUINits` | 203 nits |
| SDR EOTF Emulation | `GammaCorrection` | 2.2 |
| Tone Mapper | `ToneMapType` | RenoDX |
| Scene Grading | `ColorGradeScene` | 100 |
| Scene Grading Scaling | `ColorGradeSceneScaling` | 100 |
| Output Dithering | `FxDitherStrength` | 100 |

- Scene Grading blends from the ungraded color to the LUT's grade. Scene Grading Scaling removes the raised black that some of the game's LUTs have.
- The other Color Grading controls start at values that change nothing, and only the RenoDX tone mapper has them.
- SDR output sets the peak, Game Brightness and UI Brightness alike, so the roll-off ends at white.
- Global Illumination, Water and Fire need the RenoDX tone mapper.

## Decisions

- **A roll-off per channel, not PsychoV.** Restoring hue or luminance after a tone map fights what a bright color does on film and in the eye. PsychoV was the tone mapper before.
- **The LUT's input is compressed by its smallest and largest channels.** With the largest alone, saturated colors lost their place between the channels.
- **The tone map is in the last pass, not in the Tonemap pass**, because frame generation needs the image without the UI and the game still draws after post-processing.
