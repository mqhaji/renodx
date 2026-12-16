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
| 0x114 | output scale: `1 / midPoint.y`; HDR: `1 / D[0x3C]`, or `1 / (2^D[8] * mid.y)` if `D[0x30]` |
| 0x118 | use SSTS = `D[0x24]` |
| 0x11C, 0x120 | `settings[5]`, `settings[4]` (luminance blend, surround gamma) |
| 0x124 | encoding gamma = `settings[6]` |
| 0x128 | moncurve offset, constant 0.055 |
| 0x12C | encoding mode = `settings[9]` |
| 0x130 | D60 → D65 = byte `settings + 0x30` |
| 0x134 | ODT saturation = `settings[0xD]` |
| 0x138 | dim surround = byte `settings + 0x38`, forced 0 in mode 2 |
| 0x13C | luminance mode = byte `settings + 0x39` |
| 0x140 | red modifier and glow, from `settings + 0x28`, swapped |

- Mode = `settings[8]`. Modes 0-2 copy a 0x70-byte c9 preset from
  0x147b95b50 + `mode * 0x70`. Mode 2 then builds the SSTS with
  `InitTsParams` 0x1456a6f80 (min `D[0x34]`, max `D[4]`, mid `D[0x40]`).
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

- Preset index = `D[0x14] != 0 ? 2 : 0` (HDR on).
- `D` sits at `out + 0x178`, so it is uploaded with the parameters (the
  shaders don't read it). It is copied from `rdi + 0x11bb8` (0x00-0x1F),
  `+0x11bd8` (0x20), `+0x11be8` (0x30-0x4F) and `+0x11b10` (0x50); `D[0x20]`
  comes from 0x141fb4a40.
- After the call: `out + 0x124` = `1 / [rdi + 0x44]` (SDR gamma),
  `+0x140` from `rdi + 0x11d54`, `+0x14C` from `rdi + 0x11c08` and
  `+0x11c14` (chroma boost, ranges), `+0x134` from `rdi + 0x11d50`,
  `+0x13C` from byte `rdi + 0x11d5c`, `+0x11C` from `rdi + 0x11d60`,
  `+0x168` (chroma reference nits) = HDR ? mid grey : 4.8.

## Settings menu

`ApplyDisplaySettings` 0x1425f3140 compares the old and new menu settings
and, on a change:

- `+0x490` SDR brightness: `gamma = 1.6 + 0.05333334 * value`, stored at
  0x14693a05c (also written at 0x141e77a74). `[rdi + 0x44]` =
  `1 / gamma` at 0x14162f078.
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
| 0x149162c54 | flag | 1 | 0x145786230 (visual settings) |
| 0x149162c57 | flag | | 0x145785c5e (visual settings) |
| 0x149162c5c | paper white, int nits | 300 | `SetPaperWhite`, `SetPeak` |
| 0x149162c60 | paper-white slider | 50 | 0x142912bc0 |
| 0x149162c68 | peak, int nits | 1000 | `SetPeak` |
| 0x149162c6c, c70 | accepted paper white, nits | 70, 1200 | initializer only |
| 0x149162c74 | paper-white ratio | -1 (lazy) | 0x1456a6ea0 |
| 0x149162c78 | tone curve at 0.18 · 2^3.8 | -1 (lazy) | 0x1456a6ea0, 0x145b89440 |
| 0x149162c7c | black level, nits | 0 | 0x142912c00 |
| 0x149162c80, c84 | accepted black level | 0, 0.5 | initializer only |
| 0x149162c88 | black-level slider | 50 | 0x142912bd0 |
| 0x149162c8c | mid grey, nits | 35 | `SetPaperWhite`, `SetPeak` |
| 0x149162c90 | mid-grey offset input | 50 | initializer only |
| 0x149162ca0 | | | 0x145785c99 (visual settings) |
| 0x149162ca5 | custom white point (output scale switch) | 0 | initializer only |
| 0x149162cb8 | 1 / 2.2 | 0.4545 | 0x14011f8e0 |
| 0x149162cc0 | output scale divisor | 1 | initializer only |
| 0x149162cc4 | display mapping enabled | 1 | 0x1457861a6 (visual settings) |

- Initializer: 0x145ebe700.
- Black-level table: 21 floats at 0x146300710, read by 0x142912b90
  (`table[min(slider / 5, 20)]`).
- `PaperWhiteFromSliders` 0x1429128f0 `(&paper_white, &mid, 0x149162c90,
  slider, peak)`: mid grey, then the reference from 0x142912b70, then
  paper white. Constants at 0x146163fb0-0x146163fc8 (log2 of 50, 35, 20,
  15 and 60, and the stop offsets).
- `EvalReference` 0x1456a6f30 `(min, max, mid)`: `InitTsParams`, then
  0x1456a7540 evaluates the SSTS at `log10(x) = 0.3991865` (0.18 · 2^3.8).
- `Ratio` 0x1456a6f10: `(a - b) / max(c - b, 1e-6)`.
- Getters: 0x140120130 mid grey, 0x1401201a0 output scale divisor,
  0x1401201b0 ratio (computes it if negative).
- Visual settings at startup: 0x145785bf0 reads entries by name hash with
  0x14501aca0 `(hash, default)`.

## SSTS

`InitTsParams` 0x1456a6f80 and its helpers are ACES 1.1 `init_TsParams`,
with constants at 0x146163670: 2.473931 (`-log2(0.18)`), 0.3991865,
1.197559, mid (0.18, 4.8, 1.55), `lookup_ACESmax` 0.4312652, -0.7250609,
8.5 (to 15 stops), `lookup_ACESmin` 0.4345880, 1.738352, 8.5.

- If mid ≠ 4.8 (constant 0x14615da20): builds temporary params with the
  same min and max (0x1456a7040), inverts them at mid (0x1456a76e0), and
  shifts the x points by that exposure (0x1456a7150).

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
| 0x11bf8 | mid grey |
| 0x11bfc | ratio |
| 0x11d24, 0x11d34 | paper white |
| 0x11d2c | 0.6 |
| 0x11d38 | `xmm7 / [rsi + 0x44]` |
| 0x11d3c | output scale divisor |
| 0x11d40 | ratio |
| 0x11d44 | black level |

Render-settings defaults are written at 0x1428db9xx.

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
| 0x2C-0x3B | 0x1401202a0 from 1 / 2.2 (a curve fit) |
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
| 0x90 | mid grey |
| 0x94 | output scale = ratio |

The display buffer (0x68 bytes, `rsp + 0xE0`, from 0x1401201e0): two
display blocks (0x140120260, 0x140120280 with index 3), then the encoding
block at 0x50: gamma 1, mode 3 (PQ), D60 → D65 1.

## Calibration menu

`BuildCalibrationParams` 0x142912d20 fills `D` from the same globals (with
`D[8]` = 3.8, `D[0x14]` = 1, `D[0x34]` = 4.39e-5) and calls 0x140c384a0 with
mode 2.

## Open questions

- What `postfx_apply_aces_rec709` and `postfx_apply_aces_candidate` switch.
- Whether the `HDR.*` visual settings entries are still read.
- What the HDR buffer's fields 0x00-0x4F feed; the output pass and UI blit
  in the mod read none of them.
- Where the post shader's (0xA3630520) branch flag is set: the LUT branch
  was picked in every capture.
