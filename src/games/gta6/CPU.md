# CPU notes

Where the game computes the tone-map and output values, for picking the
work back up. [SETTINGS.md](SETTINGS.md) has the results; this file has the
addresses. Names here are descriptive: the exe has no symbols.

## Build and method

- Exe: `game_scarlett_master.exe` (Xbox Series build in the PC install),
  x64, image base 0x140000000. `.text` 0x140001000, `.rdata` 0x145f41000,
  `.data` 0x1467e2000, `.pdata` at file offset 0x6e03a00. Addresses are for
  this build; check them again after a game update.
- Decompiling: Ghidra headless, imported with `-noanalysis`, plus a script
  that creates a function at an address and decompiles it. Without analysis
  Ghidra drops register arguments, so check calls against a disassembly.
- Disassembly: capstone over `.text`, with function bounds from `.pdata`
  (some functions have chained unwind entries, so the bounds can be short).
  RIP-relative cross-references find every reader and writer of a global.
- Searching for a struct offset as a 32-bit value gives false positives
  (byte tests such as `test byte ptr [r + 0x11d], 1`). Confirm each hit in
  the disassembly. Fields copied as blocks have no offset to search for.
- Archives: `common.rpf` holds the timecycle (`timecycle_keyframe_data`,
  `timecycle_modifier_data`, XML) and the visual settings table
  (`bcad8d976daf9071.bin`). `shaders.rpf` holds the shaders
  (`31928ef38b7f4426.sgd`, `42609f942ec6700e.sgd`) as Xbox machine code
  under names of the form `Name_<8 hex digits>_Wrapped`;
  [NAMES.md](NAMES.md) has how they map to the PC hashes.
- The tables in SETTINGS.md come from a Python model of the functions
  below (not kept in the repo).

## Tone-map parameters

`FillToneMapParams` 0x140c38520 `(out, settings, D)` fills the buffer the
LUT builders read. `out` offsets are the shaders' byte offsets.

| Offset | Value |
|---|---|
| 0x00-0x6F | c9 spline: `coefsLow` 0, `coefsHigh` 0x28, `minPoint` 0x50, `midPoint` 0x58, `maxPoint` 0x60, `slopeLow` 0x68, `slopeHigh` 0x6C |
| 0x70 | SSTS `TsParams` (HDR only) |
| 0xC4, 0xE8 | display blocks, from tables 0x147b95a40 and 0x147b959a0 at `index * 0x24` |
| 0x10C, 0x110 | display black = `minPoint.y`, white = `maxPoint.y` |
| 0x114 | output scale: `1 / midPoint.y`; HDR: `1 / D[0x3C]`, or `1 / (2^D[8] * midPoint.y)` if `D[0x30]` (the c9 preset's `midPoint.y`, read before the SSTS replaces it) |
| 0x118 | use SSTS = `D[0x24]` |
| 0x11C, 0x120 | `settings[5]`, `settings[4]` (luminance blend, surround gamma) |
| 0x124 | encoding gamma = `settings[6]` |
| 0x128 | moncurve offset, constant 0.055 |
| 0x12C | encoding mode = `settings[9]` |
| 0x130 | D60 → D65 = byte `settings + 0x30` |
| 0x134 | ODT saturation = `settings[0xD]` |
| 0x138 | dim surround = byte `settings + 0x38`, forced 0 in mode 2 |
| 0x13C | luminance-only mode = byte `settings + 0x39` |
| 0x140 | red modifier and glow, from `settings + 0x28`, swapped |

- Mode = `settings[8]`. Modes 0-2 copy a 0x70-byte c9 preset from
  0x147b95b50 + `mode * 0x70`. Mode 2 then builds the SSTS with
  `InitTsParams` 0x1456a6f80 (min `D[0x34]`, max `D[4]`, mid-gray target
  `D[0x40]`).
  Mode 3 is a custom c9 (stops `settings[0..1]`, max nits `settings[2]`,
  scale `settings[3]`) solved by 0x1428fb7a0; nothing selects it.
- `CopySettingsPreset` 0x140c384e0 `(settings, index)` copies a 0x3C-byte
  preset from 0x1462fecc0 + `index * 0x3C` (index clamped to 0-2). Fields:
  min stop, max stop, max nits, scale, surround gamma, luminance blend,
  gamma, primaries index, mode, encoding, red modifier, glow, then bytes
  D60 → D65, ODT saturation, dim surround.
  - 0x1462fecc0: -6.5, 6.5, 48, 1, 0.9811, 1, 2.4, primaries 0, mode 0,
    encoding 0 (BT.1886)
  - 0x1462fecfc: the same with primaries 1, mode 1, encoding 1 (moncurve)
  - 0x1462fed38: -12, 10, 1000, 1, 0.9811, 1, 1, primaries 0, mode 2,
    encoding 4 (linear)
  - All three end with D60 → D65 on, ODT saturation 0.93 and dim surround
    on (mode 2 then forces it off). So HDR's parameters keep SDR's display
    primaries, D60 → D65 and surround power.
- The entry point 0x140c384a0 `(out, index, D)` calls both.
- Static initializer 0x1428d83c0 fills the c9 presets at 0x147b95b50:
  presets 0 and 1 are the ACES 1.0 48-nit ODT (coefficients at .rdata
  0x1462fed74, 0x1462fed9c; min (c5(0.18 · 2^-6.5), 0.02), mid (c5(0.18),
  4.8), max (c5(0.18 · 2^6.5), 48), slopes 0, 0.04). Preset 2 is a 1000-nit
  table (0x1462fedc4, 0x1462fedec; black 0.005, mid 10, max 1000) that HDR
  replaces with the SSTS. The RRT c5 table is at 0x1462fee30.
- Math helpers: 0x145ebdc60 `0.18 * exp2(x)`, 0x145ebdc80
  `segmented_spline_c5_fwd`, 0x145f40830 `exp2`, 0x145f408a0 `log10`,
  0x145f408c0 `log2`.

## Per-frame caller

`UpdateToneMap` 0x1417bd7f0, call at 0x1417bd9c6. `rdi` is the render
settings, 0x149188cd0 + `index * 0x11e50`.

- Preset index = `D[0x14] != 0 ? 2 : 0` (HDR on). `D[0x14]` is
  `IsHdrOutput()` ([Frame tail](#frame-tail)), stored each frame at
  0x14162ff67.
- `D` sits at `out + 0x178`, so it is uploaded with the parameters (the
  shaders don't read it). It is copied from `rdi + 0x11bb8` (0x00-0x1F),
  `+0x11bd8` (0x20), `+0x11be8` (0x30-0x4F) and `+0x11b10` (0x50); `D[0x20]`
  comes from 0x141fb4a40.
- After the call, in both modes: `out + 0x124` = `1 / [rdi + 0x44]` (the
  SDR brightness gamma, also in HDR; store at 0x1417bd9f7; the calibration
  page's parameters skip it),
  `+0x140` from `rdi + 0x11d54`, `+0x14C` from `rdi + 0x11c08` and
  `+0x11c14` (chroma boost, ranges), `+0x134` from `rdi + 0x11d50`,
  `+0x13C` from byte `rdi + 0x11d5c`, `+0x11C` from `rdi + 0x11d60`,
  `+0x168` (chroma reference nits) = HDR ? mid-gray target : 4.8.
- 0x14162ddb0 fills those render-settings fields each frame from the
  timecycle frame-current float array at 0x14ab49af8–0x14ab49b3c (indices
  `0x36e`–`0x37f` in the 24-byte-per-entry `.rdata` descriptor table starting
  at 0x1465c8c74), with no mode index:
  - `0x376`–`0x377` (0x14ab49b18, 0x14ab49b1c): `postfx_aces_luminance_only_enabled` /
    `postfx_aces_luminance_only_saturation` (default `0`).
  - `0x378` (0x14ab49b20): `postfx_aces_saturation_compensation` (ODT
    saturation, default `0.93`).
  - `0x379`–`0x37b` (0x14ab49b24–0x14ab49b2c): `postfx_vibrancy_amount`
    (ICtCp chroma boost, default `0`), `postfx_vibrancy_saturation_low`
    (`0.02`) and `postfx_vibrancy_saturation_high` (`0.2`).
  - `0x37c`–`0x37f` (0x14ab49b30–0x14ab49b3c): chroma-boost shadow range
    (`0xd25b56a6`: `-4`, `0xe6322687`: `-2`) and highlight range
    (`0x8f920f61`: `0.15`, `0x028fded7`: `2`).
  - `postfx_apply_aces_rec709` (index `0x286`, `0x14ab49758`, default `0`) is
    read at `0x14162f0cd` and writes `render_settings + 0x22c` (`> 0`),
    which `0x1406fdbf0` → `0x1406fdc30` copies to composite buffer
    `+0x514` (`params.Float4(1296).y`, the LUT-vs-legacy branch flag).
    `MODULE_postfx_tonemapping_Base` sets both `postfx_apply_aces_rec709 = 1`
    and `postfx_aces_use_gamut_compress = 1` at every time of day.
  - `postfx_apply_aces_candidate` (index `0x287`, `0x14ab4975c`, default
    `0`) has 0 readers in `.text` (dead).
  - `postfx_tonemap_use_curve` (index `0x36b`, `0x14ab49aec`, default `0`)
    is read at `0x140e822f4` in `0x140e82170` and writes
    `render_settings + 0xd9` (`> 0`), which `0x1406fdc30` copies to
    composite buffer `+0x500` (`params.Float4(1280).x`, enabling the LUT
    path's per-channel 1D curves).

## Settings menu

`ApplyDisplaySettings` 0x1425f3140 compares the old and new menu settings
and, on a change:

- `+0x490` SDR brightness: `gamma = 1.6 + 0.05333334 * value`, stored at
  0x14693a05c (also written at 0x141e77a74). `[rdi + 0x44]` =
  `1 / gamma` at 0x14162f078, in both modes.
- `+0x484` peak: `SetPeak` 0x142912890.
- `+0x488` black level: `SetBlackLevel` 0x142912be0.
- `+0x474` paper white: `SetPaperWhite` 0x142912c40 `(slider, (float)peak)`.

## HDR globals

| Address | Meaning | Start value | Written by |
|---|---|---|---|
| 0x149162c40, c44 | shoulder start, strength | 0.9, 0.5 | initializer only |
| 0x149162c48 | UI transition start | 0.6 | initializer only |
| 0x149162c4c | output buffer +0x28 | 1 | 0x145786240 (visual settings) |
| 0x149162c50 | output buffer +0x1C | 0.95 | initializer only |
| 0x149162c54 | `HDR.UseCustomWhitePointParams` | 1 | 0x145786230 (visual settings) |
| 0x149162c57 | `HDR.sRGBTransformEnabled` | | 0x145785c5b (visual settings) |
| 0x149162c5c | paper white, int nits | 300 | `SetPaperWhite`, `SetPeak` |
| 0x149162c60 | paper-white slider | 50 | 0x142912bc0 |
| 0x149162c68 | peak, int nits | 1000 | `SetPeak` |
| 0x149162c6c, c70 | accepted paper white, nits | 70, 1200 | initializer only |
| 0x149162c74 | paper-white ratio | -1 (lazy) | 0x1456a6ea0 |
| 0x149162c78 | tone curve at 0.18 · 2^3.8 | -1 (lazy) | 0x1456a6ea0, 0x145b89440 |
| 0x149162c7c | black level, nits | 0 | 0x142912c00 |
| 0x149162c80, c84 | accepted black level | 0, 0.5 | initializer only |
| 0x149162c88 | black-level slider | 50 | 0x142912bd0 |
| 0x149162c8c | mid-gray target, nits | 35 | `SetPaperWhite`, `SetPeak` |
| 0x149162c90 | mid-gray target offset input | 50 | initializer only |
| 0x149162ca0 | `HDR.PaperWhiteRefBlackPoint` (write-only, 0 readers) | | 0x145785c95 (visual settings) |
| 0x149162ca5 | custom white point (output scale switch) | 0 | initializer only |
| 0x149162cb8 | 1 / SDR brightness gamma, set every frame | 0.4545 (1 / 2.2) | 0x14011f8e0, from the frame end and 0x1417bfb69 |
| 0x149162cc0 | output scale divisor | 1 | initializer only |
| 0x149162cc4 | display mapping enabled | 1 | 0x1457861a6 (visual settings) |

- Initializer: 0x145ebe700.
- Black-level table: 21 floats at 0x146300710, read by 0x142912b90
  (`table[min(slider / 5, 20)]`).
- `PaperWhiteFromSliders` 0x1429128f0 `(&paper_white, &mid, 0x149162c90,
  slider, peak)`: the mid-gray target, then the reference from 0x142912b70, then
  paper white. Constants at 0x146163fb0-0x146163fc8 (log2 of 50, 35, 20,
  15 and 60, and the stop offsets).
- `EvalReference` 0x1456a6f30 `(min, max, mid)`: `InitTsParams`, then
  0x1456a7540 evaluates the SSTS at `log10(x) = 0.3991865` (0.18 · 2^3.8).
- `Ratio` 0x1456a6f10: `(a - b) / max(c - b, 1e-6)`.
- Getters: 0x140120130 mid-gray target, 0x1401201a0 output scale divisor,
  0x1401201b0 ratio (computes it if negative).
- Visual settings at startup: 0x145785bf0 reads entries by name hash with
  0x14501aca0 `(hash, default)`. `HDR.OverridePaperWhiteBrightness`,
  `HDR.MinPaperWhiteBrightness`, `HDR.MaxPaperWhiteBrightness`, and
  `HDR.DefaultPaperWhiteBrightness` have 0 hash hits in `.text` (dead).
  `HDR10ToSDR.tm.*` (14 keys) and `HDRDisplayMapping.*` (7 keys;
  `enabled` → `0x149162cc4`) are loaded at `0x145785fb3..0x145786189`
  into the `postfx_lut` manager singleton at `0x149aae570`. `0x149162c56`
  (read by `FillHdrOutputBuffers` for `hdr[0x14]`) has 0 writers in
  `.text` (always `0`).

## SSTS

`InitTsParams` 0x1456a6f80 and its helpers are ACES 1.1 `init_TsParams`,
with constants at 0x146163670: 2.473931 (`-log2(0.18)`), 0.3991865,
1.197559, mid (0.18, 4.8, 1.55), `lookup_ACESmax` 0.4312652, -0.7250609,
8.5 (to 15 stops), `lookup_ACESmin` 0.4345880, 1.738352, 8.5.

- 0x1456a7040 raises min to at least 1e-5 nits (`vmaxss` at 0x1456a707d)
  before the min stop and the min point use it, so black level 0 doesn't
  reach `log10(0)`.
- The curve's mid point stays at the constants above (0x146163680); the
  `mid` argument is only an exposure target. If it isn't 4.8 (constant
  0x14615da20), the function builds temporary params with the same min and
  max (0x1456a7040), inverts them at the target (0x1456a76e0), and shifts
  the x points by that exposure (0x1456a7150).

## Render settings fields

Written each frame at 0x14162ff6d (tone-map `D`) and 0x14162f86e (a second
copy):

| Field | Value |
|---|---|
| 0x11bb8, 0x11bd0 | paper white, nits |
| 0x11bbc | peak |
| 0x11bc4 | 0.9, 0.5 |
| 0x11bd4 | 0.6 |
| 0x11bdc | 1 (use SSTS) |
| 0x11be8 | custom white point switch |
| 0x11bec | black level |
| 0x11bf4 | output scale divisor |
| 0x11bf8 | mid-gray target |
| 0x11bfc | ratio |
| 0x11d24, 0x11d34 | paper white |
| 0x11d2c | 0.6 |
| 0x11d38 | `xmm7 / [rsi + 0x44]` |
| 0x11d3c | output scale divisor |
| 0x11d40 | ratio |
| 0x11d44 | black level |

Render-settings defaults are written at 0x1428db9xx.

## Post-pass order

0x1417bd7f0 runs the post chain in this order. Effects were named from the
technique lookups each callee reaches; *inferred* marks names not proven.
Offsets are into the render-settings slot.

1. Setup: UpdateToneMap (preset `HDR ? 2 : 0`), the NMB flag, the first
   parameter fills.
2. Before AA: TAA utilities, the heat-haze mask, scattering transmittance,
   trail shapes, the entity-mask clears and fog (entity masks on), the screen
   trail.
3. AA: TemporalAA, or the TAA2 path when 0x145400180 says so (*inferred*:
   the upscaler path).
4. Hair resolve; the bloom downsamples (and corona compute); MotionBlur, only
   with the NMB flag; the exposure pass (below); lens flares; the bloom
   upsample; turbulent displacement noise; the bilateral grid for local
   exposure.
5. The composite's parameter fills (grain, scotopic shift, both vignettes,
   overlay, the lens-distortion vector at `+0x3c0`), then the composite
   (below) and the draw lists onto its target.
6. After the composite, each step swapping the target with a temporary:
   pass 18 (`CS_DepthUpscale`); entity highlights; the post-fx mask; a TAA
   sharpen (*inferred*); pass 0x1b (`PS_LensDistortion`) when the vector at
   `+0x3c0` is nonzero; turbulent displacement; mosaic; blurred edges; the
   telescopic sight; timed fades.
7. The late composite: a second vignette fill (`+0x19e0`), a second grain
   fill (`+0x1ba0`), then pass 0x1d (`PS_LateComposite`), when the vignette
   strength at `+0x1a10` is above 0 or the byte `+0x1bac` is set, among other
   flags.
8. The radar, then the copy (below): pass 0x1a (`PS_CopyPoint`) when the
   render size differs from the output size on the upscale path, else pass
   0x19 or 0x20.

Only the final copy checks `IsHdrOutput` directly. Elsewhere the modes
differ through the parameter fills, the target format (the composite's
target is `r11g11b10_float` in HDR and `r10g10b10a2_unorm` in SDR; the late
composite and the lens distortion pick their pipeline by it) and the
telescopic sight, which has its own HDR pipelines. Exposure, bloom, lens
flares, motion blur, TAA and the bilateral grid have no mode checks. Depth of
field and the early composite (passes 12-17) aren't drawn here.

## Composite draw

- The post-pass function 0x1417bd7f0 picks the composite's pass at
  0x1417c007e as `table[flags]` (table 0x1462ff040) and draws it at
  0x1417c08e7. Flags:
  - bit 0, NMB: 0x14088dc60.
  - bit 1, noise: the grain strength is above 0, or 0x140c3ab10 is true.
  - bit 3, masked LUTs: 0x140633770 is true and byte `+0x753` of its object
    is set; two mask targets are bound.
  - The table is 0-7, then 8, 9, 8, 9, 10, 11, 10, 11: the masked-LUT
    passes ignore the noise bit because they always add grain. Bit 2 (the
    `dm` passes) is never set here.
- 0x1425f32e0, called at 0x1417bf438, draws the exposure pass: 0x18
  (`pp_exposure_set_previous`) when the byte 0x14ab6cbd8 is set, else 0x17
  (`pp_exposure_reset`) when bit 0 of render settings `+0x244` is set, else
  0x16 (`pp_exposure`, PS_CalculateExposure). 0x1406fdc30 first binds the
  post textures and fills the shared parameters (the tone-map LUT
  0x14765a670 by name hash 0xe34dd70e).
  - A timed event callback (0x144c7a790) sets 0x14ab6cbd8.
  - 0x142361930 saves it, and 0x142361f20 restores it and clears bit 0 of
    `+0x244`.
  - While it's set, the post-pass function also skips 0x141467660.
- The passes belong to the `postfx` effect (joaat 0x6e413d11), loaded once
  from `platform:/shaders/v2` (0x1415060c0).
  - 0x141b92120 builds one pipeline per pass and target format into the
    table at 0x147b97850 (16 bytes each), which 0x1428fd4a0 reads.
  - 0x141506cf0 maps a technique and pass to a pass record: the technique's
    first pass (bits 15-23 of its word) plus the pass. `postfx` has one
    technique, so pass numbers follow the archive's order (NAMES.md).
  - Other callers of 0x1428fd4a0: 0x19 (`pp_copy`) and 0x20
    (`pp_copy_dithering`) at the end of the post-pass function, 0x1a
    (`pp_copy_point`) at 0x1417c1d85, 0x19 twice in 0x140119xxx, and 0x1f
    (`pp_ScriptImageCapture`) at 0x1425f29aa.
  - 0x1425f3da0 dispatches pass 18 (`pp_depth_upscale`, compute) directly.
- Unreachable `postfx` passes (0 callers request them from 0x1428fd4a0):
  4-7 (`DM`), 12-17 (`EarlyComposite*`), 19 (`PS_SimpleTonemap`, PQ encode
  with BT.709 -> BT.2020), 20 (`PS_HDRPassThroughRGB`), 21
  (`PS_JustExposure`), and 28 (`PS_NoExposure`).
- Other post-composite and overlay paths:
  - `PS_ScriptImageCapture` (`postfx` pass 0x1f, 0xB5E13126): drawn at
    0x1425f2900 right after `FillHdrOutputBuffers` (0x14011f850). Reads
    `hdr[0x2c..0x3b]` for a piecewise sRGB/gamma curve, with no brightness
    mapping or AP1 matrix.
  - `PS_UIColorLUT` (`postfx` pass 0x1e, `0x22273B75`): drawn by
    0x1425f4ef0 when render settings `+0x88b0` or `+0x88b4 > 0`; samples a
    33³ LUT on `0x147665ca8` (`r8g8b8a8_unorm`, created at `0x141edc2cc`)
    before `PS_BlitUISDRToBackbuffer`.
  - 0x140118cb0 (frontend/UI post path) also calls `PS_LateComposite` and
    `PS_Copy`.
  - `AnimImgFilter` (`PS_AIFComposite*`, drawn by 0x14290d940 via
    0x14290d780 / 0x14290d850 ← 0x14290d100): calls the same film-grain
    (0x140c3ab50) and vignette (0x14067e270) parameter fills as the main
    composite, plus an optional 16³ LUT. Only two callers invoke
    0x14290d100: screenshot capture `0x1428c0520` (at `0x1428c0613`, when
    `0x14290c670(0x1478cf3b0)` is true, replacing
    `PS_BlitHDRGameScreenshotToSRGB` / `CS_BLIT` and jumping to
    `0x1428c09b6`) and `0x1425efcf0` (called by `0x141304de0`, which also
    calls `PS_ToneMap` `0x1425f1140`).
  - `TelescopicSight` (0x1429009a0): RDNA2 ISA has 0 log/exp ops, so its
    HDR/SDR pipeline split is strictly target format (`r11g11b10_float` vs
    `r10g10b10a2_unorm`).
- 0x1429037e0 also calls the parameter fill (through 0x1406fdbf0), but it
  dispatches compute work (14×14 and 8×8 tiles), not the composite.
- The composite's parameter buffer (0x570 bytes, cleared first) sits at
  `rsp + 0x830` in 0x1417bd7f0. Blocks that the mod's SDR effects care about,
  at their buffer offsets:
  - 0x60, film grain, 0x140c3ab50: in HDR the `x / (white + x)` compression
    is on with white = peak nits (0x149162c68), and the strength is scaled by
    0.5 (soft light, overlay) or 0.05 (additive). In SDR compression is off,
    white is 1 and the strength is unscaled.
  - 0x210, vignette, 0x14067e110 from render settings +0x19a0: white
    (0x248) is 0 unless the byte 0x147659a82 is 1 in HDR; then it is 0.1 ×
    0x141d992d0, the tone curve at 0.18 · 2^3.8 (0x145b89440) over the output
    scale divisor, cached at its first call.
  - 0x180, dither amplitudes, 0x140ac5280: from the target's bit depths, per
    mode.
  - 0x450 scotopic shift (0x1425f2a30) and 0x480 overlay (0x141fb4190): the
    same in both modes.
- Other mode-related calls in 0x1417bd7f0 after the composite:
  - `0x14172dd60` (thunk to `0x14172dd70`, `rcx += 0x1270`) dispatches
    `postfx_footage` (`0x1412b8cf0`, wired at `0x14574d210`) draw lists
    from the render settings (`+0xbef0` to `+0xf060`, `0x710` apart, count
    `0x700` after each) with a per-view `0x1C0`-byte buffer filled by
    `0x141f8e280`: `+0x50` tint, `+0x60` UV scale/bias, `+0x80..+0xB0`
    YUV matrix, `+0xC0` Ct/Cp scale/bias, `+0xD0` I scale, `+0xE0` plane
    UV scales, `+0x130.zw` inverse screen size, `+0x140` array slice /
    opacity / fg scale / fg bias, `+0x150.x` ramp V, `+0x180.yzw` channel
    mode / invert / Hable flag, `+0x190.xyz` HDR flag and descriptor-heap
    sampler indices, `+0x1A8` white (`(r8b ? 1.0f : 0x141d992d0) * item[+0xb4]`),
    `+0x1AC` HDR black-toe flag, `+0x1B0` gamma-2.2 encode flag (for
    `TexSingleRGBA` when `!IsHdrOutput() && movie_ptr == nullptr`). In
    `0x1417bd7f0`, `+0xbef0` and `+0xf060` pass `r8b = 0` (main
    post-composite frame with entity mask, `white = 0x141d992d0 *
    item[+0xb4]`), `+0xdb30` passes `r8b = 1` (main post-composite frame
    without entity mask, `white = 1.0 * item[+0xb4]`), and `+0xc600` and
    `+0xe240` pass `r8b = 1` (auxiliary mask/displacement target
    `0x14765a540`, `white = 1.0 * item[+0xb4]`). `0x14020ab20` (called from
    `0x14162ddb0` at `0x1416301b2`) splits queued footage items into 11
    bitmask buckets (`0x4db0` bytes at `+0xbef0..+0x10ca0`, `0x710` apart).
    `0x14172dd60` / `0x14172dd70` are also called from frontend
    `0x140118cb0`, `0x1425d6f30`, and
    `0x14290d6b0`/`0x14290e330`/`0x14290e4c0`; `0x1411a2940` runs the same
    `0x141f8e280` fill. `common.rpf` (`97c8167408e5f425.xml`) registers 83
    `$(common)/movies/FFX/*.bk2` clips feeding these passes (police
    lights/helicopter, directional combat/taser/near-miss/witness overlays
    and displacement, borescope/screen noise, meditation aura, arcade
    overlays, light-leak transitions, and screen wipes).
  - 0x1429009a0 picks one of two pipelines per pass by the mode: targets
    `r11g11b10_float` (0x149588a38) in HDR, `r10g10b10a2_unorm`
    (0x149588a08) in SDR. The values are the same.
  - 0x1425f31e0, before the dither fill, doesn't check the mode.
- 0x1439f9170 returns 0x141d992d0 in HDR and 1 in SDR. Eight functions put
  it in their draw buffers, among them the radar's (0x143376070 and
  0x1439fa4a0, with buffer ids from the `radar` effect's setup at
  0x1415ddb40 and 0x1415e1aa0); the others are 0x143377fc0, 0x1433793c0,
  0x14337b160, 0x1439edd60, 0x1439f8ac0 and 0x1439febd0.

## Output pass buffers

`FillHdrOutputBuffers` 0x14011fdf0 uploads two buffers for
`PS_BlitHDRACES` and `PS_BlitUISDRToBackbuffer`.

The HDR buffer (0xA0 bytes, built at `rsp + 0x30`):

| Offset | Value |
|---|---|
| 0x00 | paper white (float) |
| 0x04 | peak |
| 0x08 | flag (1, or 0x149162c57 in one mode) |
| 0x0C | HDR on |
| 0x10, 0x14 | bytes 0x149162c54, 0x149162c56 |
| 0x18 | flag ? peak / paper white : 1 |
| 0x1C | 0.95 |
| 0x20 | `k = 1 / (10000 / paper_white - 0.95)`, times 0.05 if flagged |
| 0x24 | `0.95 - k * 0.95` |
| 0x28 | 1 |
| 0x2C-0x3B | 0x1401202a0 from 0x149162cb8 (a curve fit; the UI blit decodes with a fixed 2.2 instead) |
| 0x3C | 10000 |
| 0x40 | display mapping enabled |
| 0x44 | 1 |
| 0x50 | UI high luminance scale = paper white |
| 0x54 | shoulder peak = peak |
| 0x58 | 3.8 |
| 0x5C, 0x60 | shoulder start 0.9, strength 0.5 |
| 0x64 | HDR on |
| 0x68 | UI low luminance scale = paper white |
| 0x6C | UI transition start 0.6 |
| 0x70, 0x74 | 50.87 (the QuasiLog LUT's top input, +8.14 stops), 1 |
| 0x78 | brightness pivot = black level |
| 0x7C | 0 |
| 0x80 | custom white point switch |
| 0x84 | 4.39e-5 |
| 0x8C | input scale = output scale divisor (1) |
| 0x90 | mid-gray target |
| 0x94 | output scale = ratio |

The display buffer (0x68 bytes, `rsp + 0xE0`, from 0x1401201e0): two
display blocks (0x140120260, 0x140120280 with index 3), then the encoding
block at 0x50: gamma 1, mode 3 (PQ), D60 → D65 1.

## Texture creation

- `CreateLut` 0x141d715a0 `(texture, is_3d, format_code, size, shaper, ...)`
  makes a LUT of `size` (`size³` when 3D). 0x145ebe290 maps the format code
  through the packed constant 0x2936020a0b18: 0 `R10G10B10A2_UNORM`, 1
  `R16G16B16A16_UNORM`, 2 `R16G16B16A16_FLOAT`, 3 `R32G32B32A32_FLOAT`, 4
  `R16_FLOAT`, 5 `R32_FLOAT`.
- 0x141e777e0 creates the tone-map LUT at 0x141e77abe: global 0x14765a670
  (its UAV at 0x14765a678), 3D, code 2, size 64. 0x14101c9f0, which runs the
  `postfx_aces` builders, reads the LUT's size from it and then checks
  `IsHdrOutput`, so HDR and SDR share this LUT.
- The `postfx_lut` manager singleton (`0x149aae570`, created in
  `0x145c3fff0`, baked in `0x140122190` from both `0x1417bd7f0` and
  `0x144fd1b20`):
  - `+0x9ec8` (33³, code 2 `R16G16B16A16_FLOAT`, both modes): main grading
    LUT (baked by `0x140123110`).
  - `+0x99e8` (32³, code 0 `R10G10B10A2_UNORM`, HDR only): `BakeColorLUT`
    (hash `0x0747677e`, `CS_BakeColorLUT_Custom` `0xB704A582`), baked via
    `0x1401222d0`.
  - `+0x9b88` (64³, code 1 `R16G16B16A16_UNORM`, HDR only):
    `BakeHDRColorLUT` (hash `0x87ac14bf`, `CS_BakeHDRColorLUT_Custom`
    `0x34B8CBD0`), baked via `0x1401222d0`.
  - `+0x9d28` (32³, code 0 `R10G10B10A2_UNORM`, HDR only):
    `BakeHDRUIColorLUT` (hash `0x4725e341`, `CS_BakeHDRUIColorLUT_Custom`
    `0xC76F92F5`), baked via `0x1401222d0`.
- Other textures go through 0x14501f4a0 `(desc, dxgi_format, width, height,
  ..., depth, dimension)`, where dimension 3 is a 3D texture.
  0x145bf4f49 creates a 3D `R16G16_FLOAT` texture sized from a record, which
  fits the local exposure grid.

## Calibration menu

`BuildCalibrationParams` 0x142912d20 fills `D` from the same globals (with
`D[8]` = 3.8, `D[0x14]` = 1) and calls 0x140c384a0 with mode 2. The SSTS
minimum `D[0x34]` is the constant 4.39e-5 (0x142912d5e), not the black
level: the black-level global 0x149162c7c goes to `D[0x28]`, which
`FillToneMapParams` doesn't read. So the page's tone map ignores the black
level; only the output pass's pivot uses it. It then sets the chroma
fields (`+0x14C`: 0, 0.02, 0.2, -4, -2, 0.15; `+0x164` = 2; `+0x16C` =
0.25) and uploads the 0x178 bytes. Unlike `UpdateToneMap` it doesn't store the SDR brightness gamma at `+0x124`,
so the page's encoding gamma stays the HDR preset's 1.

0x142346000 dispatches the calibration pages. For Black Level (0x7730C892)
and Peak Brightness, the CPU PQ-encodes the slider value via 0x142912cd0 and
the shaders blit raw patterns with no tone-curve or PQ math (0 log/exp/rcp
ops in RDNA2 ISA). Only Paper White (0xB2ED20D8) runs the tone curve.

## Frame tail

`IsHdrOutput` 0x140120140 (thunk 0x144fd22c0): bit 2 of a byte in the
current display output's mode entry (`output + 0x268 + mode * 0x140`).
Every SDR/HDR branch below uses it.

- Post passes, end of 0x1417bd7f0 (0x1417c26d7, 0x1417c27a7): the copy
  into the next target goes through 0x141b9ed90 with a blit pass from
  0x1428fd4a0. HDR picks pass 0x19 (0x6AAA06F4). SDR picks 0x20
  (PS_CopyDithering 0xC3272533) when the destination's DXGI format is 28
  (`R8G8B8A8_UNORM`), else 0x19.
- Frame end 0x144fd1b20: sets `1 / gamma` (0x14011f8e0), then
  `FillHdrOutputBuffers` (thunk 0x14011f850) in both modes. Then:
  - SDR: 0x140124760 draws the UI onto the back buffer.
  - HDR: 0x142257350 binds the UI target (0x14011f990), clears it and draws
    the UI. 0x140125ba0 `(ui_target, game_target)` then binds the game
    target (0x142257300) and draws pass 5 of the HDR blit effect with the
    UI texture: PS_BlitUISDRToBackbuffer. 0x142618030 `(1, game_target)`
    binds the HDR back buffer (0x1451d6fe0) and draws pass 3 with the game
    target: PS_BlitHDRACES. The back buffer is then copied to the swap
    chain.
- HDR blit effect (`im`, registered at 0x145cb5310): 0x140b39840 `(params,
  pass, texture)` binds the textures for a pass of the effect at
  0x1476667b8 (pass table 0x1476667c0) and its parameters. The pass numbers
  above match the bound targets in a snapshot. Two other render-thread paths
  (0x142257860, 0x1408e8ec0) also route through `DrawBlitHDRACES`
  (0x142618030).
  - `ImBlitBind` (0x140b39840) binds the `postfx_lut` manager's `+0x9b88` 64³
    LUT (`CS_BakeHDRColorLUT_Custom`) for passes 3-5, but neither
    `PS_BlitHDRACES` nor `PS_BlitUISDRToBackbuffer` samples a 3D LUT.
  - Pass 4 (`PS_BlitHDRBackbufferToSDR`, PQ decode -> Rec.709): 0 callers
    pass `edx = 4` to 0x140b39840.
  - `PS_ToneMap` (`im` pass 0x1a, called via 0x1425f1140 <- 0x1425efcf0) is
    a single-sample `pow` blit not part of frame presentation.
- HDR video (`rage_bink`): `PS_BinkHDR` (`0xC1514121`) and
  `PS_BinkHDRNoAlpha` (`0x3819ADE2`) are registered at `0x145e50e7c` /
  `0x145e50e92` and drawn via `0x14442ea70`; they decode PQ and ICtCp
  scaled by 125 (`10000 / 80`) times vertex color, with no paper-white,
  peak, tone-map, or AP1 conversion.
- The HDR targets live in globals 0x147455640 (UI), 0x147455650 and
  0x147455648 (game), 0x147455658; the frame end only uses them once
  0x14745563c is 4.
- Screenshots: 0x1428c04d0 → 0x1428c0520 (called at 0x1417c1b25 in
  0x1417bd7f0) runs `FillHdrOutputBuffers` and draws pass 9 of the HDR blit
  effect (`CS_BLIT_HDR_GAMESCREENSHOT_TO_SRGB`,
  `PS_BlitHDRGameScreenshotToSRGB` 0x97225C33) in HDR, or pass 1 (`CS_BLIT`)
  in SDR.

## Open questions

- What consumes `hdr[0x00..0x2B]` and `0x3C..0x4F` in the HDR output
  buffer (`0x2C..0x3B` is read by `PS_ScriptImageCapture` `0xB5E13126` for
  its piecewise sRGB/gamma curve, while the output pass, UI blit, and
  screenshot blit in the mod read none of them).
- Where `0x1439f9170`'s scale reaches radar and non-radar shaders
  (buffer-ID globals: `0x148615fe0` from `0x1415ddb40` `'radar'`,
  `0x149164060` from `0x1415e1aa0` `'radar'`, `0x148617b0e` from
  `0x14577b420`, `0x149160810` from `0x14577d800` [effect `0x235`], and
  `0x149162cc8` from `0x14577d850` [effect `0x6b`]). A gameplay capture
  draws the radar into 994×624 `b8g8r8a8_unorm` targets before the UI,
  with pixel shaders 0xC19E8802, 0x861664D2, 0x3677F433 (the map),
  0x13DBA18E, 0xEAE9E132 and 0xF588D161. None scales its output by a
  buffer value, so the scale can only reach them through colors in their
  buffers or vertex colors, and those targets clamp it to 0..1. The map
  menu adds 0xAF1DEB98 (vertex color into a full-size `b8g8r8a8_unorm`
  mask) and 0xE19989E1 (a 180-tap average of that mask), neither scaled.
  The UI draws that follow (0x657D2E9C first) blend onto the UI target,
  which the UI blit maps like the rest of the UI.
