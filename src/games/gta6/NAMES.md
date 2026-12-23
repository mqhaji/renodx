# Game shader names

Entry-point names from the game's shader archives that relate to the tone
map, grading and output, and how they were matched to the PC hashes.

## Matching names to hashes

`shaders.rpf` holds two `.sgd` bundles. Each entry is a name
(`Name_<8 hex digits>_Wrapped`; the hex is per source file, shared by its
variants) followed by a raw-deflate DXBC container. That container's DXIL
part holds no bitcode: an `XDAT` section wraps a zlib stream with an `FSSM`
payload, Xbox Series (RDNA 2) machine code. The PC build runs translations
of that code, so the archive's hashes never equal the runtime ones.

A runtime shader is matched to the archived program whose machine code:

1. contains every float literal of the runtime DXIL (AMD inline constants
   such as 0.5, 1, 2 and 4 excluded), and
2. has the same counts of image samples and loads, buffer loads and
   transcendental instructions (exp, log, rcp, sqrt, sin).

Ties are broken by literals only one candidate has (for example the
QuasiLog shaper's constants against the log shaper's), loop bounds (4, 8
or 16 layers) or the number of exports. The machine code is walked
instruction by instruction from the code offset at 0xC0 of the payload
(size at 0xC8) to `s_endpgm`.

| Hash | Name |
|---|---|
| 0x34B8CBD0 | CS_BakeHDRColorLUT_Custom |
| 0xB704A582 | CS_BakeColorLUT_Custom |
| 0x9622FE76, 0x06870112 | CS_BakeLUT_2DBezier_2Segment_{LinearShaper, LogShaper} |
| 0x440E9EC6, 0x3186CC38 | CS_BakeLUT_2DBezier_3Segment_{LinearShaper, LogShaper} |
| 0xE03110C2, 0xD09D4200 | CS_BakeLUT_2DBezier_4Segment_{LinearShaper, LogShaper} |
| 0xFF78D0BF | PS_CompositeIndirectDrawBlend |
| 0xC3272533 | PS_CopyDithering |
| 0xE8926056 | CS_CopyWindFieldToCpuReadableResource |
| 0xA89A1D53 | LuminanceFromHDRBinkCS |
| 0x7730C892 | PS_BlitHDRBlackLevelCalibration (4 of 5 literals) |
| 0xB5E13126 | PS_ScriptImageCapture |
| 0x22273B75 | PS_UIColorLUT |
| 0xC1514121 | PS_BinkHDR |
| 0x3819ADE2 | PS_BinkHDRNoAlpha |
| 0xF4C83C48 | PS_PostFXFootage_Displace_TexSetICtCpA |

The table lists shaders the mod doesn't replace. The mod's shader files
carry their names, each matched the same way, except 0xB8B71365: no
archived program matches it exactly, and its name, PS_Composite, comes from
its code. It computes the same image as PS_CompositeNMB without the NMB
layer (the mod's rewrite of both is bit-exact against each), and it reads
its slots from a fixed root row. 0x012C303E matches PS_CompositeMaskedLUTs
and 0xE3F2CF40 PS_CompositeNMBMaskedLUTs, each on 57 of its 58 literals;
the masked-LUT passes always add grain (CPU.md). The UI sprite shaders have
no literals and too few instructions to tell apart. 0x6AAA06F4 is named by
the pass the exe draws (below).

## Tone-map LUT builders (`postfx_aces`)

- `CS_BakeACESWithGamutCompressLUT_{LinearShaper, LogShaper, PQShaper, QuasiLogShaper}`
- `CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper`
- `CS_BakeCESLUT_{LinearShaper, LogShaper, PQShaper, QuasiLogShaper}`
- `CS_BakeCESTonemapOnlyLUT_QuasiLogShaper`

## Grading LUTs (`postfx_lut`, `postfx_splines`)

- `CS_LUT3DBakeColorGradingAdjustments`
- `CS_LUT3DIdentity`, `CS_LUTSingleColor`
- `CS_LUT3DBlend{4, 8, 16}`, `CS_LUT3DBlend{4, 8, 16}WithBaseLayer`,
  `CS_LUT3DBlend{4, 8, 16}WithTonalAdjustments`
- `CS_BakeColorLUT_Custom`, `CS_BakeHDRColorLUT_Custom`,
  `CS_BakeHDRUIColorLUT_Custom`
- `CS_BakeLUT_2DBezier_{2, 3, 4}Segment_{LinearShaper, LogShaper}`
- Pixel-shader versions: `PS_LUT3DIdentity`, `PS_LUTSingleColor`,
  `PS_LUT3DBlend{4, 8, 16}`, `PS_LUT3DBlend{4, 8, 16}WithTonalAdjustments`,
  `PS_UIColorLUT`

## Post passes (`postfx`)

The effect's one technique, `PostFx`, in archive order. The exe draws these
passes by number (CPU.md).

| Pass | Name |
|---|---|
| 0-3 | `PS_Composite`, `PS_CompositeNMB`, `PS_CompositeNoise`, `PS_CompositeNMBNoise` |
| 4-7 | the same four with `DM` |
| 8-11 | `PS_CompositeMaskedLUTs`, `PS_CompositeNMBMaskedLUTs`, `PS_CompositeDMMaskedLUTs`, `PS_CompositeNMBDMMaskedLUTs` |
| 12-17 | `PS_EarlyComposite` and `PS_EarlyComposite_HeatHaze_{Simple, Double}`, each with a `_Downsample` version |
| 18 | `CS_DepthUpscale` |
| 19, 20 | `PS_SimpleTonemap`, `PS_HDRPassThroughRGB` |
| 21 | `PS_JustExposure` |
| 22-24 | `PS_CalculateExposure`, `PS_ResetExposure`, `PS_SetExposurePrevious` |
| 25, 26 | `PS_Copy` (0x6AAA06F4), `PS_CopyPoint` |
| 27 | `PS_LensDistortion` |
| 28 | `PS_NoExposure` |
| 29 | `PS_LateComposite` (0x17BAEC4E) |
| 30 | `PS_UIColorLUT` |
| 31 | `PS_ScriptImageCapture` (0xB5E13126) |
| 32 | `PS_CopyDithering` (0xC3272533) |

## Other composites and tone maps

- `PS_AIFComposite` with `WithLUT`, `WithNoise`, `WithVignetting` and their
  combinations
- `PS_ToneMap`, `PS_PassthroughCopyWithTonemapping`,
  `PS_GaussianPyramidAnalysisWithTonemapping`
- `PS_TAA2_SpatialUpscaleWithDithering`

## Output and calibration blits

- `PS_BlitHDRACES`, `PS_BlitUISDRToBackbuffer`
- `PS_BlitHDRBackbufferToSDR`, `PS_BlitHDRGameScreenshotToSRGB`
- `PS_BlitHDRPaperwhiteCalibration`, `PS_BlitHDRBlackLevelCalibration`,
  `PS_BlitHDRPeakBrightnessCalibration`, `PS_BlitCalibration`

## Histograms

- `CS_ComputeHistogram`, `CS_BuildHistogramSlices`,
  `CS_BuildHistogramU8Technique`, `CS_CollapseHistogramSlices64`,
  `CS_TraverseHistogram`, `CS_ApplyHistogramCutOff`, `CS_ResetHistogram`
- `PS_DrawHistogram`, `PS_DrawHistogramRGB`

## Video

- `PS_BinkHDR`, `PS_BinkHDRNoAlpha`, `PS_BinkEncodeLumaHDR`,
  `PS_BinkEncodeChromaHDR`

## Other audited archive families

Across all 7,011 entries in both `.sgd` bundles, two additional shader
families were audited for HDR/tone-curve behavior:

- `postfx_footage`: 136 blend shaders matched and replaced under
  `footage/` (27 Photoshop blend modes across `TexSingleRGBA`,
  `TexArrayRGBA`, `TexSetYYYA`, `TexSetYUVA`, and `TexSetICtCpA`, plus
  `EPS_PostFXFootage_Normal_TexSingleRGBA_UseEntityMask`). The displacement
  pass `PS_PostFXFootage_Displace_TexSetICtCpA` (`0xF4C83C48`) does not
  blend color and is left unmodified.
- `TelescopicSight`: 13 pixel shaders with separate HDR/SDR pipelines
  (`0x1429009a0`); RDNA2 ISA has 0 log/exp ops, so the split is purely
  target format (`r11g11b10_float` vs `r10g10b10a2_unorm`).
