# Settings and fixed values

What the game's display settings do to the tone map and the output pass, and
which values never change. [CPU.md](CPU.md) lists the code behind each fact.

## SDR

### Tone map

SDR always uses the same tone map. The CPU picks its first preset whenever
HDR is off, and no menu setting or timecycle variable changes these values:

| Value | SDR |
|---|---|
| RRT tone scale | ACES 1.0 `segmented_spline_c5` |
| ODT tone scale | ACES 1.0 48-nit `segmented_spline_c9`, stock coefficients |
| min, mid, max | 0.02, 4.8 and 48 nits at scene 0.18 · 2^-6.5, 0.18 and 0.18 · 2^6.5 |
| end slopes | 0 (low), 0.04 (high) |
| dark → dim surround | on, power 0.9811 on Y |
| ODT saturation | 0.93 |
| D60 → D65 | on |
| chroma-boost reference | 4.8 nits |

After building the preset, the per-frame code copies a few fields from the
render settings: ODT saturation, luminance-only mode and blend, red modifier,
glow, and the chroma boost with its ranges. They come from one set of
timecycle globals in both modes, so HDR's parameters hold SDR's values. The
exe defaults keep ACES saturation at 0.93 (`postfx_aces_saturation_compensation`)
and the ICtCp chroma boost off (`postfx_vibrancy_amount = 0`); neither is set
by any weather cycle or normal modifier, and only three cheat-code filter
modifiers override them (see [Timecycle](#timecycle)). Captures also showed
red modifier and glow at 1. Only dim surround (off in HDR) and the chroma-boost
reference (the mid-gray target in HDR) differ by mode.

### Brightness

The SDR brightness slider sets the encoding gamma:

`gamma = 1.6 + 0.0533333 * slider` (that is, `1.6 + 0.8 * slider / 15`)

The default 15 gives 2.4. The encode is ACES `bt1886_r` with black 0, a pure
power: `pow(Y, 1 / gamma)`, with 0.02..48 nits mapped to 0..1. It is neither
the sRGB curve nor 2.2. The exe also holds an sRGB preset (moncurve 2.4,
0.055), but nothing selects it.

On a display with a 2.2 power, a 2.4 encode shows `pow(Y, 2.2 / 2.4)`: mid
gray (about 10% of white) shows at about 12%.

## HDR

### Sliders

The menu stores three integers: peak brightness (default 600), black level
(default 50) and paper white (default 50).

**Peak brightness** is the tone curve's maximum in nits, used as is (the
engine accepts 1 to 10000). It is also the output pass's shoulder peak.

**Black level** indexes a table by `slider / 5` (integer division). The
value is the tone curve's minimum in nits and the output pass's brightness
pivot. The default 50 is 0.04 nits. The tone curve's setup raises the
minimum to at least 1e-5 nits, so slider 0 gives a curve black of 1e-5
nits; the output pass's pivot takes the 0 as is.

In the calibration menu the slider does nothing at paper white 50. The
page's tone map uses a fixed minimum of 4.39e-5 nits instead of the black
level ([CPU.md](CPU.md)), and the output pass's mapping
`black + ratio * (x - black)` is `x` when the paper-white ratio is 1. At
other paper whites the black level moves the image through that mapping.

| Slider | 0 | 5 | 10 | 15 | 20 | 25 | 30 | 35 | 40 | 45 | 50 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| Nits | 0 | 0.0005 | 0.001 | 0.002 | 0.005 | 0.0075 | 0.01 | 0.015 | 0.02 | 0.03 | 0.04 |

| Slider | 55 | 60 | 65 | 70 | 75 | 80 | 85 | 90 | 95 | 100 |
|---|---|---|---|---|---|---|---|---|---|---|
| Nits | 0.05 | 0.06 | 0.08 | 0.1 | 0.12 | 0.15 | 0.2 | 0.3 | 0.4 | 0.5 |

**Paper white** sets two values, used in different shaders:

1. A mid-gray target for the tone-map LUT. It is not the curve's mid point:
   the SSTS keeps ACES's fixed mid point (4.8 nits at scene 0.18, slope
   1.55). The target sets an exposure shift of the curve's input so that
   scene 0.18 lands on it (see Tone map). With `s` the slider value:
   - below 50: `mid = 35 / 1.75^(t^1.5)`, `t = 1 - s / 50`; 20 nits at 0
   - from 50: `mid = 50 / (50 / 35)^(u^4)`, `u = 1 - (s - 50) / 50`; 35 nits
     at 50, 50 nits at 100

   A second input can move the target by up to ±0.75 stops within 15 to
   60 nits. It stays at its default (50, no change); no code writes it.
2. A paper-white level in nits, and from it a ratio that the output pass
   (`PS_BlitHDRACES`) applies to the tone-mapped image: a scale after the
   tone map, in a separate shader. The reference is the tone curve's output
   3.8 stops above scene mid gray (scene 0.18 · 2^3.8 ≈ 2.51):
   - from 50: `paper_white = reference * 2^(k * (s / 50 - 1))`, with k = 0.25,
     or 0.5 when the peak is above 1000
   - below 50: `paper_white = reference * (min(100, 0.35 * peak) / reference)^(1 - s / 50)`
   - `ratio = (paper_white - black) / (reference - black)`

   Paper white is truncated to whole nits. A result outside 70 to 1200 is
   dropped: paper white and the ratio keep their previous values.

The UI blit draws UI white at paper-white nits. At 50 the ratio is 1, so the
scene keeps the tone curve's output. The tone curve doesn't account for
the ratio, so the ratio moves the image's peak (Output pass).

### Tone map

HDR uses the third preset: the ACES 1.1 single-stage tone scale (SSTS), with
min = black level, max = peak, ACES's fixed mid point and an output scale of
1, so the LUT holds AP1 nits. Dark → dim surround is off and the
chroma-boost reference is the mid-gray target. Differences from stock ACES
1.1:

- `lookup_ACESmax` maps 48 to 10000 nits onto 6.5 to 15 stops; stock maps
  them onto 6.5 to 18. `lookup_ACESmin` is stock: 0.0001 to 0.02 nits onto
  -15 to -6.5 stops.
- The mid-gray target is never 4.8 nits, so the stock exposure shift
  always runs: the CPU inverts a curve built with the same min and max at
  the target and shifts the curve's input points by that exposure, so that
  scene 0.18 lands on the target. The min and max stops come from
  `lookup_ACESmin` and `lookup_ACESmax`, which assume a 4.8-nit mid gray,
  and the shift moves them with it: at paper white 50 the curve reaches its
  peak about 2 stops sooner above scene 0.18 than the lookup gives. At
  paper white 50, the reference 3.8 stops up reaches 277 nits at a peak of
  400, 355 at 600 and 465 at 1000.
- The tone-map LUT's QuasiLog input ends at scene 50.87 (+8.14 stops above
  mid gray); brighter input clamps to the top texel. The SSTS reaches its
  maximum at +8.46 stops at peak 600 and +9.31 at 1000, so the LUT tops out
  at 0.998 × and 0.974 × the peak. The CPU also writes 50.87 into the output
  pass's buffer (offset 0x70).

### Output pass

`PS_BlitHDRACES` applies `black + ratio * (x - black)`, then a highlight
shoulder on AP1 luminance that starts at 0.9 × peak with strength 0.5. The
shoulder levels off at 1.1 × peak, and maps an input at the peak to 0.967 ×
peak. So at paper white 50 the brightest output is 3% under the peak
setting. Below 50 the ratio pulls the peak down; above 50 it pushes it past
the shoulder start. It scales mid gray too, so the output mid gray equals
the mid-gray target only at 50.

With the defaults (peak 600, black 0.04 nits), from a model of the CPU math
(including the LUT's input limit):

| Paper white | Mid-gray target (nits) | Paper white (nits) | Ratio | Output peak (nits) | Output mid gray (nits) |
|---|---|---|---|---|---|
| 0 | 20.0 | 100 | 0.357 | 210 | 7.2 |
| 10 | 23.5 | 124 | 0.412 | 244 | 9.7 |
| 20 | 27.0 | 159 | 0.497 | 296 | 13.4 |
| 30 | 30.4 | 206 | 0.613 | 366 | 18.6 |
| 40 | 33.3 | 271 | 0.778 | 465 | 25.9 |
| 50 | 35.0 | 355 | 1.000 | 579 | 35.0 |
| 60 | 43.2 | 396 | 1.033 | 588 | 44.6 |
| 70 | 47.7 | 425 | 1.072 | 595 | 51.2 |
| 80 | 49.5 | 445 | 1.108 | 601 | 54.9 |
| 90 | 50.0 | 462 | 1.148 | 606 | 57.3 |
| 100 | 50.0 | 478 | 1.187 | 611 | 59.4 |

At a peak of 1000, paper white 0, 50 and 100 give 100, 465 and 647 nits of
paper white and an output peak of 268, 953 and 1016 nits.

Fixed fields of the output pass's buffer: shoulder start 0.9, strength 0.5,
input scale 1, UI transition start 0.6. The UI's low and high luminance
scales are both paper-white nits.

### Startup values

Before the menu applies its settings, the HDR values start at paper white
300 nits, peak 1000, both sliders 50 and a mid-gray target of 35 nits. The
visual settings file has matching paper-white entries (below); the four
`HDR.*PaperWhiteBrightness` visual settings entries have no references in
the exe (dead).

## Paths the game never takes

Shader branches that the CPU's values rule out. "Fixed" means the CPU writes
a constant; "never seen" means it held in every capture but the CPU side was
not traced.

| Shader | Branch | Why |
|---|---|---|
| Tone-map params (`tonemap/`) | SSTS in SDR, ACES 1.0 splines in HDR | Fixed per mode: SDR uses c5 + c9, HDR uses the SSTS |
| Tone-map params | Encoding modes 1 (moncurve), 2 (scRGB), 3 (PQ) | Fixed: SDR uses 0 (BT.1886 power), HDR uses linear |
| Tone-map params | Dim surround in HDR | Fixed off in HDR, on in SDR |
| Tone-map params | Output scale other than 1 in HDR | Fixed: its source is constant 1, and the custom white-point switch that would derive it from the 1000-nit c9 table's mid point (10 nits) is always 0 |
| `PS_BlitHDRACES` | Encoding other than PQ | Fixed: PQ with D60 → D65 |
| `PS_BlitHDRACES` | Input scale other than 1 | Fixed: constant 1 |
| `PS_BlitUISDRToBackbuffer` | Low/high luminance blend | Fixed: both scales are paper-white nits, so the blend has no effect |
| Composite (`composite/`) | Legacy branch (Hable-style filmic) | Fixed off via timecycle: `MODULE_postfx_tonemapping_Base` sets `postfx_apply_aces_rec709 = 1` at every time of day, which writes `params.Float4(1296).y = 1` (LUT branch) |

## Visual settings file

`common.rpf` holds the game's visual settings table. The entries that touch
the output:

- **`Tonemapping.*`**: Hable filmic values (bright: A 0.22, B 0.3, C 0.10,
  D 0.2, E 0.01, F 0.3, W 11.2, exposure -5; dark: E 0, exposure -2.5).
  Unused: the composite's legacy filmic branch never runs.
- **`HDR.*`**: `OverridePaperWhiteBrightness` 0, `MinPaperWhiteBrightness`
  50, `MaxPaperWhiteBrightness` 1000, `DefaultPaperWhiteBrightness` 300
  (all four unread, 0 refs in exe); `sRGBTransformEnabled` 0
  (`0x149162c57`) and `UseCustomWhitePointParams` 1 (`0x149162c54`), both
  read by `FillHdrOutputBuffers`; `PaperWhiteRefBlackPoint` 0.00175
  (`0x149162ca0`, loaded at startup and never read).
- **`HDR10ToSDR.tm.*`**: mid level in and out 0.18, contrast 1.3, highlights
  0.995, HDR max 100, crosstalk 4/2/8, saturation crosstalk 4/1/16. Loaded
  at startup (`0x145785bf0`) into the `postfx_lut` manager (`0x149aae570`)
  for its custom HDR LUT builders (`BakeColorLUT` / `BakeHDRColorLUT`).
- **`HDRDisplayMapping.*`**: hue-preserving ratio 0.6, min luminance for
  compression 0.5, min saturation 0.2, saturation boost 1.8, its
  highlight minimum ratio 0.6, saturation exponent 1.3, `enabled` 0
  (`0x149162cc4`). Loaded at startup (`0x145785bf0`) into the same
  `postfx_lut` manager (`0x149aae570`).
- **Dither**: LDR range 255, HDR 511, dynamic HDR 2048 → 64 (→ 32 at 4K),
  HDR10 range 1023.

## Timecycle

The timecycle (27 weather cycles and 49 modifiers in `common.rpf`) feeds
grading and exposure, not the tone curve: it holds no min, mid or max nits.
The variables near the tone map:

- `postfx_apply_aces_rec709` and `postfx_apply_aces_candidate`: 0 in every
  weather cycle. `postfx_apply_aces_rec709` is set to 1 at every time of
  day by `MODULE_postfx_tonemapping_Base` (and by 56 other modifiers) and
  selects the composite's LUT path (`params.Float4(1296).y`).
  `postfx_apply_aces_candidate` has 0 readers in the exe.
- `postfx_aces_use_gamut_compress`: 0 in every weather cycle, but the
  modifier `MODULE_postfx_tonemapping_Base` sets it to 1 at every time of
  day, which fits the HDR and SDR paths running the gamut-compress LUT
  builders (0xE73565EE, 0xF060605F). Its limits (1.1465, 1.2637, 1.3096),
  thresholds (0.8145, 0.8018, 0.8799) and exponent (1.1973) are the same at
  every time of day in the 25 weather cycles that set them; the other two
  don't, and no modifier does, so they are constant. They are close to ACES 1.3's (1.147, 1.264, 1.312;
  0.815, 0.803, 0.880; 1.2) but not equal; the LUT builders read the
  game's values.
- `postfx_aces_luminance_only_enabled` and
  `postfx_aces_luminance_only_saturation`: default `0`; `0` in all weather
  cycles and never set by any modifier.
- `postfx_aces_saturation_compensation` (ODT saturation, exe default `0.93`)
  and `postfx_vibrancy_*` (ICtCp chroma boost: `postfx_vibrancy_amount`
  default `0`, `postfx_vibrancy_saturation_low` `0.02`,
  `postfx_vibrancy_saturation_high` `0.2`, shadow range `-4` to `-2`,
  highlight range `0.15` to `2`): unused by all weather cycles and normal
  modifiers. Only three cheat-code filter modifiers touch them:
  `Cheat_Code_01` and `CheatCODE_0` set `postfx_vibrancy_amount = 1` and
  `postfx_aces_saturation_compensation = 1`; `CheatCODE_14` sets
  `postfx_vibrancy_amount = 1`, `postfx_vibrancy_saturation_low = 0.02`,
  `postfx_vibrancy_saturation_high = 0.6` and
  `postfx_aces_saturation_compensation = 0.337197`.
- `postfx_tonemap_filmic_*` and `postfx_tonemap_curve_cp0` to `cp9`: the
  unused filmic branch.
- `postfx_tonemap_use_curve`: enables the LUT path's per-channel 1D curves
  (`params.Float4(1280).x`).
- `postfx_contrast_amount` and `postfx_contrast_pivot` (0.18): the post
  shader's contrast step.
- Grading inputs: `postfx_color_grading_*` per tonal range (offset, gamma, gain,
  saturation, contrast, pivot), `postfx_white_balance_*`,
  `postfx_weather_color_correction`, `lut_tc_strength_mult`.
- Exposure: `postfx_exposure_*`, with compensation curve points;
  `postfx_local_exposure_enabled` (0 in weather cycles, 1 in some modifiers)
  with `postfx_local_exposure_{sh_contrast, hl_contrast, dt_contrast,
  blur_lum_amount}`.
- Vignette, scotopic shift, lens flares and chromatic aberration.
