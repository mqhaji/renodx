# Tone mapping and grading

The game tone maps in many places: deferred composition, the sky, the clouds, the sea and some effects each apply a curve to their own color and encode it, so nothing brighter than white is left for an HDR display. With Tone Mapper on RenoDX the mod leaves those curves out, keeps the scene's full range to the end of the frame, and tone maps the finished image once.

## Constraints

- **One final tone map, in the last pass.** The RenoDX grading and roll-off, or the Vanilla clamp, and the scale from UI Brightness to Game Brightness exist only in the [GammaControl port](../presentation/output/GammaControl_0x1FF96E86.ps_5_0.hlsl). The Tonemap pass leaves the scene sRGB-encoded and untonemapped, for the passes after it.
- **The game's color LUT always runs.** It holds the look the artists gave each place and time, so HDR grades an SDR copy and carries the grade back. It is never skipped.
- **64×64×64 PQ-shaper 3D tonemap LUT.** The RenoDX tone mapper currently bakes PhotopicDRT (D65-normalized CIE CAM16 `M16`, linear-headroom log-normal shoulder, `Yf`-preserving 6-face gamut compression, and Hellwig 2022 CAM16-HK compensation) into a `64×64×64` `R16G16B16A16_UNORM` 3D LUT mapping PQ-encoded linear BT.709 input (`100 nits` reference, `white_clip = 100`, `highlight_rolloff = 1.0`) directly to final display encoding (HDR: PQ-encoded BT.2020 at `Game Brightness`; SDR: gamma 2.2-encoded BT.709), sampled tetrahedrally via `renodx::lut::SampleTetrahedral`.
- **A port keeps the game's curve for Vanilla only.** `ApplyTppTonemap` does that by itself; the filmic deferred composition skips `ApplyUnchartedFilmicTonemap` with the RenoDX tone mapper.

## Files

| File | Contents |
|---|---|
| `photopic_drt.hlsli` | Standalone PhotopicDRT display rendering transform (from `origin/gta6`), with `ApplyBT709ToBT2020` for LUT baking |
| `tonemap_lut.cs_5_0.hlsl` | D3D11 SM 5.0 compute shader baking the final tone mapper (currently PhotopicDRT) once-per-threadgroup (`groupshared PreparedConfig`) into a `64×64×64` display-encoded `R16G16B16A16_UNORM` 3D LUT using `b13` (`ShaderInjectData`) |
| `lut.hpp` | D3D11 LUT ownership, lazy parameter-keyed rebuild dispatch (`OnPresent` + `GammaControl` fallback), and `t4` SRV binding |
| `tonemap.hlsli` | The game's two curves, the color LUT and its upgrade to HDR |
| `uncharted2extended.hlsli` | The filmic curve continued in a straight line past its inflection point. No pass uses it now, since the filmic composition skips its curve |
| `Tonemap_0xE04D1471.ps_5_0.hlsl` | The game's tonemap pass: bloom and the color LUT |
| `Tonemap_1DLUT_0xC0C26E46.ps_5_0.hlsl` | Its other variant, which grades with a matrix and a curve per channel. Its output stays SDR |

The encoding for the display is in `presentation/output/swap_chain_encoding.hlsli`, and the output mode and brightness values are in `presentation/output/output.hpp`.

## How it works

1. **Scene passes.** Each port leaves out the game's curve and writes the scene sRGB-encoded into a float target.
2. **The Tonemap pass** adds [bloom](../postprocess/bloom/README.md) and the color LUT (`Sample2DLUTWithScaling`). The LUT is 16 texels a side and takes SDR, so its input is a copy whose smallest and largest channels are compressed below 1, with the middle one keeping its place between them. The upgrade then adds back what the compression took from those two channels, times the grade's gain on each, measured from the LUT's black. The LUT is read tetrahedrally, which blends grays from its gray entries only.
3. **The last pass** (`GammaControl`) decodes the image, which now also holds what the game draws after post-processing, such as target markers, applies exposure, PQ-encodes (`100 nits` ref), and tetrahedrally samples the `64×64×64` display-encoded tonemap LUT (`t4`) via `renodx::lut::SampleTetrahedral`. In HDR the LUT outputs BT.2020 PQ at `Game Brightness`; in SDR it outputs BT.709 gamma 2.2. When Film Grain is off (default), the sampled value goes straight into `DitherForSwapChain10Bit` with no decode/encode round-trip; when Film Grain is on, it decodes once, applies grain in linear BT.709, and re-encodes directly. The LUT rebuilds lazily via `tonemap_lut.cs_5_0.hlsl` (reading `b13` directly, with `PrepareConfig` hoisted into `groupshared`) from `OnPresent` on the selected swapchain's immediate context outside render passes (with `OnGammaControlDraw` sharing `EnsureUpdated` as a Frame-1 / mid-frame fallback) only when display, gamma-correction, gamut-target, or grading parameters change (adjusting Exposure never invalidates the LUT), and releases when switching to Vanilla. When **SDR EOTF Emulation** (`2.2`) is on, `tonemap_lut.cs_5_0.hlsl` keeps `anchor_in = anchor_out = 0.18` and shapes `shadows` (`0.94×`) and `flare` (`0.50 + flare`) to match `pow(srgb_encode(x), 2.2)` smoothly (slightly gentler in deep shadows) without a piecewise toe kink; Vanilla keeps `EncodeForSwapChain`'s `gamma::EncodeSafe` / `GammaSafe` pair.
4. **Film grain and 10-bit dithering.** Film grain is added in linear light, the scene is scaled to Game Brightness, and the image is encoded as gamma 2.2 for SDR or BT.2020 PQ for HDR. `GammaControl` then applies 10-bit TPDF output dithering in encoded code-value space by subtracting the two uncorrelated uniform channels of the shared `128x128x32` IS-FAST blue-noise array (`assets/noise/`) with decorrelated RGB offsets, `CUSTOM_SHADOW_NOISE_FRAME` animation, and a `2x` endpoint guard that preserves exact `0.0` blacks and `1.0` peak whites (`Output Dithering` scales the step from `0` off to `100` for one 10-bit step). At Present, `ui_compose` passes non-UI pixels through bit-for-bit untouched and applies variance-matched uncorrelated dithering (`sqrt(1 - share^2)`, layer offset `16`) only where UI blends over the scene at UI Brightness ([frame generation guide](../presentation/README.md#how-it-works)).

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

- **Color Grading controls** under RenoDX are `Exposure`, `Highlights`, `Shadows`, `Contrast`, `Saturation`, `Blowout`, and `Flare`, alongside `Scene Grading` and `Scene Grading Scaling`. The earlier per-channel grading controls (`Highlight Contrast`, `Shadow Contrast`, `Highlight Saturation`, and `Dechroma`) were removed because PhotopicDRT models them directly with its log-normal curve, `blowout`, and gamut compression.
- **A baked 64×64×64 display-encoded LUT (`R16G16B16A16_UNORM`)** replaces per-pixel evaluation of PhotopicDRT and removes the post-LUT decode/matrix/re-encode round-trip in `GammaControl`, staying under 1 LSB (10-bit display PQ) across the neutral ramp (`0.73 LSB` max), smooth sky gradients (`0.36 LSB`), and `99%` of the 3D color cube (`0.33 LSB`). Because exposure happens before LUT lookup, exposure edits stay instant and keep full `[0, 100]` headroom.
- **SDR EOTF Emulation via PhotopicDRT parameters** keeps the scene smooth across the sRGB toe without hard per-channel `GammaSafe` hue shifts, while Vanilla keeps `saturate(GammaSafe(untonemapped))`.
- **The LUT's input is compressed by its smallest and largest channels.** With the largest alone, saturated colors lost their place between the channels.
- **The tone map is in the last pass, not in the Tonemap pass**, because frame generation needs the image without the UI and the game still draws after post-processing.
