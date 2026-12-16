# Grand Theft Auto VI

How the game turns the scene into the final image in HDR and in SDR, and
what the mod replaces. Shader hashes are the PC build's. Every pass in the
chart was seen in a DevKit snapshot.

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
  subgraph shared["Every frame, both modes: color LUTs and local exposure, in capture order"]
    direction TB
    cc("<div style='width:1560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xC76F92F5</b> &nbsp;HDR UI color LUT<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_BakeHDRUIColorLUT_Custom</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>levels (input black, white, gamma), lift, gain, output gamma<br/>contrast around a pivot, HSV hue, saturation, value</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D LUT over 0..1 input</td></tr></table></div>")
    wb("<div style='width:1560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x0D09EFF1</b> &nbsp;white balance, then linear and log corrections<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DBakeColorGradingAdjustments</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>white balance: temperature and tint (or the measured temperature, a 2D texture) to a reference white; mired and zone options<br/>linear correction per zone: saturation, contrast around a pivot, offset, gamma, gain<br/>log correction: saturation, offset, exposure, then contrast and gamma on log codes</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D log LUT</td></tr></table></div>")
    combine("<div style='width:1560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x5652C604</b> &nbsp;LUT combine<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DBlend4WithBaseLayer</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>base 3D LUT<br/>4 look 3D LUTs, each with a scale and bias for its size<br/>a weight for each look and for the input</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D log LUT: weighted sum in linear</td></tr></table></div>")
    neutral("<div style='width:1560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x91FC850B</b> &nbsp;neutral LUTs, 7 dispatches<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DIdentity</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>LUT size</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>identity 3D log LUTs</td></tr></table></div>")
    tonal("<div style='width:1560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x5F818C1F</b> &nbsp;tonal adjustments blend<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_LUT3DBlend4WithTonalAdjustments</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>4 adjustment sets, each applied to the input on its own: contrast, offset, gamma, saturation, then a shadow-to-midtone tint that fades out in the highlights<br/>a weight for each set and for the input</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D log LUT: weighted sum in linear</td></tr></table></div>")
    histogram("<div style='width:1560px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xDFCB7CEA</b> &nbsp;local exposure grid<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_ComputeLuminanceBilateralGrid</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>scene color, with the post shader's screen-position tint and masked blend<br/>times exposure, binned between the exposure's min and max</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D texture: 32 log-luminance bins per 64×64 tile</td></tr></table></div>")
    cc --> wb --> combine --> neutral --> tonal --> histogram
  end

  mode{"output mode"}
  shared --> mode

  subgraph hdr["HDR"]
    direction TB
    hdr_builder("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xE73565EE</b> &nbsp;tone-map LUT builder, on settings change<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>QuasiLog → BT.709 → AP0, gamut compression<br/>RRT glow, red modifier and saturation<br/>ACES 1.1 SSTS from black level to peak, mid grey from paper white<br/>chroma boost, ODT saturation</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D LUT: QuasiLog input → linear AP1 nits</td></tr></table></div>")
    hdr_post("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xA3630520</b> &nbsp;post: grading, tone-map LUT, effects<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_CompositeNMB</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>scene<br/>local exposure: bilateral grid, blurred luminance<br/>bloom, times exposure<br/>contrast, 1D curves<br/>grading LUT, two optional LUT blends<br/>tone-map LUT<br/>vignette, night shift, overlay, dither</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r11g11b10_float<br/>linear AP1 nits</td></tr></table></div>")
    copy("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x6AAA06F4</b> &nbsp;copy<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>r11g11b10_float</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r11g11b10_float</td></tr></table></div>")
    calibration("<div style='width:520px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xB2ED20D8</b> &nbsp;HDR calibration menu image<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_BlitHDRPaperwhiteCalibration</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>paper-white image<br/>tone map with the calibration menu's slider values</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>linear AP1</td></tr></table></div>")
    hdr_ui("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0x6CE09AF2</b> &nbsp;UI blit<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_BlitUISDRToBackbuffer</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>SDR UI texture, decoded as sRGB or gamma 2.2, to AP1<br/>inverse brightness mapping: paper white, black level<br/>dither noise</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>AP1, premultiplied blend onto the copy,<br/>through the output pass's inverse</td></tr></table></div>")
    output("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xB6E64585</b> &nbsp;brightness, shoulder, BT.2020, PQ<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_BlitHDRACES</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>r11g11b10_float, linear AP1<br/>brightness mapping: paper-white ratio around the black level<br/>highlight shoulder to the peak<br/>BT.2020, PQ encode, dither noise</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r10g10b10a2_unorm<br/>BT.2020 PQ</td></tr></table></div>")
    hdr_swap[/"<div style='width:640px;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b>Swap chain</b>: r10g10b10a2_unorm, BT.2020 PQ</div>"/]
    hdr_builder --> hdr_post --> copy --> hdr_ui --> output -- copy --> hdr_swap
    copy -. HDR calibration menu .-> calibration -.-> hdr_ui
  end

  subgraph sdr["SDR"]
    direction TB
    sdr_builder("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xF060605F</b> &nbsp;tone-map LUT builder, on settings change<span style='float:right;background:#0f3b36;color:#5eead4;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>compute</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>CS_BakeACESWithGamutCompressLUT_QuasiLogShaper</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>QuasiLog → BT.709 → AP0, gamut compression<br/>RRT glow, red modifier and saturation<br/>fixed ACES 1.0 RRT + 48-nit ODT<br/>chroma boost, dim surround, ODT saturation<br/>power encode, gamma from the brightness slider</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>3D LUT: QuasiLog input → display-encoded</td></tr></table></div>")
    sdr_post("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xA3630520</b> &nbsp;post: grading, tone-map LUT, effects<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_CompositeNMB</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>scene<br/>local exposure: bilateral grid, blurred luminance<br/>bloom, times exposure<br/>contrast, 1D curves<br/>grading LUT, two optional LUT blends<br/>tone-map LUT<br/>vignette, night shift, overlay, dither</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r10g10b10a2_unorm<br/>display-encoded</td></tr></table></div>")
    dither("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>0xC3272533</b> &nbsp;blue-noise dither<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><br/><span style='font-family:Consolas,ui-monospace,monospace;font-size:15px;color:#8b949e'>PS_CopyDithering</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>r10g10b10a2_unorm<br/>64×64 blue noise</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>r8g8b8a8_unorm back buffer</td></tr></table></div>")
    sdr_ui("<div style='width:700px;text-align:left;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b style='font-family:Consolas,ui-monospace,monospace'>UI</b> &nbsp;sprites, e.g. 0x72F3CBB3<span style='float:right;background:#262350;color:#a5b4fc;border-radius:999px;padding:1px 9px;font-size:13px;font-weight:600'>pixel</span><hr style='border:0;border-top:1px solid #26405f;margin:7px 0 6px'/><table style='width:100%;border-collapse:collapse;table-layout:fixed'><tr><td style='vertical-align:top;width:63%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>IN</span><br/>UI textures</td><td style='vertical-align:top;width:37%;padding:0 12px 0 0'><span style='color:#8b949e;font-size:14px;letter-spacing:0.06em'>OUT</span><br/>premultiplied blend<br/>onto the back buffer</td></tr></table></div>")
    sdr_swap[/"<div style='width:640px;font-family:Segoe UI,system-ui,sans-serif;color:#e6edf3;font-size:18px;line-height:1.45;white-space:normal'><b>Swap chain</b>: r8g8b8a8_unorm, gamma 2.4 power by default</div>"/]
    sdr_builder --> sdr_post --> dither --> sdr_ui -- copy --> sdr_swap
  end

  mode --> hdr_builder
  mode --> sdr_builder

  class cc,wb,combine,neutral,tonal,histogram,hdr_post,copy,hdr_ui,output,sdr_post,dither,sdr_ui pass
  class hdr_builder,sdr_builder,calibration rare
  class hdr_swap,sdr_swap target
  class mode decision
  class shared,hdr,sdr panel
```

Each box is one shader pass: hash and job, with the shader stage on the
right, then what it reads and writes. Dashed boxes don't run every frame:
the tone-map LUT builders run when the settings change, and the calibration
pass only in the HDR calibration menu. The post shader applies its effects
(vignette, night shift, overlay, dither) after the tone-map LUT, so in SDR
they work on display-encoded values and in HDR on linear nits. The bindless heap hides which grading pass
reads which LUT. The grading passes and the HDR path come from one HDR
snapshot; the SDR path comes from photo mode and the menus.

## Files

Shader files are named `Name_0xHASH`: the game's name for the shader,
then the PC build's hash. The names come from the game's shader archive,
which holds Xbox Series machine code; the PC build runs translations of
it, so its hashes differ. [NAMES.md](NAMES.md) has how each runtime shader
was matched to its archived program. 0x6AAA06F4 (copy) and the UI sprite
shaders have too little code to match and have no names.

Variants of one shader share a header and set its options with defines,
one file per variant.

| Path | Contents |
|---|---|
| `addon.cpp` | The add-on: settings, display peak detection, shader replacement |
| `shared.h` | The settings struct, its constant buffer (`b0, space50`) and `RENODX_*` macros |
| `common.hlsli` | Included by every shader: `shared.h`, the game's root constants and sampler, and bindless access (slot table, parameter buffers, descriptors) |
| `color.hlsli` | Color matrices the game uses: the ACES D65 → D60 adaptation, ICtCp, BT.709 → AP0 |
| `display.hlsli` | The ODT's last steps: display primaries and the display encoding |
| `quasilog.hlsli` | The QuasiLog shaper of the grading and tone-map LUTs |
| `grading/` | Grading LUT passes and their shared parameter layout (`grading.hlsli`) |
| `grading/combine/` | Look LUT blends, 6 variants of `lut_combine.hlsli` |
| `grading/tonal/` | Tonal adjustment blends, 3 variants of `tonal_adjustments.hlsli` |
| `exposure/` | The local exposure grid |
| `tonemap/` | The ACES tone map (`aces.hlsli`, `tonemap.hlsli`) and the paper-white calibration page |
| `tonemap/lut/` | Tone-map LUT builders, 10 variants of `lut_builder.hlsli` |
| `output/` | The HDR output pass and the buffers it shares with the UI blit (`output.hlsli`) |
| `ui/` | The HDR UI color LUT and the HDR UI blit |

## Grading passes (`grading/`)

Grading LUTs use the QuasiLog shaper in `quasilog.hlsli`: scene-linear
BT.709 in log2 with mid grey at code 428 of 1023 and 14 stops, offset so
that code 0 is black. The passes share one parameter buffer
(`grading/grading.hlsli`). In capture order:

- **CS_BakeHDRUIColorLUT_Custom 0xC76F92F5** (`ui/`): bakes the HDR UI
  color LUT over 0..1 input (no shaper): levels (input black, white and
  gamma), lift and gain, output gamma, contrast around a pivot, then hue,
  saturation and value in HSV. It runs every frame with the grading passes
  but is the UI's LUT, not the scene's.
- **CS_LUT3DBakeColorGradingAdjustments 0x0D09EFF1**: bakes a QuasiLog LUT:
  1. white balance: adapts the white of a temperature and tint to a
     reference white (Bradford). The temperature can follow a measurement
     texture. A mired mode moves the target toward D65 and strengthens the
     adaptation when the target is clamped. Optional shadow, midtone and
     highlight zones each get their own balance.
  2. optional linear correction: per zone saturation, contrast around a
     pivot, offset, gamma and gain.
  3. optional log correction: the same controls, blended per zone and
     applied to QuasiLog codes.
- **Combine** (`grading/combine/`, 0x5652C604 captured): samples each
  look LUT with the texel's color, or with that color run through a base
  LUT first. Each look LUT has its own scale and bias for its size. Blends
  them in linear, `w_input * input + sum(w_i * look_i)`, and writes a
  QuasiLog LUT. Variants differ by look count and whether a base LUT is
  used:
  CS_LUT3DBlend4 0xA68DE64C, CS_LUT3DBlend4WithBaseLayer 0x5652C604,
  CS_LUT3DBlend8 0x5CB2B301, CS_LUT3DBlend8WithBaseLayer 0xAEA58621,
  CS_LUT3DBlend16WithBaseLayer 0x177BFA61 (the base and 15 looks),
  CS_LUT3DBlend16 0x1570FEF2.
- **CS_LUT3DIdentity 0x91FC850B**: writes a neutral QuasiLog LUT.
- **Tonal adjustments blend** (`grading/tonal/`, 0x5F818C1F captured):
  blends 4, 8 or 16 sets of tonal adjustments, the way the LUT combine
  blends look LUTs. Each set is a complete grade applied to the input on its
  own (not chained): contrast and offset, gamma, saturation, then a tint
  that goes from a shadow color to a midtone color by luma and fades out in
  the highlights. The output is the input times its weight plus each set's
  result times its weight, summed in linear. The weights are per set, not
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
Each pixel first gets the post shader's screen-position tint and, when
enabled, its masked blend toward a second image, so the grid sees the color
the post shader sees. Its luminance (times exposure, clamped to the
exposure's range) goes into 32 log2 bins between the exposure's minimum and
maximum, split between the two nearest bins. Each bin's pixel weight and
weighted log2 luminance land in one texel of a 3D texture (tile x, tile y,
bin). The post shader's local exposure reads this grid.

## Post shader 0xA3630520

**PS_CompositeNMB**, one of 12 `PS_Composite` variants (`Composite`, plus
combinations of `NMB`, `Noise`, `DM` and `MaskedLUTs`). Not in the mod yet.
Other variants seen running: PS_CompositeNoise 0x5F2BE434 and
PS_CompositeNMBNoise 0x29A5A2EE. 0xB8B71365 is a fourth composite: its
literals are a subset of PS_Composite's (without the local exposure and
mask constants) and it has two fewer exp and one fewer buffer load, but no
archived program matches it exactly.

A flag in the post shader's buffer (offset 1296, `.y`) picks one of two
tone-map branches.

- **LUT branch** (flag set, seen in both modes):
  1. local exposure from the bilateral grid and a blurred luminance texture,
     with highlight and shadow contrast and a detail amount
  2. bloom added, times exposure
  3. optional per-channel contrast: `pivot * (x / pivot)^contrast`
  4. optional per-channel 1D curves, with linear extension outside their
     range
  5. QuasiLog encode, then the 33³ grading LUT
  6. optional blends with two more 3D LUTs: one by a parameter weight, one
     weighted by the luminance of a screen-space mask texture
  7. the tone-map LUT; the shader writes whatever the LUT holds
- **Legacy branch** (flag clear): a Hable-style filmic curve with
  parameters from a buffer, then a piecewise sRGB-shaped encode. Never
  seen: the game always tone maps with ACES.

Both branches then apply the vignette, a Purkinje-style night shift, an
overlay texture and dither.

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

## HDR path

- **CS_BakeACESWithGamutCompressTonemapOnlyLUT_QuasiLogShaper 0xE73565EE**
  bakes the tone-map LUT.
- **0x6AAA06F4** (not in the mod) copies the post shader's
  `r11g11b10_float` output to the target that the UI and the output pass
  use.
- **PS_BlitUISDRToBackbuffer 0x6CE09AF2** (`ui/`): decodes the UI (sRGB or
  gamma 2.2), converts it to AP1 and applies the inverse of the output
  pass's brightness mapping, so the UI comes out at its own brightness.
- **PS_BlitHDRACES 0xB6E64585** (`output/`):
  1. brightness mapping: `pivot + output_scale * (input_scale * x - pivot)`.
     The game sets the pivot to the black level, the input scale to 1 and
     the output scale to the paper-white ratio, so paper white scales the
     tone-mapped frame and moves its peak.
  2. a highlight shoulder on AP1 luminance from 0.9 × peak, strength 0.5
  3. AP1 → XYZ, D60 → D65, XYZ → BT.2020
  4. PQ encode, then dither
  5. writes `r10g10b10a2_unorm`, which is copied to the swap chain

## SDR path

0x6CE09AF2 and 0xB6E64585 don't run.

- **CS_BakeACESWithGamutCompressLUT_QuasiLogShaper 0xF060605F** bakes the
  tone-map LUT. The chroma boost reads the 48-nit cinema range as 100 nits.
  The tone curve is always the ACES 1.0 48-nit ODT, and the encode is a pure
  power with the brightness slider's gamma (2.4 at the default 15).
- **PS_CopyDithering 0xC3272533** (not in the mod): adds 64×64
  blue-noise dither (amplitude from its buffer) and writes the
  `r8g8b8a8_unorm` back buffer.
- **UI**: drawn straight onto the back buffer with premultiplied alpha (for
  example 0x72F3CBB3, a tinted sprite), then copied to the swap chain.

## Game settings

[SETTINGS.md](SETTINGS.md) has the details. In short:

- SDR always uses one fixed tone map (ACES 1.0 RRT + 48-nit ODT) and
  encodes with `pow(Y, 1 / gamma)`, `gamma = 1.6 + 0.0533 * brightness`.
- HDR peak brightness is the SSTS maximum and the shoulder peak.
- HDR black level is the SSTS minimum (table, 50 → 0.04 nits) and the
  output pass's pivot.
- HDR paper white sets the SSTS mid grey (20 to 50 nits, 35 at 50) and a
  scale after the tone map (1 at 50). The UI is drawn at paper white.

## Mod

`addon.cpp` replaces every shader in this folder and binds the settings to
`b0, space50`. Every shader includes them through `common.hlsli`. None of
the tone-map paths are built yet, so every tone mapper gives the game's
image.

| Setting | Use |
|---|---|
| Tone Mapper | Vanilla, RenoDX (Vanilla+), RenoDX (Customized), RenoDX (PsychoV), SDR |
| Peak Brightness | Display peak in nits; defaults to the detected peak, 1000 if none. Not used by Vanilla and SDR |
| Game Brightness | Paper white in nits; in SDR, the display's white |
| UI Brightness | UI white in nits |
| Exposure to Flare | RenoDX grading; not used by Vanilla and SDR |
| Color Grading | Strength of the game's grading LUTs |

Planned tone mappers:

- **Vanilla+**: the SDR tone curve (ACES 1.0 RRT + 48-nit ODT), matching
  SDR up to mid grey and rising to Peak Brightness above it. The peak is
  set so the output lands on Peak Brightness after the dark → dim surround
  power and the output pass, and black lands at 0.0001 nits after
  paper-white scaling.
- **SDR**: identical to the game's SDR output on a gamma 2.4 display with
  white at Game Brightness: the SDR LUT with the slider's gamma, the post
  effects and UI on encoded values, then `pow(x, 2.4)` at Game Brightness
  into BT.2020 PQ, without the paper-white ratio and the shoulder.

## Calibration menu

The HDR calibration menu has a page per setting, each with its own shader:

- **PS_BlitHDRPaperwhiteCalibration 0xB2ED20D8** (`tonemap/`): tone maps the
  paper-white image with the `TonemapOnly` path, to linear AP1 nits for the
  output pass. Its parameters come from the menu's current slider values.
- **PS_BlitHDRBlackLevelCalibration**, **PS_BlitHDRPeakBrightnessCalibration**
  and **PS_BlitCalibration**: known by name only. Finding their hashes needs
  a snapshot on those pages.

## Not seen running

- **CS_BakeColorLUT_Custom 0xB704A582**: builds a BT.709 LUT from PQ
  BT.2020 input with a curve on max(RGB).
- **CS_BakeHDRColorLUT_Custom 0x34B8CBD0**: a QuasiLog-input LUT builder
  that uses PQ and ICtCp.
- **LuminanceFromHDRBinkCS 0xA89A1D53**: decodes PQ video frames and
  gathers luminance statistics with atomics.
- Spline curve bakers: CS_BakeLUT_2DBezier_2Segment_LinearShaper 0x9622FE76,
  _2Segment_LogShaper 0x06870112, _3Segment_LinearShaper 0x440E9EC6,
  _3Segment_LogShaper 0x3186CC38, _4Segment_LinearShaper 0xE03110C2,
  _4Segment_LogShaper 0xD09D4200.
- The linear, log2 and PQ-shaper LUT builders: their consumers are unknown.
- The combine and tonal adjustment variants other than 0x5652C604 and
  0x5F818C1F, and 0xFEBF493C.

## Verification

Each rewritten compute shader was run next to the game's original in a
D3D12 WARP harness over randomized and realistic parameters, and the output
LUTs compared:

- Combine, neutral, fade and color correction: equal.
- LUT builders: equal except texel (0, 0, 0), scene black, where the mod's
  value is off (for example 0.0001 against 0.00016). Open.
- 0x0D09EFF1: over the 16 combinations of mired mode, zones, linear and log
  correction, 7 differ, all with linear correction on, by up to 1.2. Open.
- Tonal adjustments blend: equal, except that negative parameters near
  the black point differ by rounding in a few texels.
- The local exposure grid: bit-exact over 12 random parameter sets, run on
  the GPU (the game's shader needs 32-lane waves, which WARP lacks).

The three pixel shaders were not run in a harness; their root-constant
reads compile to the same loads as the game's. Renames and formatting were
checked by comparing the compiled bytecode before and after.

To check the mod:

1. Build the `gta6` target (`cmake --build --preset ninja-x64-release
   --target gta6`), which writes `build/Release/renodx-gta6.addon64`.
2. Put it next to the game's exe with ReShade's add-on build.
3. In game, turn HDR on, open the RenoDX settings and check that the
   image and the HDR calibration menu look the same as without the mod.
