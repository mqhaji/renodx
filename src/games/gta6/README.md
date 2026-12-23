# Grand Theft Auto VI

How the game turns the scene into the final image in HDR and in SDR, and
what the mod replaces. Shader hashes are the PC build's. The chart combines
DevKit snapshots with static analysis of `game_scarlett_master.exe` and the
`.sgd` shader archives; dashed boxes are situational or run only on
settings changes, menus, captures or calibration.

- [SETTINGS.md](SETTINGS.md): what the game's display settings map to,
  fixed values, and shader paths the game never takes
- [CPU.md](CPU.md): addresses of the CPU code behind those values
- [NAMES.md](NAMES.md): the game's shader names and how they were matched
  to the PC hashes

## Flow

```mermaid
%%{init: {"theme": "base", "flowchart": {"wrappingWidth": 1400, "nodeSpacing": 50, "rankSpacing": 34, "padding": 16}, "themeVariables": {"fontSize": "18px", "background": "#0d1117", "primaryColor": "#121d2b", "primaryTextColor": "#e6edf3", "primaryBorderColor": "#4c8eda", "textColor": "#e6edf3", "lineColor": "#9aa4b2", "clusterBkg": "#151a21", "clusterBorder": "#30363d", "titleColor": "#c9d1d9", "edgeLabelBackground": "#0d1117"}}}%%
flowchart TB
  classDef pass fill:#121d2b,stroke:#4c8eda,stroke-width:2px,color:#e6edf3
  classDef rare fill:#0d1117,stroke:#4c8eda,stroke-width:2px,stroke-dasharray:6 4,color:#e6edf3
  classDef target fill:#2b1b0f,stroke:#e3863b,stroke-width:2px,color:#e6edf3
  classDef decision fill:#21262d,stroke:#6e7681,stroke-width:2px,color:#c9d1d9
  classDef panel fill:#151a21,stroke:#30363d,stroke-width:1.5px,color:#c9d1d9
  subgraph shared["Every frame, both modes: scene grading LUTs, pre-composite linear scene, and local exposure"]
    direction LR
    subgraph grading["Scene grading LUTs (3D QuasiLog, bindless — chaining hidden)"]
      direction TB
      wb("<div style='width:680px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x0D09EFF1</b> &nbsp;white balance, linear &amp; log grading<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DBakeColorGradingAdjustments</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/>source temp/tint (or auto 2D texture) to dest white; linear grading per tonal range; log grading on log codes &rarr; 3D log LUT</div>")
      blend("<div style='width:680px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x5652C604</b> &nbsp;LUT blend<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DBlend4WithBaseLayer (+5 variants)</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/>base layer + 4 layer 3D LUTs (scale/bias), weighted sum in linear &rarr; 3D log LUT</div>")
      neutral("<div style='width:680px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x91FC850B</b> &nbsp;neutral LUTs, 7 dispatches<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DIdentity</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/>LUT size &rarr; identity 3D log LUTs</div>")
      tonal("<div style='width:680px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x5F818C1F</b> &nbsp;tonal adjustments blend<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DBlend4WithTonalAdjustments (+2 variants)</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/>4 tonal adjustment layers applied independently, weighted sum in linear &rarr; 3D log LUT</div>")
    end
    subgraph scene["Pre-composite linear scene &amp; local exposure"]
      direction TB
      precomp("<div style='width:680px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>pre-composite</b> &nbsp;linear scene passes (mode-agnostic)<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>CS / PS</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>0x1417bd7f0 &mdash; no IsHdrOutput checks</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/>heat haze, scattering, entity masks, screen trail &rarr; TemporalAA / TAA2 &rarr; hair resolve &rarr; bloom downsamples &amp; coronas &rarr; MotionBlur (NMB) &rarr; exposure (pp_exposure*) &rarr; lens flares &rarr; bloom upsample &rarr; displacement noise</div>")
      histogram("<div style='width:680px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xDFCB7CEA</b> &nbsp;local exposure grid<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_ComputeLuminanceBilateralGrid</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/>scene color with postfx gradients &amp; bloom, times exposure, binned &rarr; 3D texture (32 bins per 64×64 tile)</div>")
      precomp --> histogram
    end
  end

  mode{"output mode"}
  grading -- "3D grading LUTs" --> mode
  scene -- "scene, bloom, local exposure" --> mode

  subgraph hdr["HDR"]
    direction TB
    hdr_builder("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xE73565EE</b> &nbsp;tone-map LUT builder<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>QuasiLog &rarr; BT.709 &rarr; AP0, gamut compression<br/>RRT glow, red modifier and saturation<br/>ACES 1.1 SSTS from black level to peak, mid gray from paper white<br/>chroma boost, ODT saturation</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D LUT: QuasiLog input &rarr;<br/>linear AP1 nits<br/>r16g16b16a16_float, 64³</td></tr></table></div>")
    hdr_post("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xA3630520</b> &nbsp;post composite<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_CompositeNMB; also Composite, Noise, NMBNoise,<br/>MaskedLUTs, NMBMaskedLUTs</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>scene, NMB layer, postfx gradients, bloom<br/>LUT path: local exposure (bilateral grid),<br/>lens flares, contrast, 1D curves, grading LUT,<br/>depth and mask LUT blends, tone-map LUT<br/>vignette, scotopic shift, overlay, dither<br/>targets matched by size and draw order:<br/>scene r16g16b16a16_float; bloom r11g11b10_float, 1920×1080;<br/>exposure r32g32b32a32_float, 1×1; luminance r16_float, 480×270</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r11g11b10_float<br/>linear AP1 nits</td></tr></table></div>")
    hdr_blur("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>post-composite</b> &nbsp;effects, menu blur &amp; UI blur<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>postfx_footage (136 blend shaders), CS_DepthUpscale, entity highlights, post-fx mask, CS_TAA2_Sharpen, PS_LensDistortion, distortion warp, mosaic, blurred edges, TelescopicSight, timed fades<br/>menus: noise mask 0xD9090F00, two blurs, then PS_LateComposite 0x17BAEC4E (vignette &amp; grain again)<br/>photo mode: 1920×1080 to 480×270; weapon wheel: UI blur copies 0xDAF86E13 &amp; 0x30D3D32A<br/>radar draws onto its target before UI</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>blended onto the post output (0xFBE3A61D), r11g11b10_float</td></tr></table></div>")
    hdr_ss("<div style='width:560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x97225C33</b> &nbsp;HDR screenshot &amp; script capture<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_BlitHDRGameScreenshotToSRGB / AnimImgFilter / PS_ScriptImageCapture 0xB5E13126</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>screenshot (im pass 9): brightness, shoulder, unadapted AP1 &rarr; BT.709, gamma 2.2<br/>filtered screenshot: AnimImgFilter (0x14290d940)<br/>script capture (postfx pass 31): piecewise sRGB/gamma curve only</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>screenshot / capture target</td></tr></table></div>")
    copy("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x6AAA06F4</b> &nbsp;copy to the game target<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_Copy (or PS_CopyPoint on upscale)</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>r11g11b10_float</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r11g11b10_float<br/>game target</td></tr></table></div>")
    calibration("<div style='width:560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xB2ED20D8</b> &nbsp;calibration pages<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PaperWhite; BlackLevel 0x7730C892 &amp; Peak (CPU PQ)</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>backdrop 0xFD181791<br/>PaperWhite tone maps with menu sliders; BlackLevel &amp; Peak blit CPU PQ-encoded patterns</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>alpha blend onto the game target,<br/>linear AP1</td></tr></table></div>")
    ui_target("<div style='width:560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>UI</b> &nbsp;sprites into the UI target<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>0xEA350444 clears it<br/>UI textures</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r8g8b8a8_unorm UI target,<br/>premultiplied</td></tr></table></div>")
    hdr_ui("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x6CE09AF2</b> &nbsp;UI blit<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_BlitUISDRToBackbuffer</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>UI target, decoded as sRGB or gamma 2.2, to AP1<br/>inverse brightness mapping: paper white, black level<br/>dither noise</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>AP1, premultiplied blend onto<br/>the game target, through the<br/>output pass's inverse</td></tr></table></div>")
    output("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xB6E64585</b> &nbsp;brightness, shoulder, BT.2020, PQ<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_BlitHDRACES</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>game target, linear AP1<br/>brightness mapping: paper-white ratio around the black level<br/>highlight shoulder to the peak<br/>BT.2020, PQ encode, dither noise</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r10g10b10a2_unorm<br/>BT.2020 PQ</td></tr></table></div>")
    hdr_swap[/"<div style='width:640px;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b>Swap chain</b>: r10g10b10a2_unorm, BT.2020 PQ</div>"/]
    hdr_builder -. "64³ tone-map LUT" .-> hdr_post
    hdr_post --> copy --> hdr_ui --> output -- emulator copy --> hdr_swap
    hdr_post -. post / menus .-> hdr_blur -.-> copy
    hdr_blur -. capture .-> hdr_ss
    copy -. HDR calibration .-> calibration -.-> hdr_ui
    ui_target --> hdr_ui
  end

  subgraph sdr["SDR"]
    direction TB
    sdr_builder("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xF060605F</b> &nbsp;tone-map LUT builder<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_BakeACESWithGamutCompressLUT_QuasiLogShaper</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>QuasiLog &rarr; BT.709 &rarr; AP0, gamut compression<br/>RRT glow, red modifier and saturation<br/>fixed ACES 1.0 RRT + 48-nit ODT<br/>chroma boost, dim surround, ODT saturation<br/>power encode, gamma from the brightness slider</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D LUT: QuasiLog input &rarr;<br/>display-encoded<br/>r16g16b16a16_float, 64³</td></tr></table></div>")
    sdr_post("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xA3630520</b> &nbsp;post composite<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_CompositeNMB; also Composite, Noise, NMBNoise,<br/>MaskedLUTs, NMBMaskedLUTs</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>scene, NMB layer, postfx gradients, bloom<br/>LUT path: local exposure (bilateral grid),<br/>lens flares, contrast, 1D curves, grading LUT,<br/>depth and mask LUT blends, tone-map LUT<br/>vignette, scotopic shift, overlay, dither</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r10g10b10a2_unorm<br/>display-encoded</td></tr></table></div>")
    sdr_blur("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>post-composite</b> &nbsp;effects, menu blur &amp; UI blur<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>same post-composite sequence (incl. postfx_footage) on r10g10b10a2_unorm<br/>menus: noise mask 0xD9090F00, two blurs, then PS_LateComposite 0x17BAEC4E<br/>photo mode: 1920×1080 to 480×270; UI blur: plain copy 0x16FA09EF + pyramid<br/>radar &amp; SDR screenshot (im pass 1 CS_BLIT)</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>blended onto the post output (0xFBE3A61D), r10g10b10a2_unorm</td></tr></table></div>")
    dither("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xC3272533</b> &nbsp;blue-noise dither<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_CopyDithering (r8g8b8a8_unorm; else PS_Copy / PS_CopyPoint)</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>r10g10b10a2_unorm<br/>64×64 blue noise</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r8g8b8a8_unorm back buffer</td></tr></table></div>")
    sdr_ui("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x72F3CBB3</b> &nbsp;UI composite<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>UI target: 0xEA350444 clears it,<br/>then the UI sprites<br/>times vertex color</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>premultiplied blend<br/>onto the back buffer,<br/>display-encoded</td></tr></table></div>")
    sdr_swap[/"<div style='width:640px;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b>Swap chain</b>: r8g8b8a8_unorm, gamma 2.4 power by default</div>"/]
    sdr_builder -. "64³ tone-map LUT" .-> sdr_post
    sdr_post --> dither --> sdr_ui -- emulator copy --> sdr_swap
    sdr_post -. post / menus .-> sdr_blur -.-> dither
  end

  mode -- HDR --> hdr_post
  mode -- SDR --> sdr_post

  class wb,blend,neutral,tonal,precomp,histogram,hdr_post,copy,ui_target,hdr_ui,output,sdr_post,dither,sdr_ui pass
  class hdr_builder,sdr_builder,calibration,hdr_blur,hdr_ss,sdr_blur rare
  class hdr_swap,sdr_swap target
  class mode decision
  class shared,grading,scene,hdr,sdr panel
```

Each box is one shader pass: hash and job, with the shader stage on the
right, then what it reads and writes. Dashed boxes don't run every frame:
the tone-map LUT builders run when the settings change, the blur behind
menus, and the calibration page only in the HDR calibration menu. The
composite applies its last effects (vignette, film grain, scotopic shift,
overlay, dither) after the tone-map LUT, so in SDR they work on
display-encoded values and in HDR on linear nits; behind menus,
0x17BAEC4E runs the vignette and grain again. The bindless heap hides
which grading pass reads which LUT. The grading passes and the HDR path
come from HDR snapshots, one in the calibration menu; the SDR path comes
from photo mode and the menus. A rendered copy of the chart is
[flow.png](flow.png).

## Files

Shader files are named after the game's shaders, and `addon.cpp` maps each
shader's PC build hash to its file. The names come from the game's shader
archive, which holds Xbox Series machine code; the PC build runs
translations of it, so its hashes differ. [NAMES.md](NAMES.md) has how
each runtime shader was matched to its archived program. The UI sprite
shaders have too little code to match and have no names.

Variants of one shader share a header and set its options with defines,
one file per variant.

| Path | Contents |
|---|---|
| `addon.cpp` | The add-on: settings, display peak detection, shader replacement |
| `gamut.hpp` | Precomputed target-gamut matrices and EDID primary detection/clamping for PhotopicDRT |
| `shared.h` | The settings struct, its constant buffer (`b0, space50`), `RENODX_*` macros and the Tone Mapper values |
| `common.hlsli` | Included by every shader: `shared.h`, the game's root constants and sampler, and bindless access (slot table, parameter buffers, descriptors) |
| `color.hlsli` | Color matrices the game uses: the ACES D65 → D60 adaptation, unadapted AP1 → XYZ → BT.709, ICtCp, BT.709 → AP0 |
| `display.hlsli` | The ODT's last steps: display primaries and the display encoding |
| `quasilog.hlsli` | The QuasiLog shaper of the grading and tone-map LUTs |
| `post.hlsli` | Math the composite shares with the local exposure grid: the postfx gradients, the vignette distance/mask, the exposure's luminance |
| `grading/` | Grading LUT passes and their shared parameter layout (`grading.hlsli`) |
| `grading/blend/` | LUT layer blends, 6 variants of `lut_blend.hlsli` |
| `grading/tonal/` | Tonal adjustment layer blends, 3 variants of `tonal_adjustments.hlsli` |
| `exposure/` | The local exposure grid |
| `footage/` | Post-FX footage blend passes (`postfx_footage.hlsli`), 136 variants under `rgba/`, `array/`, `yyya/`, `yuva/`, and `ictcpa/` |
| `composite/` | The post composite (6 variants of `composite.hlsli`), the late composite, and the vignette and film grain they share (`effects.hlsli`) |
| `tonemap/` | The ACES tone map (`aces.hlsli`, `tonemap.hlsli`), Vanilla+'s curve (`vanilla_plus.hlsli`), RenoDX (PhotopicDRT)'s standalone tone map (`photopic_drt.hlsli`, no includes; GTA VI's config is built in `tonemap.hlsli`), RenoDX (PsychoV-37)'s wrapper (`psychov.hlsli`), and the paper-white calibration page |
| `tonemap/psychov/` | Original PsychoV Test37 (`test37.hlsli`, `radial37.hlsli`) |
| `tonemap/lut/` | Tone-map LUT builders, 10 variants of `lut_builder.hlsli` |
| `output/` | The HDR output pass, the HDR game screenshot blit, and the buffers they share with the UI blit (`output.hlsli`) |
| `ui/` | The HDR UI color LUT, the HDR UI blit, and the UI blur's tone-mapped copies of the frame (`blur.hlsli`) |

## Render path

End-to-end rendering order traced across `game_scarlett_master.exe`
(`0x1417bd7f0`, `0x144fd1b20`) and all 7,011 shaders in both `.sgd`
archives (`31928ef38b7f4426.sgd`, `42609f942ec6700e.sgd`). Addresses are in
[CPU.md](CPU.md).

1. **Per-frame LUTs**: `postfx_aces` (`0x14101c9f0`) bakes the 64³
   `r16g16b16a16_float` tone-map LUT (`0x14765a670`; all 10 builders
   replaced). `postfx_lut` (`0x149aae570`) bakes the 33³ grading LUT
   (`+0x9ec8`; all 12 `CS_LUT3D*` compute builders replaced). In HDR it
   also creates three extra LUTs: `+0x99e8` 32³ `BakeColorLUT`
   (`CS_BakeColorLUT_Custom`), `+0x9b88` 64³ `BakeHDRColorLUT`
   (`CS_BakeHDRColorLUT_Custom`), and `+0x9d28` 32³ `BakeHDRUIColorLUT`
   (`CS_BakeHDRUIColorLUT_Custom`).
2. **Pre-composite linear scene** (mode-agnostic, no `IsHdrOutput` checks):
   heat haze, scattering transmittance, entity masks, screen trail →
   `TemporalAA` / `TAA2` → hair resolve → bloom downsamples
   (`CS_BloomDownsampleKaris*`) and coronas → `MotionBlur` (NMB) → exposure
   (`pp_exposure*`) → lens flares → bloom upsample
   (`PS_UpSampleBloomFilterBlend`) → turbulent displacement noise →
   bilateral grid (`CS_ComputeLuminanceBilateralGrid`, replaced).
3. **Main composite** (`0x1417c08e7`): `postfx` passes 0–3
   (`PS_Composite{,NMB,Noise,NMBNoise}`) and 8–11
   (`PS_Composite{,NMB}MaskedLUTs`, ignoring the noise bit), all 6 replaced.
   Writes linear AP1 nits to `r11g11b10_float` in HDR or display-encoded
   `r10g10b10a2_unorm` in SDR.
4. **Post-composite passes & captures** (`0x1417c0a0c`–`0x1417c28ab`):
   `postfx_footage` blend draw lists (`0x14172dd60`, 136 blend shaders
   replaced under `footage/`), `CS_DepthUpscale` (pass 18), entity
   highlights, post-fx mask, `CS_TAA2_Sharpen`, `PS_LensDistortion`
   (pass 27), distortion warp, mosaic, blurred edges, `TelescopicSight`
   (`0x1429009a0`), timed fades, menu blur + `PS_LateComposite` (pass 29,
   replaced; also called from frontend path `0x140118cb0`), UI blur copies
   (`BlurFilters`: `PS_PassthroughCopyWithTonemapping` `0xDAF86E13` and
   `PS_GaussianPyramidAnalysisWithTonemapping` `0x30D3D32A` in HDR, both
   replaced; plain `PS_PassthroughCopy` `0x16FA09EF` in SDR), radar,
   screenshots (`im` pass 9 `PS_BlitHDRGameScreenshotToSRGB` `0x97225C33`
   in HDR, replaced; `im` pass 1 `CS_BLIT` in SDR), script captures
   (`postfx` pass 31 `PS_ScriptImageCapture` `0xB5E13126`), and the final
   copy (`PS_Copy` pass 25, `PS_CopyPoint` pass 26 on upscale, or
   `PS_CopyDithering` pass 32 in SDR `r8g8b8a8_unorm`).
5. **Frame tail & output** (`0x144fd1b20` + `im` effect `0x1476667b8`,
   registered at `0x145cb5310`):
   - **SDR**: draws UI directly onto the back buffer (`0x140124760`).
   - **HDR**: draws UI to the `r8g8b8a8_unorm` UI target → blends onto the
     linear AP1 game target via `im` pass 5 (`PS_BlitUISDRToBackbuffer`,
     replaced) → encodes linear AP1 to BT.2020 PQ via `im` pass 3
     (`PS_BlitHDRACES`, replaced; also called by `0x142257860` and
     `0x1408e8ec0`).
6. **Archive audit (7,011 shaders)**:
   - *Awaiting PC hashes (0 found in dump/cache)*:
     - `AnimImgFilter`: 8 `PS_AIFComposite*` variants (`0x14290d940`, via
       `0x14290d100`), sharing the composite's film-grain and vignette
       fills plus an optional 16³ LUT. This is the filtered screenshot /
       photo-filter composite path: called from screenshot capture
       (`0x1428c0520`, mutually exclusive with
       `PS_BlitHDRGameScreenshotToSRGB` when an image filter is active)
       and image-filter preview (`0x1425efcf0`).
   - *Replaced situational shaders*:
     - `postfx_footage`: 136 blend shaders under `footage/` (27 Photoshop
       blend modes across 5 texture sets + `UseEntityMask`).
   - *Confirmed safe, unreachable, or non-output*:
     - `PS_BinkHDR` (`0xC1514121`), `PS_BinkHDRNoAlpha` (`0x3819ADE2`),
       and `LuminanceFromHDRBinkCS` (`0xA89A1D53`): pure PQ ICtCp → linear
       BT.2020 × 125 (`1.0 = 80 nits`) × vertex color and compute
       metering; no paper-white, peak, tone-map, or AP1 math.
     - `PS_UIColorLUT` (`postfx` pass 30, `0x22273B75`): pure 0..1 33³ LUT
       lookup on the `r8g8b8a8_unorm` UI target (`0x147665ca8`) before
       `PS_BlitUISDRToBackbuffer`.
     - `PS_PostFXFootage_Displace_TexSetICtCpA` (`0xF4C83C48`):
       displacement only, no color blending.
     - `PS_ScriptImageCapture` (`0xB5E13126`): piecewise sRGB/gamma curve
       from `hdr[0x2c..0x3b]` only, no brightness mapping or AP1 matrix.
     - `PS_BlitHDRBlackLevelCalibration` (`0x7730C892`) and
       `PS_BlitHDRPeakBrightnessCalibration`: CPU PQ-encodes slider values
       (`0x142912cd0`); shaders have 0 log/exp/rcp ops.
     - `TelescopicSight` (13 PS): 0 log/exp ops; HDR/SDR split is target
       format only.
     - `CS_BakeHDRColorLUT_Custom` (`0x34B8CBD0`): bound by `ImBlitBind`
       for passes 3–5, but neither `PS_BlitHDRACES` nor
       `PS_BlitUISDRToBackbuffer` samples a 3D LUT.
     - Unreachable passes (0 callers): `postfx` 4–7 (`DM`), 12–17
       (`EarlyComposite*`), 19 (`PS_SimpleTonemap`), 20
       (`PS_HDRPassThroughRGB`), 21 (`PS_JustExposure`), 28
       (`PS_NoExposure`), and `im` pass 4 (`PS_BlitHDRBackbufferToSDR`).
     - Non-output: `PS_ToneMap` (`im` pass 26, single-sample `pow` blit)
       and `ps_simple_tonemap` (`0xF2F87798`, mirror shader).

## Grading passes (`grading/`)

Grading LUTs use the QuasiLog shaper in `quasilog.hlsli`: scene-linear
BT.709 in log2 with mid gray at code 428 of 1023 and 14 stops, offset so
that code 0 is black. The passes share one parameter buffer
(`grading/grading.hlsli`). In capture order:

- **CS_BakeHDRUIColorLUT_Custom 0xC76F92F5** (`ui/`): bakes the HDR UI
  color LUT over 0..1 input (no shaper): levels (input black, white and
  gamma), lift and gain, output gamma, contrast around a pivot, then hue,
  saturation and value in HSV. It runs every frame with the grading passes
  but is the UI's LUT, not the scene's.
- **CS_LUT3DBakeColorGradingAdjustments 0x0D09EFF1**: bakes a QuasiLog LUT:
  1. white balance: adapts the white of a source temperature and tint to a
     destination white (Bradford). The temperature can follow a measurement
     texture. Auto mode moves the target toward D65 in mired and strengthens
     the adaptation when the target is clamped. Optional shadow, midtone and
     highlight tonal ranges each get a separate balance.
  2. optional linear color grading: per tonal range saturation, contrast
     around a pivot, offset, gamma and gain.
  3. optional log color grading: the same controls, blended per tonal range
     and applied to QuasiLog codes.
- **LUT blend** (`grading/blend/`, 0x5652C604 captured): samples each
  LUT layer with the texel's color, or with that color run through a base
  layer first. Each layer LUT has its own scale and bias for its size. Blends
  them in linear, `w_input * input + sum(w_i * layer_i)`, and writes a
  QuasiLog LUT. Variants differ by layer count and whether a base layer is
  used:
  CS_LUT3DBlend4 0xA68DE64C, CS_LUT3DBlend4WithBaseLayer 0x5652C604,
  CS_LUT3DBlend8 0x5CB2B301, CS_LUT3DBlend8WithBaseLayer 0xAEA58621,
  CS_LUT3DBlend16WithBaseLayer 0x177BFA61 (the base layer and 15 layers),
  CS_LUT3DBlend16 0x1570FEF2.
- **CS_LUT3DIdentity 0x91FC850B**: writes a neutral QuasiLog LUT.
- **Tonal adjustments blend** (`grading/tonal/`, 0x5F818C1F captured):
  blends 4, 8 or 16 tonal adjustment layers, the way the LUT blend
  blends LUT layers. Each layer is a complete grade applied to the input on
  its own (not chained): contrast and offset, gamma, saturation, then a tint
  that goes from a shadow color to a midtone color by luma and fades out in
  the highlights. The output is the input times its weight plus each layer's
  result times its weight, summed in linear. The weights are per layer, not
  per tonal range. Variants: CS_LUT3DBlend4WithTonalAdjustments 0x5F818C1F,
  CS_LUT3DBlend8WithTonalAdjustments 0x903150B9,
  CS_LUT3DBlend16WithTonalAdjustments 0xD0289D38.
- **CS_LUTSingleColor 0xFEBF493C**: fades a LUT toward a color.

CS_CopyWindFieldToCpuReadableResource 0xE8926056 runs among these passes
but belongs to the wind simulation: it packs the 3D wind field into a
half-size buffer (octahedral direction, speed and boundary counts per
cell).

## Local exposure grid (`exposure/`)

**CS_ComputeLuminanceBilateralGrid 0xDFCB7CEA**, the only shader in the
game's `BilateralGrid` effect. One thread group per 64×64 screen tile.
Each pixel first gets the composite's postfx gradients and, when
enabled, its bloom blend (`BloomTexture`, `post.hlsli`), so the grid
sees the color the composite sees. Its luminance (times exposure, clamped to the
exposure's range) goes into 32 log2 bins between the exposure's minimum and
maximum, split between the two nearest bins. Each bin's pixel weight and
weighted log2 luminance land in one texel of a 3D texture (tile x, tile y,
bin). The composite's local exposure reads this grid.

## Post-FX footage (`footage/`)

The 136 `postfx_footage` blend passes (`0x14172dd60`) composite footage onto
the post-composite frame using 27 Photoshop blend modes across five texture
layouts (`TexSingleRGBA`, `TexArrayRGBA`, `TexSetYYYA`, `TexSetYUVA`, and
`TexSetICtCpA`) plus `EPS_PostFXFootage_Normal_TexSingleRGBA_UseEntityMask`
(`0xB91A6B16`). All variants share `footage/postfx_footage.hlsli`.

In vanilla HDR (`is_hdr != 0`, `white > 1`), the shader scales footage by
`0x141d992d0 * item[+0xb4]` (following the ignored in-game paper-white
slider), applies `invert` (`1 - fg`) after scaling to nits, and runs the
blend on `x / (white + x)` linear Reinhard values in mixed BT.709/BT.2020
and AP1 space. Under RenoDX tone mappers (`RENODX_TONE_MAP_TYPE !=
TONE_MAP_TYPE_VANILLA`), when `is_hdr && white > 1`, the blend runs in
`EncodeForSdrEffects` / `DecodeFromSdrEffects` space (BT.709 at gamma 2.4
with `1.0` at Game Brightness), matching SDR's pivot and curve while
preserving scene HDR highlights and wide gamut (`EncodeSafe`/`DecodeSafe`
stay unclamped in HDR modes and clamp only in `SDR` mode; bounded modes
add back `bg - saturate(bg)`), and guarding divisions against `inf`/`NaN`
in `r11g11b10_float`. `TexSingleRGBA` applies SDR's gamma 2.2 encode;
`TexSetICtCpA` converts linear BT.2020 (`1.0 = 80 nits`, `125.0 = 10000
nits`) directly into BT.709 gamma 2.4 (`1.0 = Game Brightness`) without
depending on the game's paper-white slider. Passes with `white <= 1`
(`r8b = 1` draws such as auxiliary mask/displacement target `0x14765a540`
and `+0xdb30`) stay on the vanilla path. `common.rpf` registers 83
`movies/FFX/*.bk2` clips feeding these passes (police lights/helicopter,
directional combat/taser/near-miss/witness indicators, borescope/equipment
FX, meditation aura, arcade overlays, and light-leak/wipe transitions).

## Post composite (`composite/`)

**PS_Composite** turns the lit scene into the tone-mapped frame. The game
has 12 variants (`Composite`, plus combinations of `NMB`, `Noise`, `DM`
and `MaskedLUTs`). The game picks one from its NMB, grain and masked-LUT
flags, which never select `DM`, and masked LUTs always come with grain
([CPU.md](CPU.md)). That leaves six; the mod replaces them, one file per
variant of `composite.hlsli`:

| Shader | NMB layer | Grain | Masked LUTs |
|---|---|---|---|
| PS_Composite 0xB8B71365 | | | |
| PS_CompositeNMB 0xA3630520 | yes | | |
| PS_CompositeNoise 0x5F2BE434 | | yes | |
| PS_CompositeNMBNoise 0x29A5A2EE | yes | yes | |
| PS_CompositeMaskedLUTs 0x012C303E | | yes | yes |
| PS_CompositeNMBMaskedLUTs 0xE3F2CF40 | yes | yes | yes |

The two `MaskedLUTs` variants run in focus mode.
0xB8B71365 reads its slots from root row 2; the others from the row that
word 10 picks. Its name is inferred ([NAMES.md](NAMES.md)). The vertex
shader passes the exposure as a scale and in EV. In order:

1. the scene, under the NMB layer (premultiplied) in the NMB variants
2. the postfx gradients: two three-point curves, vertical (top, middle,
   bottom) and horizontal (left, center, right), each point moved by an
   exposure value
3. optional bloom (`BloomTexture`) blended toward the bloom pyramid by
   `postfx_intensity_bloom` plus `postfx_vignette_bloom_intensity` times the
   pre-tonemap vignette mask
4. times the frame's scene scale. Its luminance (0.2125, 0.7154, 0.0721)
   feeds the tiling noise, the legacy exposure and the scotopic shift.
5. `Noise`: tiling noise (`postfx_noise`), scaled by luminance
6. optional pre-tonemap vignette tint (`postfx_vignette_*`)
7. the tone map, picked by a flag in the parameters (offset 1296, `.y`,
   driven by `postfx_apply_aces_rec709`, which
   `MODULE_postfx_tonemapping_Base` sets to 1 at every time of day):
   - **LUT path** (always selected):
     1. local exposure from the bilateral grid and a blurred luminance
        texture: contrast below and above mid gray, plus a detail amount
     2. lens flares (`LensFlareTexture`, sampled with a blue-noise jitter),
        then times the exposure
     3. optional contrast around a pivot: `pivot * (x / pivot)^contrast`
     4. optional per-channel 1D curves, extended linearly past their range
     5. the 33³ grading LUT, QuasiLog encoded
     6. optional blends toward more 3D LUTs. `MaskedLUTs` first blends in
        six, each by a channel of two mask textures times the luminance of
        a third, and by its own depth window. Then one by a depth window,
        and one by a depth window times the luminance of a mask texture
        (times what the six masks leave, in `MaskedLUTs`)
     7. the tone-map LUT; the composite writes whatever it holds
   - **Legacy path** (never seen): a per-pixel exposure blended from the
     vertex shader's EV, an exposure image's and the pixel's, a Hable-style
     filmic curve, and later a piecewise sRGB-shaped encode
8. vignette: an ellipse into a 1D ramp, blended toward a color, on
   `x / (white + x)` when white is above 1
9. `Noise`: procedural film grain: eight sine hashes of the moving screen
   position, averaged, then blended in additively, as soft light or as
   overlay
10. scotopic shift (`postfx_scotopic_*`) toward a tint in dark areas, by a
    common scotopic luminance approximation,
    `V = Y (1.33 (1 + (Y + Z) / X) - 1.68)`
11. a screen overlay texture with a perspective-like distortion
12. blue-noise dither; one flag makes it triangular and skips the clamp to
    0..1. Alpha is the frame's luminance.

**PS_LateComposite** 0x17BAEC4E runs steps 8 and 9 again on the frame
behind menus, with the same parameter layout. Its slots, from the row that
word 10 picks: 0 vignette ramp, 64 scene, 128 parameters. It keeps the
scene's alpha.

## Tone-map LUT builders (`tonemap/lut/`)

Compute shaders that bake the game's ACES tone map into a 3D LUT. Their
names say how they differ:

- `ACESWithGamutCompress` runs ACES reference gamut compression first;
  `CES` doesn't.
- `TonemapOnly` writes linear AP1 nits (for HDR). The others write
  display-encoded values (for SDR) and always use the ACES 1.0 splines.
- The shaper is how a texel's coordinates decode to linear BT.709. The post
  shader samples with the QuasiLog shaper, so only the QuasiLog builders
  feed it.

| Shader | Shaper | Gamut compression | Output |
|---|---|---|---|
| CS_BakeCESLUT_QuasiLogShaper 0x2CDD4266 | QuasiLog | | display |
| CS_BakeACESWithGamutCompressLUT_QuasiLogShaper 0xF060605F | QuasiLog | yes | display |
| CS_BakeCESTonemapOnlyLUT_QuasiLogShaper 0xC50CDE8C | QuasiLog | | AP1 nits |
| CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper 0xE73565EE | QuasiLog | yes | AP1 nits |
| CS_BakeCESLUT_LinearShaper 0x534728ED | linear | | display |
| CS_BakeACESWithGamutCompressLUT_LinearShaper 0x573D9AA9 | linear | yes | display |
| CS_BakeCESLUT_LogShaper 0xF2D1B4D1 | log2 | | display |
| CS_BakeACESWithGamutCompressLUT_LogShaper 0x4CC8DA08 | log2 | yes | display |
| CS_BakeCESLUT_PQShaper 0xB0401DBF | PQ | | display |
| CS_BakeACESWithGamutCompressLUT_PQShaper 0x7A1AC402 | PQ | yes | display |

All of them share these steps:

1. the shaper, then BT.709 → AP0, with the optional gamut compression
   done in AP1
2. the RRT's glow and red modifier, then AP1 with the RRT saturation
3. the tone scale: ACES 1.0 (RRT c5 + ODT c9), or for `TonemapOnly` either
   that or the ACES 1.1 SSTS, picked at run time
4. a chroma boost in ICtCp, dark → dim surround and the ODT saturation

The display output then maps black..white → 0..1 (ACES `Y_2_linCV`) and
encodes it, with the encoding picked at run time: BT.1886 power, sRGB
moncurve, scRGB or PQ. The game only uses the BT.1886 power. `TonemapOnly`
multiplies by the output scale instead (1 in HDR).

## Where the modes split

The CPU checks the display output's HDR flag every frame and branches in
four places ([CPU.md](CPU.md)):

1. the tone-map parameters: the HDR or SDR preset, so a different LUT
   builder runs
2. the composite's target: `r11g11b10_float` in HDR,
   `r10g10b10a2_unorm` in SDR
3. the copy after the post passes: a plain copy in HDR, PS_CopyDithering
   when the destination is 8-bit (the SDR back buffer)
4. the frame end: in HDR the UI goes to its own target and two blits
   follow; in SDR the UI draws onto the back buffer

Everything between the composite and that copy runs in both modes on
whatever the composite wrote. In the pause menu that is two blurs, each
blended back onto the composite's output by 0xFBE3A61D: 0xD9090F00, then
0x9857C620 down to 1920×1080, 0x0A005490, 0x5B93247C and 0x17C2F080; then
0x9857C620, 0xD8666CE5, 0x5B93247C and 0xD4BA1C55. Then 0x17BAEC4E
(PS_LateComposite: the composite's vignette and film grain again, with no
clamp) writes a second full-size target. The calibration menu runs the
same shaders down to 240×135; the map menu runs none of them. The weapon
wheel runs the second blur only, then PS_PassthroughCopyWithTonemapping
(0xDAF86E13) and PS_GaussianPyramidAnalysisWithTonemapping (0x30D3D32A)
tone map copies of the frame for the UI's blur shaders: a Reinhard
shoulder on AP1 luminance toward a white value from their buffer, BT.709,
divided by that white and clamped to 0..1, then a power. 0xD9090F00 reads
no textures: it draws gradient noise from a permutation table, the same
value in every channel. 0x0A005490 and 0x17C2F080 take their blur amount
per pixel from a mask in their first slot (its luminance with the
exposure's weights, or its red, clamped to 0..1 and optionally inverted,
at a scaled and offset UV), which fits that noise rather than the frame,
so the blur amount doesn't depend on how the frame is encoded. In photo
mode the blur runs from 1920×1080 down to 480×270 (0x9857C620, 0xD8666CE5,
0x5B93247C, 0xD4BA1C55, then 0xFBE3A61D), and 0x89AD6DD4 and 0xC49B52C3
then pass the frame through a second full-size target and back. Focus
mode, paused, adds a radial chromatic aberration (0x4C8376A2), a radial
blur in two separable passes (0xF231CFAC, 0x537A6B19) and a lens
distortion with chromatic aberration (0x986E0C9A) before the pause menu's
second blur; they only resample and average the frame. A snapshot with no
menu open has no blur: 0xFD181791 (buffer color times vertex color, no
blending) draws onto the composite's target just before and just after the
composite, and the only other passes before the copy are a depth max
downsample (0x72CE4962) and the exposure adaptation (0xBEFB4E0E), neither
of which depends on the mode. A cinematic-camera frame, with its black
bars, runs the same passes.

## Targets in an HDR frame

From a DevKit snapshot of an HDR frame in photo mode at 3840×2160. The
composite reads its inputs through the slot table, so the rows marked
*matched* are tied to its inputs by size and draw order, not by a binding.

| Target | Format | Size | Written by |
|---|---|---|---|
| Scene (*matched*) | `r16g16b16a16_float` | 3840×2160 | 0x2D737CEE, the last full-size pass before the composite |
| Bloom (*matched*) | `r11g11b10_float` | 120×67 down to 15×8, then up to 1920×1080 | 0xC2DE62EA down, 0x35F2C36C up with alpha blending |
| Exposure (*matched*) | `r32g32b32a32_float` | 1×1 | a pass right after the bloom downsamples |
| Luminance for local exposure (*matched*) | `r16_float` | 480×270 | 0x53057C51 (with an `r11g11b10_float` color target), then a blur between two targets (0x51481020, 0xD6DFFC51, 0x55E2C2D0) |
| Mip chain, use unknown | `r11g11b10_float`, 8 mips | 960×540 | 0xA3EFD9BA |
| Composite output | `r11g11b10_float` | 3840×2160 | the composite, then the blur behind menus |
| Blur behind menus | `r11g11b10_float` | 1920×1080 to 480×270 | see above |
| Game target | `r11g11b10_float` | 3840×2160 | 0x6AAA06F4, then the calibration pages and the UI blit |
| UI target | `r8g8b8a8_unorm` | 3840×2160 | 0xEA350444 clears it, then the UI |
| Output | `r10g10b10a2_unorm` | 3840×2160 | 0xB6E64585; the emulator copies it to its swap chain |

Compute shaders write the LUTs and the local exposure grid through the slot
table, so the snapshot doesn't show their formats. Their creation code
([CPU.md](CPU.md)) gives these:

| Texture | Format | Size | Certainty |
|---|---|---|---|
| Tone-map LUT, from either LUT builder | `r16g16b16a16_float` | 64³ | proven: created as the global the LUT builders' dispatch reads |
| Main grading LUT (`postfx_lut` `+0x9ec8`) | `r16g16b16a16_float` | 33³ | proven (`0x145c3fff0` / `0x140123110`) |
| Three HDR-only custom LUTs (`+0x99e8` `BakeColorLUT`, `+0x9b88` `BakeHDRColorLUT`, `+0x9d28` `BakeHDRUIColorLUT`) | `r10g10b10a2_unorm`, `r16g16b16a16_unorm`, `r10g10b10a2_unorm` | 32³, 64³, 32³ | proven by technique hash in `0x145c3fff0` |
| A 3D texture that fits the local exposure grid | `r16g16_float` | from the screen size | not proven |

Not found: the outputs of the grading passes (identity, white balance,
tonal, LUT blend), the NMB layer, the blend image and masks, the depth and
mask LUTs, and the noise, grain, overlay and vignette textures. The last
four are probably loaded from the game's files rather than created in code.

## HDR path

- **CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper 0xE73565EE**
  bakes the tone-map LUT.
- **The composite** (`composite/`) writes `r11g11b10_float`, linear AP1
  nits.
- **PS_Copy 0x6AAA06F4** (not in the mod) copies the frame to the game target
  (`r11g11b10_float`) that the calibration pages, the UI blit and the
  output pass use.
- **Calibration pages** draw onto the game target with alpha blending: a
  tinted backdrop (0xFD181791: a buffer color times the vertex color), then
  the page's image ([Calibration menu](#calibration-menu)).
- **UI**: 0xEA350444 clears an `r8g8b8a8_unorm` UI target, and the UI
  sprites draw into it with premultiplied alpha.
- **PS_BlitUISDRToBackbuffer 0x6CE09AF2** (`ui/`): blends the UI target onto
  the game target. It decodes the UI (sRGB or gamma 2.2), converts it to AP1
  and applies the inverse of the output pass's brightness mapping, so the UI
  comes out at its own brightness.
- **PS_BlitHDRACES 0xB6E64585** (`output/`) reads the game target:
  1. brightness mapping: `pivot + output_scale * (input_scale * x - pivot)`.
     The game sets the pivot to the black level, the input scale to 1 and
     the output scale to the paper-white ratio, so paper white scales the
     tone-mapped frame and moves its peak.
  2. a highlight shoulder on AP1 luminance from 0.9 × peak, strength 0.5
  3. AP1 → XYZ, D60 → D65, XYZ → BT.2020
  4. PQ encode, then dither
  5. writes `r10g10b10a2_unorm`. The emulator copies it to its swap chain
     after ReShade's overlay; that copy isn't the game's.
- **PS_BlitHDRGameScreenshotToSRGB 0x97225C33** (`output/`) runs when taking
  an in-game screenshot in HDR:
  1. the same brightness mapping as the output pass
  2. a highlight shoulder on AP1 luminance toward paper white (from 0.9 ×
     paper white, strength 0.5)
  3. unadapted AP1 → XYZ (D60) → BT.709 (no D60 → D65 adaptation)
  4. divides by paper white, clamps to 0..1, and encodes with gamma 2.2

## SDR path

0x6AAA06F4, 0x6CE09AF2 and 0xB6E64585 don't run.

- **CS_BakeACESWithGamutCompressLUT_QuasiLogShaper 0xF060605F** bakes the
  tone-map LUT. The chroma boost reads the 48-nit cinema range as 100 nits.
  The tone curve is always the ACES 1.0 48-nit ODT, and the encode is a pure
  power with the brightness slider's gamma (2.4 at the default 15).
- **The composite** (`composite/`) writes `r10g10b10a2_unorm`,
  display-encoded.
- **PS_CopyDithering 0xC3272533** (not in the mod): adds 64×64
  blue-noise dither (amplitude from its buffer) and writes the
  `r8g8b8a8_unorm` back buffer.
- **UI blur**: PS_PassthroughCopy (0x16FA09EF, a plain copy) copies the
  display-encoded frame to a 1920×1088 `r10g10b10a2_unorm` target, and
  0x5B93247C and 0xD4BA1C55 build the pyramid that the UI's blur shaders
  read (the minimap's 0x37857826, for one). HDR runs the tone-mapping pair
  instead.
- **UI**: 0xEA350444 clears an `r8g8b8a8_unorm` UI target and the UI
  sprites draw into it, as in HDR. 0x72F3CBB3 multiplies it by the vertex
  color and blends it onto the back buffer with premultiplied alpha, so
  see-through UI blends with the display-encoded frame; in HDR it blends
  in linear. The emulator then copies the back buffer to its swap chain,
  after ReShade's overlay.

## Game settings

[SETTINGS.md](SETTINGS.md) has what the display settings do: SDR's fixed
tone map and brightness gamma, and in HDR the black level and peak (the
SSTS's minimum and maximum) and paper white (an exposure shift of the SSTS
input and a scale in the output pass).

## Mod

`addon.cpp` replaces every shader in this folder and binds the settings to
`b0, space50`. Every shader includes them through `common.hlsli`.

The mod runs with the game in HDR.

| Setting | Use |
|---|---|
| Tone Mapper | Vanilla, RenoDX (Vanilla+), RenoDX (PhotopicDRT), RenoDX (PsychoV-37), SDR; defaults to RenoDX (PhotopicDRT) |
| Gamut Target | Auto (EDID), DCI-P3, BT.2020; defaults to Auto (EDID) from `DXGI_OUTPUT_DESC1` display primaries (clamped to BT.2020, with BT.2020 fallback; `gamut_to_xyz` precomputed on CPU). PhotopicDRT only |
| Peak Brightness | Display peak in nits; defaults to the detected peak, 1000 if none. Not used by Vanilla and SDR |
| Game Brightness | Paper white in nits; in SDR, the display's white. Not used by Vanilla |
| UI Brightness | UI white in nits. Not used by Vanilla |
| Exposure | Scales the scene's brightness before tone mapping in all tone mappers |
| Highlights | Brightens or darkens highlights above mid gray (default 50). PhotopicDRT and PsychoV |
| Shadows | Brightens or darkens shadows below mid gray (default 50; higher brightens). PhotopicDRT and PsychoV |
| Contrast | Raises or lowers contrast around mid gray (default 50). PhotopicDRT and PsychoV |
| Saturation | Adds or removes color everywhere (default 50). PhotopicDRT and PsychoV |
| Blowout | Highlight blowout (default 0): attenuates `M16^(1/3)` opponent chroma by the analytic highlight-shoulder compression (`1 - blowout * dot(YF_AXIS_WEIGHTS, highlight_compression)`) while keeping target-peak `Yf`. PhotopicDRT only |
| Flare | Deep-black veiling-glare flare (default 0, `0..1`): glides a `+1` stop/stop toe up from deep black (`pivot = 3 - 2*log2(flare)`) with zero bleed at mid gray and above. PhotopicDRT only |
| Scene Grading | Strength of the game's pre-tonemap contrast, 1D curves, and grading LUTs (main, depth, and masked LUT blends), blended toward the ungraded color in linear |
| Scotopic Shift | Strength of the dark-area scotopic blue shift |
| Shadow Contrast | Strength of local exposure shadow contrast (`postfx_local_exposure_sh_contrast`), modulated toward neutral `1.0` when local exposure is enabled |
| Highlight Contrast | Strength of local exposure highlight contrast (`postfx_local_exposure_hl_contrast`), modulated toward neutral `1.0` when local exposure is enabled |
| Detail Contrast | Strength of local exposure detail contrast (`postfx_local_exposure_dt_contrast`), modulated toward neutral `1.0` when local exposure is enabled |
| Bloom | Strength of the game's bloom (`BloomTexture`, in both the composite and local exposure grid) |
| Lens Flares | Strength of the game's lens flares and star glare (`LensFlareTexture`) |
| Dynamic Gradient | Strength of the game's directional vertical and horizontal postfx gradients (`POSTFX_DynamicGradient_*`, in both the composite and local exposure grid) |
| Vignette | Strength of the game's pre- and post-tonemap vignettes (including vignette bloom) |

Preset Off resets `Tone Mapper` to `Vanilla`, `Exposure` to `1.00`, and all
strength sliders to `100%` so the output matches the unmodded game.

Every tone mapper but Vanilla replaces the game's HDR tone map and keeps
the frame linear between passes, which the float targets hold more finely
than encoded values:

1. The HDR tone-map LUT builders and the calibration page
   (`ToneMapForOutput` in `tonemap/tonemap.hlsli`) write linear AP1 nits
   with white at Game Brightness. SDR runs the game's SDR tone map (RRT,
   48-nit ODT, dark → dim surround, ODT saturation, chroma boost around
   4.8 nits); Vanilla+ runs the same steps with its own curve. PhotopicDRT
   and PsychoV skip the ACES gamut compression, the RRT, dark → dim surround
   and the ODT saturation, and keep the chroma boost (below). Exposure
   scales the scene first in all tone mappers.
2. The composite runs its last effects (vignette, film grain, scotopic shift,
   overlay) on BT.709 at gamma 2.4 with 1 at Game Brightness, as SDR does,
   then returns to linear AP1 nits before the dither. These effects use
   SDR's values where the game sets them by mode: no `x / (white + x)`
   compression for the vignette and grain, and SDR's grain strength. The
   soft-light grain keeps the sign of channels outside BT.709, where the
   game's square root gives NaN.
   PS_LateComposite, which runs the vignette and grain again after the blur
   behind menus, does the same. The 136 `postfx_footage` blend passes
   (`footage/`) also run in `EncodeForSdrEffects` / `DecodeFromSdrEffects`
   space when `is_hdr && white > 1`, keeping SDR blend pivots and
   Game Brightness scaling while preserving scene HDR highlights and wide
   gamut and guarding zero denominators. The blur runs on the linear frame,
   as in the game's HDR.
3. The UI blur's copies of the frame (PS_PassthroughCopyWithTonemapping,
   PS_GaussianPyramidAnalysisWithTonemapping, behind the weapon wheel)
   skip the game's grade and shoulder and clip the frame at Game
   Brightness, then encode it with the game's power. SDR copies its
   display-encoded frame unchanged.
4. The UI blit scales the UI to UI Brightness. The GPU blends it onto the
   linear frame with the game's alpha power, so see-through UI blends in
   linear, as in the game's HDR. SDR blends it with the display-encoded
   frame; matching that would need the frame gamma-encoded in its
   `r11g11b10_float` target or the UI target bound for the output pass.
5. The output pass encodes BT.2020 PQ without the brightness mapping and
   the shoulder.
6. The HDR screenshot blit skips the brightness mapping, normalizes to Game
   Brightness, applies a per-channel C-infinity roll-off
   (`renodx::tonemap::CInfinityRollOff` at strength 1.5, anchored at the tone
   mappers' display mid gray, mapping Peak Brightness / Game Brightness to 1)
   in each tone mapper's working space (AP1 for Vanilla+, CAM16 M16 for
   PhotopicDRT, Stockman-CVRL LMS for PsychoV; skipped in SDR), adapts D60 → D65 to
   BT.709, and encodes with gamma 2.2.

**SDR** shows the game's SDR image as a gamma 2.4 display with white at
Game Brightness would, apart from see-through UI. Its tone map clips to
BT.709 as SDR's display encode does, and the composite clamps to 0..1
before its effects return to linear, as SDR's unorm target does. A gamma
2.4 encode and decode cancel, so the SDR brightness slider's gamma isn't
used.

**Vanilla+** (`tonemap/vanilla_plus.hlsli`) is the SDR tone map without its
black crush and with its top at Peak Brightness:

- Shadows follow SDR down to -4.5 stops, then keep SDR's slope there (1.726
  in log-log) and ease onto 0.0001 nits after the dark → dim surround power.
  SDR subtracts its 0.02-nit black, which takes it to 0 by -6.5 stops.
- The peak sits at the stop stock ACES 1.1 gives it (48 to 10000 nits over
  6.5 to 18 stops), capped at the tone-map LUT's input top (+8.14 stops) so
  the peak is reached. The cap applies past about 2.1 times Game Brightness.
- The high coefficients are rebuilt the way ACES 1.0 builds its tables: end
  pairs from mid gray (SDR's contrast) and the top, SDR's shape between. When
  capped, the top keeps the slope the uncapped curve has at the LUT top, so
  upper midtones rise with peak about as in ACES; otherwise it flattens into
  the peak. If SDR's shape can't keep its mid-gray contrast in the stops
  available, it blends toward a straight ramp.

**PhotopicDRT** (`tonemap/photopic_drt.hlsli`, standalone with no
includes) exposes `ApplyBT709`, `ApplyBT2020`, and `ApplyAP1` (overloaded for
both `Config` and `PreparedConfig`, diffuse-white-relative input and output;
GTA VI precomputes `gamut_to_xyz` on CPU and calls
`PrepareConfig` + `ApplyAP1`) in place of the RRT and tone scale; GTA VI's
defaults and config setup live in `tonemap/tonemap.hlsli`:

- `Yf`-preserving `M16 >= 0` input sanitization zeroes non-positive `Yf`
  luminance and projects positive-`Yf` negative-M16 inputs onto `M16 >= 0` at
  constant `Yf` (BT.709, DCI-P3, BT.2020, AP1, and the CIE 1931 spectral locus
  sit strictly inside `M16 >= 0`, so 0% are touched), followed by an early-out
  returning `peak * D65_XYZ` when all channels reach `clip_stops` before
  `ApplyHighlightShoulder`.
- Per-channel CIE CAM16 `M16` Unified Log-Normal `C∞` anchored bounded midtone
  contrast (`c_h = highlights`, relaxing smoothly toward `1.0` above mid gray)
  and linear-headroom highlight shoulder (`u = exp2(graded_stops) - 1`,
  `LogNormalRampFromMean` + `ApplyHighlightShoulder`, zero cross-anchor bleed
  between shadows, mid gray, highlights, and peak; reaching the peak at the
  tone-map LUT's input top, +8.14 stops, and stretching smoothly upward when
  `white_clip` maps below `peak`) for smooth per-channel highlight skew, consistent
  cross-peak midtone/diffuse-white brightness, and cusp-aware highlight
  desaturation, followed by saturation (`0.87` default, hand-tuned to roughly
  match Vanilla+ and scaled by user Saturation and relative ODT saturation)
  applied in `M16^(1/3)` around Stockman–Sharpe 2° `V*(λ)`
  luminance (`Yf`).
  When Blowout > 0, `M16^(1/3)` opponent chroma is attenuated by the analytic
  highlight-shoulder compression
  (`1 - blowout * dot(YF_AXIS_WEIGHTS, highlight_compression)`) while keeping
  target-peak `Yf`.
- Unified 6-face `Yf`-preserving cube-root gamut compression into an arbitrary
  D65 target gamut (`config.gamut_to_xyz`, with `gamut::BT709`,
  `gamut::DCI_P3`, `gamut::BT2020`, and `gamut::FromPrimaries`) decoupling the
  `q = 32` corner-smoothed hull from the asymmetric `p = 16` in-gamut /
  `p = 8` out-of-gamut thresholdless roll-off (precomputed cubic polynomial,
  2nd-order face seed, and 3-iteration safeguarded Newton on
  `sqrt(||face_distance||_32) = 1` with `s < 3` skip for Newton, roll-off, and
  deferred cubic `d3` work), followed by zero-trig Dim-surround (`L_A = 20 cd/m²`,
  100-nit reference matching ACES 2.0) Hellwig, Stolitzka & Fairchild (2022)
  CAM16-HK luminance compensation (`EvalHellwig2022JHK` +
  `ComputeHKLuminanceRatio`, Chebyshev 4-harmonic `e_t` and 2-harmonic `f(h)`
  with 1-step local-exponent inversion, headroom-capped to `peak` behind a
  `max_rgb < peak * 0.9999` branch guard) and `[0, peak]` clamp.
  PhotopicDRT skips the game's luminance-only mode.

Its defaults start from SDR's mid gray and slope:

- Mid gray at SDR's value and slope (`1.5565` in log-log), carrying the
  dark → dim surround power.
- `shadows = 0.92` (scaled by `Shadows`) and
  `white_clip = quasilog::Decode(1.0).x` (`50.80` linear); `highlights`
  (`1.0`, scaled by `Highlights`) and `highlight_rolloff`
  (`1.35`) use `CreateConfig()`'s defaults (which also defaults to
  `white_clip = 100.0`).
- Grading ramp constants `GRADE_PIVOT_STOPS = 1.5` and `GRADE_SIGMA = 0.65`.
- Saturation defaults to `0.87` (hand-tuned to roughly match Vanilla+ in
  `M16^(1/3)`), scaled proportionally when `PARAM_ODT_SATURATION` differs
  from stock `0.93`.

**PsychoV** (`tonemap/psychov.hlsli`) runs the original PsychoV Test37
(`tonemap/psychov/test37.hlsli` and `tonemap/psychov/radial37.hlsli`, unmodified
apart from include paths) on the scene in BT.709, in place of the RRT and the
tone scale:

- Neutral `0.18` in / `0.18` out anchors (`QUASI_LOG_GRAY`), solving
  `exposure` and `cone_response_exponent` analytically from `pv.peak` and
  `surround_gamma` so scene `0.18` matches SDR's surround-adjusted mid gray
  (`pow(MID_Y / SDR_WHITE, surround_gamma)`) and log-slope
  (`1.5565 * surround_gamma`).
- Uses Test37's native `highlights`, `shadows`, `contrast`, and `purity_scale`
  (`Saturation`, `0.90` default hand-tuned to roughly match Vanilla+,
  scaled proportionally by `PARAM_ODT_SATURATION / 0.93`) sliders (with
  `Exposure` and `Peak Brightness`); `Blowout`, `Flare`, and `Gamut Target`
  are PhotopicDRT only.
- Uses Test37's default folded Log 1-Step (`C0 SafeQuad`) gamut fit to BT.2020
  (`gamut_smoothness = 2`).

## Calibration menu

The HDR calibration menu has a page per setting, each with its own shader,
drawn onto the game target over a tinted backdrop (0xFD181791):

- **PS_BlitHDRPaperwhiteCalibration 0xB2ED20D8** (`tonemap/`): tone maps the
  paper-white image with the `TonemapOnly` path, to linear AP1 nits for the
  output pass. Its parameters come from the menu's current slider values.
- **PS_BlitHDRBlackLevelCalibration 0x7730C892** (not in the mod; named
  from the shader dump by 4 of its 5 literals): no tone map or PQ math (0
  log/exp/rcp ops in RDNA2 ISA). The CPU PQ-encodes its slider values
  (`0x142912cd0`), and the shader writes fixed gray levels in 8×8 cells
  with a logo from two textures and 0.25 near the edges.
- **PS_BlitHDRPeakBrightnessCalibration** and **PS_BlitCalibration** share
  its source file and aren't in the mod; Peak Brightness also blits CPU
  PQ-encoded patterns with no tone-curve ops.

## Not seen running

- **CS_BakeColorLUT_Custom 0xB704A582**: builds a BT.709 LUT from PQ
  BT.2020 input with a curve on max(RGB).
- **CS_BakeHDRColorLUT_Custom 0x34B8CBD0**: a QuasiLog-input LUT builder
  that uses PQ and ICtCp; bound by `ImBlitBind` for `im` passes 3–5, but
  neither `PS_BlitHDRACES` nor `PS_BlitUISDRToBackbuffer` samples a 3D LUT.
- **PS_ScriptImageCapture 0xB5E13126** (`postfx` pass 31): piecewise
  sRGB/gamma curve from `hdr[0x2c..0x3b]` with no brightness mapping or
  AP1 matrix.
- **PS_BinkHDR** / **PS_BinkHDRNoAlpha** and **LuminanceFromHDRBinkCS
  0xA89A1D53**: decode PQ video frames (scaled by `125 = 10000 / 80`) and
  gather luminance statistics with atomics.
- **postfx_footage** (136 blend shaders replaced under `footage/`, plus
  unmodified displacement pass `PS_PostFXFootage_Displace_TexSetICtCpA`
  0xF4C83C48), **PS_AIFComposite*** (8 `AnimImgFilter` variants), and
  **PS_UIColorLUT** (`postfx` pass 30, 0x22273B75).
- Spline curve bakers: CS_BakeLUT_2DBezier_2Segment_LinearShaper 0x9622FE76,
  _2Segment_LogShaper 0x06870112, _3Segment_LinearShaper 0x440E9EC6,
  _3Segment_LogShaper 0x3186CC38, _4Segment_LinearShaper 0xE03110C2,
  _4Segment_LogShaper 0xD09D4200.
- The linear, log2 and PQ-shaper LUT builders: their consumers are unknown.
- The LUT blend and tonal adjustment variants other than 0x5652C604 and
  0x5F818C1F, and 0xFEBF493C.

## Verification

Each shader below was run next to the game's original in a D3D12 WARP
harness over randomized and realistic parameters, and the outputs
compared:

- LUT blend, neutral, fade and HDR UI color LUT: equal.
- LUT builders: the QuasiLog builders match texel (0, 0, 0), scene black
  (0.0001 in SSTS, 0.0012438 in C9-1000). The two QuasiLog tonemap-only
  builders (0xE73565EE and 0xC50CDE8C) pass all 5 configs with 0 texels over
  threshold; the display-output builders match at scene black with small
  rounding differences in chroma/xyY configs.
- 0x0D09EFF1: shadows (`r = 0`) are skipped when their weight is 0,
  matching the game's RDNA2 `v_mul_legacy_f32` (`0 * NaN = 0`), while
  midtones and highlights keep the game's IEEE `FMad` behavior in all modes.
  Over all 16 combinations of auto mode, tonal ranges, linear and log color
  grading (including negative offsets), outputs agree within 6e-4 in
  QuasiLog codes (float32 cancellation in extreme saturated white-balance
  texels).
- Tonal adjustments blend: equal, except that negative parameters near
  the black point differ by rounding in a few texels.
- The local exposure grid: bit-exact over 12 random parameter sets, run on
  the GPU (the game's shader needs 32-lane waves, which WARP lacks).
- SDR tone mapper, checked while it still wrote the encoded image: the HDR
  builders in SDR mode against the game's SDR builders agree within 1e-4.
  With the chroma boost on, a few dark texels differ by up to 0.007, the
  same kind of difference the Vanilla builders show there.
- Vanilla+: its tone scale on WARP matches a model of the construction
  within 2.1e-6. Over paper white 50 to 500 and peak 200 to 10000 nits, the
  model's slope only falls above mid gray and doesn't jump at mid gray or
  the toe.
- PhotopicDRT: float32 audit across `235,000+` adversarial cases (negative-M16
  sanitization, extreme `PrepareConfig` parameter combinations, 180,000 Stage 2
  rays across BT.709, DCI-P3, and BT.2020 targets, and 50,000 OOG Stage 3 H–K
  rays) gives 0 NaNs and 0 Infs, 0 missed rays with the `s < 3` skip,
  anchor preservation within 5.2e-8, zero cross-anchor bleed, exact peak reach
  at `white_clip` (including clip-below-peak stretch), and `~0.5%` worst-case Hellwig
  2022 Dim-surround H–K boost variance across 80–1000 nits diffuse white; standalone
  `photopic_drt.hlsli` compiles warning-free (`/WX` / `-WX`) under FXC
  (`ps_5_0`), DXC (`ps_6_0`, `ps_6_6`), and SPIR-V (`-spirv -DVULKAN`).
- PsychoV: runs unmodified original Test37 (`tonemap/psychov/test37.hlsli` and
  `radial37.hlsli`, include paths only), with neutral `0.18` / `0.18` anchors,
  analytically solved `exposure` and `cone_response_exponent` matching SDR's
  surround-adjusted mid gray and `1.5565 * surround_gamma` log-slope at scene
  `0.18` across peaks, and BT.2020 gamut fit.
- The composites and the late composite: bit-exact on WARP, each over 64
  random sets of textures, LUTs and parameters that toggle every branch;
  where the game's soft-light grain gives NaN, Vanilla does too. On a GPU,
  one channel of one pixel in one set differed by 1e-4 for the NMB
  variants, where the driver compiles the two shaders differently; the
  game's shader against itself matches. The composite's grading-LUT
  constants are the game's literals: a last-bit difference moves the LUT's
  filtering.
- Post-FX footage (136 shaders under `footage/`): on D3D12 WARP against
  each original, Preset Off matches across all 136 shaders × 6 configs
  (plus Hable on all 27 `TexSetICtCpA`; worst relative error `0.00216` in
  `Saturation_TexSetICtCpA` at 4000 nits, `white = 1`, from
  `InvertReinhard` amplifying 0.5-ULP near `y -> 1`), all 5 `Dissolve`
  shaders match bit-for-bit, 0 `alpha == 0` discard mismatches, 0
  `NaN`/`Inf` in `PhotopicDRT` and `SDR` modes up to 4000 nits /
  wide-gamut AP1, `TexSetICtCpA` is invariant to the game's paper-white
  slider under `PhotopicDRT`, and `TONE_MAP_TYPE_SDR` agrees within `1e-3`
  of the original SDR path (except `ColorBurn` at `fg == 0`, which
  intentionally clamps the blend to `0` before alpha-blending instead of
  vanilla's `-inf`).
- The UI blur's copies: bit-exact on WARP over 64 random sets each, with
  the game's literal AP1 -> XYZ -> BT.709 matrices; renodx::color's differ
  in the last place.
- The HDR game screenshot blit (0x97225C33): bit-exact on WARP in Vanilla
  over 32 random sets (including negative, zero and high-nit inputs;
  524288/524288 channels, max abs 0). At 1000/203, Vanilla+ (AP1),
  PhotopicDRT (CAM16 M16) and PsychoV (Stockman-CVRL LMS) leave mid gray untouched
  (0.357534), keep AP1 grays neutral on the C-infinity roll-off (0.706273 at
  half white, 0.840122 at 0.9× white, 0.860242 at white, 1.0 at peak) with
  no NaN, and match their per-space analytical curves on chromatic
  highlights; SDR skips the roll-off (0.729740 at half white, 0.953238 at
  0.9× white, 1.0 at white).

The calibration page, the UI blit and the output pass were not run in a
harness; their root-constant reads compile to the same loads as the game's.
Renames and formatting were checked by comparing the compiled bytecode
before and after.

To check the mod:

1. Build the `gta6` target, which writes `renodx-gta6.addon64`.
2. Put it next to the game's exe with ReShade's add-on build.
3. In game, turn HDR on, open the RenoDX settings and check that with
   Vanilla (or Preset Off, all sliders at default) the image and the HDR
   calibration menu look the same as without the mod.
4. Pick SDR and compare with the game's SDR output (HDR off) on a gamma
   2.4 display, at a paused scene with UI on screen.
5. Pick Vanilla+ and check that it looks like SDR around mid gray, with
   highlights up to Peak Brightness.
6. Pick PhotopicDRT and PsychoV and check that each looks close to Vanilla+,
   and that each grading, local exposure and effect slider changes the
   image.
