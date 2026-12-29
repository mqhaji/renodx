# Sky and Clouds in Unmodified MGSV (Retail Build 1.0.15.4)

This note covers how the unmodified retail PC build renders its sky dome, painted cloud layers, and ray-marched generative clouds, including `SkyDrawer`, `SkyDrawContext`, baked 86,400-second tables, horizon lift, texture assets, shader math, and per-weather artist parameters. Provenance tags: `[decompile]`, `[game files]`, `[shader]`, `[capture]`, and `[inferred]`.

## 1. Frame Position, Draw Order, and Render State

Every frame with both cloud draws executes three forward draws in fixed order immediately after deferred composition (`DR_VolFog_TppTonemap` `0x2EA8F13F` or `DR_TonemapRainFilter` `0xBDE1F4CD`) and `CopyDepthBuffer`: `[capture]`

1. `Sky_Draw_TppBaked` (PS `0x9EC71292`, VS `0x004B7DB0`, 3-vertex full-screen triangle, blending off). `[capture]` `[shader]`
2. `tpp3dfw_constant_sky` (PS `0x5333C257`, VS `0xFEB8E573`, 1632 indices, 55 events later in captures). `[capture]` `[shader]`
3. `tpp3dfw_generativeClouds` (PS `0x22DC672A`, VS `0x3AE1A693`, 1632 indices, 20 events after the layers). `[capture]` `[shader]`

- All three target the unmodified scene buffer (`B8G8R8A8_UNORM`, `3840x2160` in captures) with depth test `GreaterEqual` (reversed Z), depth writes off, back-face culling on, and depth bias `1` on both cloud draws. Both cloud draws blend `One / InvSrcAlpha` (alpha `Zero / InvSrcAlpha`). `[capture]`
- **Encoding asymmetry:** `Sky_Draw_TppBaked` applies `TppTonemap` and sRGB encoding in the pixel shader. Both cloud shaders skip `TppTonemap`, clamp implicitly into the 8-bit target after sRGB encoding, and premultiply the encoded RGB by alpha (`NPremultipliedAlpha`). Clouds therefore blend over the sky in gamma space. `[shader]`
- None of the three pixel shaders reads depth, view/projection matrices, or previous frames. They depend only on `cPSSystem` (`b0`), `cPSScene` (`b2`: `m_eyepos`, `m_exposure.z`, `m_fogParam[1].y`), `cPSMaterial` (`b4`), `cPSObject` (`b5`: `m_localParam[1]`), bound textures, and interpolated vertex outputs. `[shader]`
- Partial draws exist in helicopter menus: the ACC rain capture draws the sky and painted layers without generative clouds; the sortie menu draws the sky and generative clouds without painted layers. No `tpp3dfw_moon`, `tpp3dfw_star`, or `Prim_TppSkyCld3*` draw appears in any of the twelve captures. `[capture]`

## 2. `SkyDrawer`, `SkyDrawContext`, and Precomputed Tables

### Static Atmosphere Assets and Unused Compute Shaders

- The engine includes a Bruneton and Neyret (2008) precomputed atmospheric scattering shader suite (`Sky_Transmittance` `0x51D854F7`, `256x64`, 50 integration steps, `RG = 6360`, `RT = 6420`; `Sky_Inscatter1` `0xF637E7C3`, `16` altitude layers, `128` `mu` rows, `32` `muS` × `8` `nu` columns; `Sky_InscatterS` `0x9AB2DA9B`; `Sky_InscatterN` `0x44F604D6`; `Sky_Irradiance1` `0x32D5B531`; `Sky_IrradianceN` `0x6D387AC2`; `Sky_Copy*`; and `Sky_SunColor` `0x094411AB`, mixing clear and cloudy tables by `blend`). None of these run in captured retail frames. `[shader]` `[capture]`
- Instead, `resident_common_sky.fox2` supplies one static precomputed `TppAtmosphere` entity serving every location: clear Rayleigh `(0.0058, 0.0135, 0.0331)`/km (`HR = 8`), Mie `0.004` (`HM = 3000 m`, absorption rate `0.1`, `g = 0.67`), cloudy Rayleigh `(0.04, 0.04, 0.04)`, cloudy Mie `(0.05, 0.05, 0.03)` (`g = 0.05`), `sunColorOfCloudySky = 0.5`, sun `100000` lux, moon `50` lux, star light `5`, multiple-scattering order `4`, ground albedo `0.1`, and limit angles `29` degrees. `[game files]`
- `resident_common_sky.pcsp` provides `inInscattering` (`t3`): a single static `R16G16B16A16_FLOAT` `128x64` texture, byte-identical across all locations, hours, and weather states. It packs layer `0` of a 16-layer table at half resolution in `mu` and `muS`: `8` `nu` slices across (`16` `muS` texels each) and `64` `mu` rows down (rows `32..63` above horizon, `0..31` below and never sampled). RGB stores Rayleigh in-scattering; alpha stores the red channel of Mie in-scattering. The cloudy medium parameters are never solved into a second table—they only feed phase and Mie color constants. `[capture]` `[shader]` `[game files]`
- Offline comparison against single scattering shows baked RGB is `1.0..1.5x` single scattering above `~4°` elevation (consistent with multiple scattering) and Mie is `1.8..2.2x` the paper default, indicating a stronger or taller Mie layer during baking. `[capture]` `[inferred]`
- `resident_common_sky.atsh` (`TppAtmosphereBakedData`) holds the baked 24-hour (`86400 s`) tables of `19` key times (`00:00` first; see `weather-and-clock.md` Section 5): `9` SH sky-light coefficients plus `1` directional light color per key, duplicated into a clear set and a cloudy set, interpolated bilinearly in time (wrapping at `86400 s`) and cloudiness (`0x205`). `[game files]` `[decompile]`

### The Three Sky Shader Variants

All three share one HLSL source (`Sky_Draw_Tpp.shdr`, mirrored in `src/games/mgsv/atmosphere/sky/native/sky_draw.hlsli`): `[shader]`

- **`Sky_Draw_TppBaked` (PS `0x9EC71292`):** Compiled with `BAKED_TABLE`. Uses the single-altitude `128x64` texture (`FIXED_R = 6360.01`) with `2` bilinear taps (`uv1`, `uv2`) blended across `nu`. This is the only variant observed running in retail captures. `[shader]` `[capture]`
- **`Sky_Draw_Tpp` (PS `0x1BCEA8E0`):** Compiled without `BAKED_TABLE`. Samples a 4-layer extracted altitude table (`RES_R = 16`, `EXTRACTED_RES_R = 4`) with `4` bilinear taps (`uv1..uv4`) interpolated across adjacent altitude layers. `[shader]`
- **`Sky_Draw_TppNoSky` (PS `0x75B74D23`):** Compiled with `NO_SKY`. Skips scattering and disc math entirely, applying only the furthest fog over black, dither, `TppTonemap`, and sRGB encoding (used in dense fog/sandstorm where fog replaces the whole sky). `[shader]` `[game files]`

### `SkyDrawContext`, `PluginSky`, and `SkyDrawer::Update`

- `fox::gr::PluginSky::CalcShaderParameters` has two verified retail entries in `engine/build.hpp`: `0x1401f50d0` (RVA `0x1F50D0`) and the `SkyDrawContext` overload at `0x1401f4d90` (RVA `0x1F4D90`). Verified `SkyDrawContext` offsets: light travel direction `+0x100`, intensity (`pi * fadedLux * 0x206`) `+0x1B4`, background floor (`pi * 0x204 * 0x206`) `+0x1BC`, max fog influence `+0x1C0`, and cloudiness (`0x205`) `+0x1D0` (read by `GetInterpolatedRayleighHeightScale` at `0x1401e6a30`). `[decompile]`
- `SkyDrawer::Update` (`0x1407cb350`) packs the same `8` material vectors (`cPSMaterial`, `b4`) regardless of which sky shader variant runs: `[decompile]` `[capture]` `[shader]`
  - `m[0]`: `(betaR.xyz, mulSkyColor.r)`
  - `m[1]`: `(tonemapParam.xyz, influenceOfFogFix)` — `tonemapParam` is `(4.86592, 0.6, 0.453333)` everywhere
  - `m[2]`: `(mieG, domeRadius, dayNightFactor * (1 - cloudiness), isNotFollowCam)` — `domeRadius` is `3800` everywhere
  - `m[3]`: `(sunDir.xyz, sunIntensity)` — `sunIntensity = pi * fadedLux * 0x206`
  - `m[4]`: `(discColor.xyz, mulSkyColor.g)` — daytime `discColor` equals surface sun color times `40 * pi`
  - `m[5]`: `(..., influenceOfFogVar)` where `var = max(0x212 - 0x242, 0)`
  - `m[6]`: `(fogFalloff, 1 / (min(fogStart, 0.9999) - 1), offsetPosY, mulSkyColor.b)`
  - `m[7]`: `(backgroundIntensity, -lightDir.xyz)`
- Bound textures on `Sky_Draw_TppBaked`: `t0` `inMoonTexture` (day or night sprite disc, sampler `s0`), `t3` `inInscattering` (`128x64` RGBA16F), `t8` `inMesh` (Bayer 8x8 dither tile 123), and `t12` `g_tex_fog` (`512x256` RGBA16F fog volume atlas). Cloudy blend `k` (`0x205`) arrives in `cPSObject.m_localParam[1].x`. `[shader]` `[capture]`

## 3. Sky Dome Shader Math, Horizon Lift, and Capture Readings

- **Vertex shader (`0x004B7DB0`):** Emits a full-screen far-plane triangle, computes world view ray `outRay` from clip space via camera matrices, builds sun/moon sprite quad UVs (`TEXCOORD1.zw`) covering `+/-0.02` (`1.15°` half-size), and scales `discColor * BoundedExposure` clamped to `10000` with alpha `m[2].z * saturate(|color| - 0.9)`. `[shader]`
- **Horizon lift (`NViewRay`):** `r = normalize(normalize(ray) + float3(0, (isNotFollowCam * eye.y - offsetPosY) / 3800, 0))`, then `r.y = max(r.y, 0)`. `offsetPosY` is `420` in Afghanistan, `-10` at Mother Base, `-180` in the ACC, and `0` in Africa (where `isNotFollowCam` is `0`, applying no lift). `[shader]` `[capture]`
- **Table lookup (`FetchScattering`):** With `RG = 6360`, `RT = 6420`, `FIXED_R = 6360.01`, `H + rho = 886.949`, `RES_MU = 128`, `RES_MU_S = 32`, `RES_NU = 8`: `rmu = r.y * 6360.01`; `uMu = 0.50390625 + 0.4921875 * (-rmu + sqrt(rmu^2 - 6360.01^2 + 6420^2)) / 886.949`; `uMuS = 0.015625 + 0.96875 * 0.5 * (atan(max(sun.y, -0.1975) * 5.349624) / 1.1 + 0.74)`; `t = (nu + 1) * 0.5 * 7`, blending slices `floor(t)` and `floor(t) + 1` by `frac(t)`. Because of the half-texel offset, a sun below `-11.4°` (`-0.1975`) wraps slightly into the adjacent slice's bright column. `[shader]` `[inferred]`
- **Scattering and cloud blend:** With `nu = dot(r, sun.xyz)`, `phaseR = 3/(16*pi) * (1 + nu^2)`, `phaseM = (1 - g^2)/(4*pi*(1 - g*nu)^2)`, `mie = rgb * a / max(r, 1e-4) * (betaR.r / betaR)`, and `cloudy = 0.1 * (length(rgb) * 0.8 + mie * phaseM * 0.2)`. Then `result = max(phaseR * rgb * (1 - k) + k * cloudy + phaseM * mie, 0)`. `[shader]`
- **Exposure, floor, disc, tint:** `inscatter = min(sun.w * m_exposure.z, 1000) * result + m[7].x * (0.003284, 0.004110, 0.006240) * m_exposure.z`. The disc blends as `disc.rgb + inscatter * (1 - disc.a)` inside the quad when `r.y >= 1e-4` (disc RGB clamped to `1.0` for the 8-bit target). Next the sky multiplies by `mulSkyColor = (m[0].w, m[4].w, m[6].w)`. `[shader]`
- **Furthest fog:** Reads the final `16x64` tile of `g_tex_fog` (`t12`) at clip UV scaled by `(0.0146484, 0.123047)` and offset `(0.984375, 0.875)`, multiplies `fog.rgb` by `m_fogParam[1].y`, and computes `t = saturate(invFalloffStart * (r.y - 1))`, `influence = fix + var * t * (1 + falloff) / (1 + t * falloff)`, `color = color * (1 - influence * (1 - fog.a)) + fog.rgb * influence`. At Mother Base noon (`var = 0.7`, `falloff = -0.85`), fog replaces `70%` at the horizon and `21%` at `r.y = 0.27`; in rain (`var = 1`, `falloff = 1`), `100%` at the horizon and `85%` at `r.y = 0.27`. `[shader]` `[capture]`
- **Dither and output:** Adds `(inMesh.x - 0.5) / 128`, runs `TppTonemap` (`x` below `p.y`, else `p.y + p.z - 1 / (p.x * (x + p.z - p.y))`), clamps `0..1`, and sRGB-encodes. CPU re-execution matches captured Mother Base clear and rain targets to `<= 0.57` 8-bit code (median `0.25`). `[shader]` `[capture]`

### Captured Sky Constants (`Sky_Draw_TppBaked`, PS `0x9EC71292`)

| Capture | `k` | Sun Elevation | `sunIntensity` (`m[3].w`) | `discAlpha` | `isNotFollowCam` | `offsetPosY` | `mulSkyColor` | `fogVar` | `fogFalloff` / `invStart` | `background` |
|---|---|---|---|---|---|---|---|---|---|---|
| `hillside` | `0` | `1.6°` | `219355` | `1` | `1` | `420` | `(2.29,1.00,0.60)` | `0.746` | `-0.85 / -1.052` | `21933` |
| `mb_1230` | `0` | `48.3°` | `157080` | `1` | `1` | `-10` | `(1.03,1.06,1.19)` | `0.7` | `-0.85 / -1.020` | `15706` |
| `mb_2am` | `1` | `41.5°` | `47.12` | `0` | `1` | `-10` | `(1,1,1)` | `1` | `1 / -1.020` | `32.99` |
| `mb_rain` | `1` | `6.1°` | `39270` | `0` | `1` | `-10` | `(1,1,1)` | `1` | `1 / -1.020` | `3927` |
| `acc_gold_rain` | `1` | `5.3°` | `43947` | `0` | `1` | `-180` | `(1,1,1)` | `1` | `1 / -1.020` | `4394` |
| `sortie` | `0` | `48.1°` | `157080` | `1` | `1` | `-10` | `(1.07,1.07,1.17)` | `0.7` | `-0.85 / -1.020` | `15706` |
| `fulton` | `1` | `19.1°` | `235619` | `0` | `1` | `420` | `(1,1,1)` | `1` | `1 / -1.020` | `23560` |
| `africa_shafts` | `0` | `1.6°` | `157080` | `1` | `0` | `0` | `(2.30,1.00,0.60)` | `0.748` | `-0.85 / -1.052` | `15706` |
| `africa_sunrise` | `0` | `6.2°` | `194833` | `1` | `0` | `0` | `(1.98,1.08,0.76)` | `0.570` | `-0.85 / -1.040` | `19481` |

`betaR` is `(0.0058, 0.0135, 0.0331)` and `mieG = 0.873` in clear captures (`k = 0`), switching to `(0.04, 0.04, 0.04)` and `0.0774` in cloudy/rain captures (`k = 1`). `[capture]`

### Drawn Sky Radiance vs Surface Light Disagreement

Values below are unexposed radiance (before fog and tone curve) in surface-light units: `[capture]`

| Capture | Zenith | `45°` Toward Sun | `10°` Toward Sun | Drawn Sky Cosine Mean | Surface `light_up` | Surface Sun/Moon RGB |
|---|---|---|---|---|---|---|
| `hillside` | `(979,581,401)` | `(2081,1118,679)` | `(18172,6073,1782)` | `(2182,1128,622)` | `(1224,1525,1599)` | `(3699,1522,250)` |
| `mb_1230` | `(1041,2004,4423)` | `(3832,5304,8837)` | `(5555,9221,14856)` | `(1642,3024,6131)` | `(3236,5464,9819)` | `(25086,22379,17435)` |
| `mb_2am` | `(1.1,1.2,1.4)` | `(1.4,1.5,1.7)` | `(3.7,4.0,4.3)` | `(1.8,1.9,2.1)` | `(2.74,2.96,3.44)` | `(2.64,3.75,5.34)` |
| `mb_rain` | `(453,476,504)` | `(544,575,604)` | `(1478,1554,1533)` | `(674,707,732)` | `(2328,2458,2630)` | `(296,296,296)` |

- The sky draw and both cloud draws follow the **true** sun/moon direction, whereas the surface light is held around `25.9..27.2°` elevation in low-sun captures (Afghanistan hillside `1.6°` vs `25.9°`, Mother Base rain `6.1°` vs `26.0°`, Fulton `19.1°` vs `27.2°`; `TppAtmosphere` specifies `29°`). `[capture]` `[game files]`
- Baked upward sky light on surfaces is `1.6..2.0x` brighter than the drawn clear sky's cosine-weighted upper mean at noon, `3.5x` brighter in rain, and blue at sunset `(1224, 1525, 1599)` while the drawn sky is red `(2182, 1128, 622)`. `[capture]`

## 4. Painted Cloud Layers (`tpp3dfw_constant_sky`)

- **Asset and geometry:** Defined by `TppSky` in `<loc>_common_sky.fox2`, using `sky_dome_a.fmdl` (`351` vertices, `544` triangles). World transform is `(3800, 1520, 3800)` following the camera horizontally only, centered at fixed `y = 420` (Afghanistan), `-10` (Mother Base), or camera `y` (Africa). The ACC uses `(380, 152, 380)` at `y = 1140`. `[game files]` `[capture]`
- **Textures and UVs:** `t0` `inCloudTexture` (`fx_cldafg01_st_alp_nmp.ftex`, BC3 `2048x2048`, 1 mip, sampler `s0`) packs three cloud patterns in RGB and a detail exponent in alpha; `t1` `inCylCloudTexture` (`fx_cldcyl01_st_nmp_alp.ftex`, BC3 `2048x512`, 1 mip, sampler `s1`) packs a `360°` horizon cumulus strip in alpha and its exponent in green. Both are identical across all captures; no per-weather texture swap exists. `t12` binds `g_tex_fog`; `t15` binds dither tile 129. Dome UVs (`TEXCOORD0`) use stereographic projection `0.5 + 0.5 * tan(theta / 2) * (cos phi, sin phi)`; cylinder UVs (`TEXCOORD1`) map `v` (`0..0.99`) from `45°` down to the horizon and `u` around azimuth. `[game files]` `[capture]` `[shader]`
- **Vertex weights:** `COLOR.x` (`CloudColor` dome, `1` zenith to `0` at `y = 0.195`), `COLOR.y` (cylinder, `0/1` below `45°`), `COLOR.z` (`Dom2`, `0.2` top, `0.6` at `y = 0.38`, `0` horizon), `COLOR.w` (`Dom3`, `0` above `45°`, `1` at `y = 0.195`). `[capture]` `[shader]`
- **Entity defaults (`TppSky`):** `textureRepeats = 2`, `lightExtinction = 0.19`, `diffusion = 0.02`, `dirLightGain = 4`, `ambLightGain = 6`, `inCloudScatterGain = 1`, `density = 0.5`, `cloudWindInfluence = 0.5`, `densityLayerPower = 20`, `densityLayerWindInfluence = 0.8`; `dom2` repeats `3`, density `0.4`, wind `0.15`, power `5`, layer wind `0.2`; `dom3` repeats `2`, density `0.3`, wind `0.03`, power `15`, layer wind `0.05`; cylinder repeats `2`, density `0.6`, wind `-0.3`, power `25`, layer wind `-0.4`. Weather overrides densities and gains every frame via `TppSkyMediator::Update` (`0x1406b9070`). `[game files]` `[decompile]`
- **Optical depth and shading:** Each dome layer computes `depth = mean(t0(uv * k).rgb)`, raises `depth *= pow(abs(depth), detailPower * t0((uv + (0, detailScroll)) * k).a) * 3 * density * weight` (layer repeats `k = 2, 3, 2`; density scrolls `m[1].y, m[4].y, m[0].w`; detail scrolls `m[1].x, m[2].z, m[3].z`; powers `m[5].x = 20`, `m[3].x = 5`, `m[4].z = 15`; densities `m[1].z, m[2].y, m[5].z`). Cylinder depth uses `t1(float2((u + m[5].y) * 2, v)).a` modulated by `.g * m[7].z` and `m[4].x * COLOR.y` (note `uv.zw` holds `(v, u)`). Gains are packed two per float (`Unpack2Float32`, 12 bits each `* 100`). Ambient light (`(m[6].z, m[6].w, m[7].w) * exposure`) matches the generative clouds' ambient hue (`0.972x` at Mother Base noon). Dome phase uses `(P + P^2) * 0.5 * gain` (`g = m[2].w`: `0.98` day, `0.9` night/rain); cylinder uses `P(g = m[3].w = 0.98) * gain`. `[shader]` `[capture]`
- **Composite and motion:** `domeCover = 1 - exp(-(d1 + d2 + d3))`, `cylCover = 1 - exp(-dCyl)`, `color = lerp(domeColor, cylColor, cylCover)`, `a = max(cylCover, domeCover)`. Self-darkening applies `colorScale * (lightExtinction + (1 - a) * (1 - lightExtinction))`, then multiplies both color and alpha by `a^2`, applies furthest fog (`m[7].x`, `m[5].w`, `m[6].x`, `m[6].y`), adds dither `/ 64`, sRGB-encodes, and premultiplies. `UpdateSkyContext` (`0x140735e20`) advances each layer's V scroll by `|wind.xz| * 0.001 * dt * windInfluence * scrollSpeedRate` wrapped to `0..1`, ignoring wind direction (`dt` scaled by `0.05 * min(clockSpeed, 1400)`). `[shader]` `[decompile]`
- **Unused sibling:** `Prim_TppSkyCld3*` (`0x552940C9`, `0xA3D0C868`, `0x9D7D9DA2`, `0xD80C369D`, `0x8BFB4636`, `0x05B029F7`, `0x8C294A7C`, `0xE0D82BF7`) supports dual-target fogged clouds with `TppTonemap`, but never draws in captures and no vanilla script calls `SetEnableTppSkyClouds3`. `[shader]` `[capture]` `[game files]`

### Captured Painted-Layer Constants (`tpp3dfw_constant_sky`, PS `0x5333C257`)

| Capture | World Scale | Center Y | Dome Densities (`m[1].z, m[2].y, m[5].z`) | Cyl Density (`m[4].x`) | Phase `g` (`m[2].w`) | Ambient RGB | Frame Share Changed |
|---|---|---|---|---|---|---|---|
| `hillside` | `3800,1520,3800` | `420` | `0.200, 0.231, 0.231` | `0.633` | `0.98` | `(390,486,509)` | — |
| `mb_1230` | `3800,1520,3800` | `-10` | `0.272, 0.272, 0.491` | `1.036` | `0.98` | `(1030,1739,3125)` | `17.3%` (mean `4.2` codes) |
| `mb_2am` | `3800,1520,3800` | `-10` | `0.677, 1.246, 1.246` | `0.834` | `0.90` | `(0.87,0.94,1.10)` | `25.5%` (mean `3.4` codes) |
| `mb_rain` | `3800,1520,3800` | `-10` | `0.366, 0.617, 0.617` | `0.489` | `0.90` | `(741,783,837)` | `3.8%` (mean `2.1` codes) |
| `acc_gold_rain` | `380,152,380` | `1140` | `1.500, 0.667, 0` | `0` | `0.90` | `(674,711,759)` | `4.8%` (mean `4.8` codes) |
| `fulton` | `3800,1520,3800` | `420` | `0.399, 0.684, 0.684` | `0.442` | `0.90` | `(1301,1380,1508)` | `21.9%` (mean `3.5` codes) |
| `africa_sunrise` | `3800,1520,3800` | `115.7` | `0.205, 0.249, 0.249` | `0.647` | `0.98` | `(541,798,1079)` | `10.7%` (mean `2.6` codes) |

## 5. Generative Ray-Marched Clouds (`tpp3dfw_generativeClouds`)

- **Geometry and transform:** `clouds_dome_a.fmdl` (`351` vertices, `544` triangles; unit hemisphere with `32` segments, `11.25°` rings, plus one skirt ring at `y = -0.193`). `GenerativeCloudsManagerImpl::Update` (`0x140737d70`) places it centered on the camera (clamped to `+/-6000` per axis) with scale `(2000, 500, 2000) * scale` (`(200, 50, 200)` in sortie), so it follows the camera on all three axes. `[capture]` `[decompile]`
- **Edge fade (`COLOR.x` = `domeAlpha`):** `1.0` from zenith down to `y = 0.83` (`20.5°` world elevation), `0.749` at `y = 0.707` (`14.0°`), `0.498` at `y = 0.556` (`9.5°`), `0.247` at `y = 0.383` (`5.9°`), and `0` at `y = 0.195` (`2.85°`) and below. `[capture]` `[shader]`
- **Noise textures:** `t0` `inLowEnergyTexture` (`fx_cldnoise0_gry_nmp.ftex`, smoother: `80%` low-band power) and `t2` `inPotentialTexture` (`fx_cldnoise1_gry_nmp.ftex`, finer: `68%` low-band power), loaded by `TppTextureLoader_for_clouds` in `location_common_sky_win.fox2` (`SetTextureForGenerativeClouds` `0x1406fa2f0`). Both are static `A8_UNORM` `512x512` tileable fractal noise with `1` mip, byte-identical across all captures, sampled with `g_samplerLinear_Wrap` (`s10`). `[game files]` `[decompile]` `[capture]` `[shader]`
- **Density formula:** Each sample passes through `ApproxGammaDecode(x) = 0.0159964x + 0.668276x^2 + 0.317465x^3`. `Noise3d(tex, p)` treats the third axis by shifting the 2D UV per integer height: `uv0 = (p.xz + floor(p.y) * (1.09050775, 1.2228446)) * 0.1`, lerping with `uv0 + (0.109050775, 0.12228446)` by `frac(p.y)`. `GetDensity` averages two octaves `(Noise3d(p*s) + 0.5 * Noise3d(p*s*2)) / 1.5` saturated. Starting positions are `densityPos = (worldPos * 0.001 + (m[1].x, 0, m[1].y)) * (0.25 * m[3].w)` and `potentialPos = (worldPos * 0.001 + (m[5].z, 0, m[5].w)) * m[3].w`. Each step evaluates `n0 = GetDensity(t2, potentialPos, (1,1,1))`, `n1 = GetDensity(t0, densityPos, (1,6,1))`, and `density = pow(abs(m[6].x), pow(n0^2, m[3].x) * n1^2 * m[1].z) * cover` (`m[6].x = 0.6`, so clouds appear where both noises are low). `[shader]` `[capture]`
- **Two-loop ray march:** `RAYMARCH_STEPS = (uint)m[5].y = 4` and `RAYMARCH_DEPTH = m[5].x = 0.26` in every capture. Two loops of `4` steps (`8` samples total) step along `ray` (`normalize(worldPos - eyePos)` with `y = max(0, y)`) by `0.26 / 2 / 4 = 0.0325` noise units. After loop `1`, `densityPos` multiplies by `(2, 1, 2)` and `cover` halves, creating a finer, half-strength second layer. Per step: `transmittance *= exp(-density * scatter * domeAlpha * stepDepth)`, `inscatter += transmittance * density * exp(-density * total * domeAlpha * 0.01) * stepDepth`. With `samplingInterval = 9`, the potential pattern repeats every `1111` world units and the density pattern every `4444` units (`2222` in loop `2`). Because the shell follows `eyePos`, clouds shift slice with camera altitude (one density slice per `~74` units, potential per `~111`). `[shader]` `[capture]` `[inferred]`
- **Lighting and output:** No sun-direction march exists. `miePhase = 0.2 + 0.8 * (P(mu) + P(1 - (1 - mu)^2))` with `g = m[0].w = 0.5`. `dirLight = localParam[1].xyz * m[2].w * m_exposure.z`. Output before fog is `sum.rgb * miePhase * dirLight + m[2].xyz * m_exposure.z + dirLight * 0.00025` (ambient is a flat additive term, unweighted by density), alpha `(1 - transmittance) * domeAlpha`. Furthest fog (`m[4]`), dither tile 129 `/ 64`, sRGB encode, and premultiply follow. CPU re-execution matches captured Mother Base rain and noon targets to `<= 1.3` 8-bit codes (median `0.3`). `[shader]` `[capture]`
- **Motion and resets:** Offsets (in km) drift by `-dt * 0.0015 * |wind| * heading(windAngle + pi/3)` (`offsetPos2` at `3x` speed; verified in sequential Africa sunrise captures at exact ratio `3.0`). `SetScrollSpeedRate` stores `+0xb4` but retail `Update` never reads it. When `cover <= 0` or camera `+0x16c` (likely far clip) `< 4000`, `Update` re-randomizes both offsets via xorshift (`+/-10 km`) and skips drift (also hiding the dome below `4000`). `[decompile]` `[capture]` `[inferred]`

### Dither Tiles Used by Sky and Clouds

| Tile | Bound As | `.x` Range | Mean `.x - 0.5` | `.w` Range | Linear Mean Offset |
|---|---|---|---|---|---|
| `123` | Sky `t8` | `2..254`, step `4` (Bayer 8x8) | `+0.00196` | `1..127` | `-1.5e-5` (sky `/128`) |
| `129` | Clouds/layers `t15` | `1..253`, step `4` | `-0.00196` | constant `64` | `+3.1e-5` (clouds `/64`) |
| `125` | Other `g_tex_mesh` | `1..253`, step `4` | `-0.00196` | `8..134` | — |

`[capture]` `[inferred]`

## 6. Artist Cloud Parameters and Cloud Shadows

### `GenerativeCloudsManagerImpl` Wiring and Constructor Defaults

- `tpp::ef::atmosphere::TppAtmosphereJob::Do` (`0x1406b0f20`) calls `Update` through vtable `+0x58` (`0x1421fac60`), passing `-GetLightDirection()`. `TppSkyMediator::Update` (`0x1406b9070`) pushes weather values via `SetDynamicParameter` (`+0x40`, `0x140737ba0`), `SetInfluenceOfFog` (`+0x08`, `0x140737c30`), `SetScale` (`+0x00`), `SetScrollSpeedRate` (`+0x10`), and `SetActive` (`+0x30`). `SetStaticParameter` (`0x140737c80`) and `SetCloudCover` (`0x140737b90`) have no callers in retail code. `[decompile]`
- Constructor defaults (retail `0x14644b5d0`, matching dev `0x1406fc690`): size `(2000, 500, 2000)`, wind offset `pi/3`, density base `0.6`, sampling interval `9`, scroll rate `0.0015`, second offset factor `3`, steps `4`, cover factor `+0xbc = 1`, scale `1`. Dynamic defaults before first weather update: cover `0`, absorption `20`, scattering `20`, `g = 0.5`, shape exponent `0.7`, exponent scale `800`, march depth `0.3`, sun scale `30`, ambient scale `2`. `[decompile]`
- `cPSMaterial` layout: `m[0]` (`0x9425aaa5`) = `(-lightDir, 0xa06)`; `m[1]` (`0x88881eea`) = `(offset1.xy, 0xa0c + (0xa0d-0xa0c)*noiseC, 0xa02 + max(0xa03-0xa02-0.01,0)*noiseA)`; `m[2]` (`0x24c71343`) = `(0xa08 * upperLight/pi, 0xa07)`; `m[3]` (`0x3b8b44b8`) = `(0xa0a + (0xa0b-0xa0a)*noiseB, 0xa04 + 0xa05, 0xa04, 9)`; `m[4]` (`0x2e2f7480`) = `(0x293, max(0x28a-0x293,0), 0x28b, 1/(min(0x28c,0.999999)-1))`; `m[5]` (`0xb6441b6e`) = `(0xa09 * 0.001, 4, offset2.xy)`; `m[6]` (`0x64f0fcd3`) = `(0.6)`. `[decompile]`
- Mediator noise rates per game second: A `4.005e-5` (seed `0xaaecb`, `~6.9` game-h cells), B `1.298e-4` (`0x10223`, `~2.1 h`), C `1.084e-4` (`0x137e7`, `~2.6 h`), each mapped `(n + 1) / 2` to `0..1`. Because painted layers share noise A, both systems thicken together. `[decompile]` `[inferred]`
- Visibility requires weather `0xa01 > 1e-6`, Lua `TppGenerativeClouds.SetActive` (`0x1407372f0`), and the graphics setting `VolumetricClouds` (`0x140737690`). `[decompile]`

### Per-Weather Artist Values (Default Tag, Afghanistan)

Key times: `00:00, 05:24, 05:44, 06:05, 06:14, 06:32, 07:31, 12:17, 17:04, 17:47, 18:04, 18:15, 18:35, 18:54`. `[game files]`

| ID | Meaning | Sunny | Cloudy / Sandstorm / Foggy | Rainy |
|---|---|---|---|---|
| `0xa01` | Active | `1` | `1` | `1` |
| `0xa02 / 0xa03` | Cover min / max | `-0.1..0.3` / `1` (`-0.1` at `06:14, 18:04`) | `1` / `1` (`0` at `06:14, 18:04`) | as Cloudy |
| `0xa04 / 0xa05` | Scatter / Absorb | `20..25` (`mtbs` `30` noon) / `60` | `25` night-dusk, `35` day / `60` | as Cloudy |
| `0xa06` | Phase `g` | `0.5` | `0.5` | `0.5` |
| `0xa07` | Sun scale | `25` noon (`mtbs` `15`), `50..100` low/night | `20` noon, `40` low, `100..120` dusk/night | `20` noon, `40` day, `25..50` low/night |
| `0xa08` | Ambient scale | `2` noon (`mtbs` `1`), `1.2..5` other | `1` noon, `1.5..3` low, `5..10` night | `1` noon, `1.5..3` low, `0.5..2` night |
| `0xa09` | March depth (`x1000`) | `260` (`0.26`) | `260` | `260` |
| `0xa0a / 0xa0b` | Shape exp min / max | `0.2..0.3` / `0.4..0.6` | `0.5` / `0.5` (`1` / `1` at `12:17`) | as Cloudy (`0.8` at `05:24, 18:54`) |
| `0xa0c / 0xa0d` | Exp scale min / max | `500` (`1000` noon), min = max | `300` low/night, `400` day, min = max | as Cloudy (`1000` at `05:24, 18:54`) |

- Because every weather passes cover through `0` at `06:14` and `18:04`, the generative cloud field re-randomizes twice every game day. Only tags `pitchDark` and `Sahelan_fog` override `0xa07/0xa08`. `[game files]` `[decompile]` `[inferred]`
- `TppEffectWeatherParameterMediator.SetParameters` (`0x140730510`) sets `{addTppSkyOffsetY=1320, setTppSkyScale=0.1, setTppSkyScrollSpeedRate=-20}` in helicopter space (`heli_space` tag `0x22d = -180`, producing `y = 1140` and `0.1x` domes). `[game files]` `[decompile]` `[capture]`

### Authored Cloud Shadows (Disabled in Shipped Data)

- `SunLight_DL_CS_ES` (`0x5AFD2E17`), `SunLight_DL_CS` (`0xFB8F891F`), and `SSLighting2_Sun_LargestCascade` (`0x0C708B4B`) multiply shadows by `saturate(smoothstep(0, lp[3].z, g_CloudTexture(uv).r) * lp[3].w)`, with `uv = (dot(lp[0], viewPos4), dot(lp[1], viewPos4))` built by `SetShaderParametersForDeferred` (`0x14026d6a0`). `[shader]` `[decompile]`
- The authored entity `TppWeatherCloudShadowSettings` in `resident_common_sky.fox2` sets `enable = false`, `texture = fx_tpp_shdcld001_km.ftex` (`512x512`, BC1), `textureMappingRange = 512`, and `windInfluence = 2`. No vanilla script calls `SetCloudShadowVisibility` (`0x1407030c0`) or `GrTools.SetCloudShadowTexture` (`0x1401ff960`). `[game files]` `[decompile]`
- Consequently, every sun draw in retail captures binds a `1x1` white `B8G8R8A8_UNORM` placeholder at `t4`, `lp[3] = (0, 0, 1, 1)`, and `lp[0]/lp[1]` scaled to `1/256` per world unit (the light's default range `256`), leaving the cloud shadow factor identically `1`. `[capture]` `[shader]`

## 7. Capture Summary and Cross-Check

Representative generative-cloud captures (all `m[0].w = 0.5`, `m[3].w = 9`, `m[5].xy = (0.26, 4)`, `m[6].x = 0.6`): `[capture]`

| Capture | Weather / Time Fit | `cover` | `m[1].z` | `m[2].w` | `m[3].x` | `m[3].yz` | Sun RGB (`lp[1]`) | Exposure | Frame Changed |
|---|---|---|---|---|---|---|---|---|---|
| `africa_puddle` | mafr Sunny `06:40`/`17:42` | `0.190` | `500` | `93.47` | `0.351` | `84.35/24.35` | `(3230,1682,402)` | `6.45e-4` | — |
| `africa_shafts` | mafr Sunny `06:32`/`17:47` | `0.143` | `500` | `99.75` | `0.337` | `84.97/24.97` | `(2189,890,142)` | `6.27e-4` | `1.7%` |
| `africa_sunrise` | mafr Sunny `06:56`/`17:30` | `0.291` | `500` | `80.04` | `0.386` | `83.00/23.00` | `(9094,5626,1597)` | `1.72e-4` | `8.9%` |
| `hillside` | afgh Sunny `06:33`/`17:47` | `0.142` | `500` | `99.56` | `0.332` | `84.96/24.96` | `(3699,1522,250)` | `2.40e-4` | — |
| `mb_1230` | mtbs Sunny `12:33` | `0.733` | `971.5` | `17.00` | `0.303` | `89.43/29.43` | `(25086,22379,17435)` | `7.38e-5` | `5.3%` |
| `mb_2am` | mtbs Cloudy night | `1.0` | `300` | `120` | `0.5` | `85/25` | `(2.64,3.75,5.34)` | `5.45e-2` | `8.2%` |
| `mb_rain` | mtbs Rainy `07:04`/`17:24` | `1.0` | `354.5` | `40` | `0.5` | `90.45/30.45` | `(296,296,296)` | `1.61e-4` | `18.3%` |
| `fulton` | afgh Cloudy `08:02`/`16:33` | `1.0` | `400` | `37.82` | `0.555` | `95/35` | `(6093,6093,6093)` | `1.07e-4` | `24.4%` (up to `38` codes) |
| `sortie` | mtbs Sunny `11:40`/`12:54` | `0.165` | `935.3` | `19.53` | `0.249` | `88.71/28.71` | `(25124,22441,17540)` | `8.63e-5` | `1.7%` |

- `mb_2am` is a **Cloudy** night (`k = 1`, `m[2].xyz = 10 * upperLight / pi`, `m[4].z = 10`, painted-layer densities), and `fulton` is **Cloudy** daytime. `[capture]` `[game files]`
- **Cross-check against `src/games/mgsv/`:** `Sky_Draw_TppBaked` (`0x9EC71292`), `Sky_Draw_Tpp` (`0x1BCEA8E0`), `Sky_Draw_TppNoSky` (`0x75B74D23`), `tpp3dfw_constant_sky` (`0x5333C257`), `tpp3dfw_generativeClouds` (`0x22DC672A`), twin hashes for `Prim_Poly_FastDraw_SSky` (`0xB4AF3A07`/`0xB26F03DB`) and `_VF` (`0x60A50F81`/`0x5617D364`), `sky_draw.hlsli` scattering/fog math, `tpp3dfw_constant_sky` cylinder UV swizzle, `cloud_march.hlsli` constants, and `build.hpp` RVAs (`0x1F50D0`, `0x1F4D90`, `0x1E6A30`) all match. `[shader]` `[decompile]`
- **Open items:** Exact Mie parameters used to bake `.pcsp`, `UpdateSkyModel` (`0x140736220`) line-by-line packing, why the ACC capture omits generative clouds while sortie omits painted layers, CPU re-run validation of the painted-layer formulas, and `fx_tpp_shdcld001_km.ftex` mip pixels. `[inferred]`
