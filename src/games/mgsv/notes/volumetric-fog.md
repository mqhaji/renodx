# Volumetric Fog and Painted Light Shafts

This note documents how unmodified Metal Gear Solid V: The Phantom Pain (retail build 1.0.15.4, PE timestamp `0x6A4CB898`, image size `0xA01D000`, base `0x140000000`) stores, computes, and samples its volumetric fog atlas, compares `VolFog_TppVolFog` against `Fog_DrawVolume`, tabulates retail weather and time-of-day fog parameters measured at Mother Base, and describes the painted light-shaft sprite cards used under the African canopy. All addresses are RVAs relative to the executable base unless written as full `0x140...` virtual addresses. Provenance tags mark the source of each claim: `[decompile]`, `[shader]`, `[capture]`, `[game files]`, and `[inferred]`.

## 1. The Fog Atlas (`512x256`, 128 Slices)

The engine stores aerial perspective and volumetric fog for an entire view inside one `512x256` `RGBA16F` 2D texture atlas. `[capture]` `[shader]` The atlas packs `128` depth slices as a `32x4` grid of tiles, where each slice tile occupies `16x64` cells (`32 * 16 = 512`, `4 * 64 = 256`). `[shader]` `[capture]` RGB channels store cumulative in-scattered light from the camera to that slice divided by `m_fogParam[1].y` (the scene's normalization factor); alpha stores cumulative transmittance `T` (`1` = clear, `0` = opaque). `[shader]` `[decompile]`

### 1.1 Slice Depth Formula and Tile Addressing

`tpp::ef::volfog::DensityToDistance` (RVA `0x7A02A0`) calculates the far distance where fog transmittance falls to a fixed small saturation threshold (`c_logSaturationAlpha`):

`far = (c / density)^(1 / power) + near` `[decompile]`

`VolumetricFogManager::Update` (`0x6BAE30`) stores this distance, and `PluginGlobalVolumetricFog::SetShaderFogParameters` (`0x1DE2E0`) writes `k = 1 / log2(far)` into `cPSScene` (`b2`) `m_fogParam[1].x` (`c25.x`). `[decompile]` `[shader]` Observed `k` values span `0.075..0.079` in typical gameplay (`far = 6.3..9.9` km), `0.0696` in Africa (`21` km), `0.066` at the Fulton extraction site (`37` km), and `0.050` in the sortie menu (`1000` km). `[capture]`

During atlas generation, slice `s` (`0..127`) maps to exponential view depth:

`viewDepth(s) = 2^(s / 128 / m_fogParam[1].x)` `[shader]`

Because tiles are addressed with an inset of half a native cell (`1/32` horizontally, `1/128` vertically of each tile), `FOG_CLIP_SCALE` equals `(16 / 15, 64 / 63)`, placing screen edges half a cell inside each tile so bilinear taps never bleed across neighboring slices. `[shader]`

### 1.2 Reader Formula (`GetVolumetricFog2D` / `GetFurthestVolumetricFog2D`)

Around `170` shaders read the fog atlas, in strict frame order: deferred composition first, followed by the sky draw, cloud layers, generative clouds, forward models, local reflections, water, and transparent particles. `[capture]` Nothing reads the atlas between its draw at the start of the frame and deferred composition. `[capture]`

Readers compute slice index `slice = saturate(m_fogParam[1].x * log2(viewZ)) * 127.0`, map `clipPosition` inside each `1/32 x 1/4` tile using the half-texel inset `(0.5 / 32 - 0.5 / (32 * 16), 0.5 / 4 - 0.5 / (4 * 64)) * clipPosition + (0.5 / 32, 0.5 / 4)`, perform two bilinear lookups for `floor(slice)` and `min(floor(slice) + 1, 127)`, blend linearly by `frac(slice)`, and multiply `.rgb` by `m_fogParam[1].y`. `[shader]` The sky draw calls `GetFurthestVolumetricFog2D` on slice `127` (tile offset `(31/32, 3/4)`) and applies height falloff via `NApplyFurthestFog2` (`amount = least + added * ((falloff * h + h) / (falloff * h + 1))`, where `h = saturate((viewY - 1) * start)`). `[shader]` Transparent additive particles dim their RGB or alpha by transmittance only (`ApplyVolumetricFog`), avoiding double-adding fog already behind them in the scene target. `[shader]`

## 2. Fill Passes: `VolFog_TppVolFog` vs `Fog_DrawVolume`

`PluginGlobalVolumetricFog::MainExec` (`0x1DDD00`) skips fog generation unless the scene carries an active volumetric fog parameter object. `[decompile]` `GlobalVolumetricFogDx11::DrawFogVolume` (`0x2F6D90`) sets a `512x256` viewport and renders the atlas with one of two shaders:

| Shader | Pixel Shader Hash | Vertex Shader Hash | Medium Model | Material Inputs |
|---|---|---|---|---|
| `VolFog_TppVolFog` | `0x99BEE81F` | `0x13EEB68B` | Three-term scattering, distance power warp, rain-shelter lobe attenuation, self-luminance `[shader]` `[decompile]` | Reads `FogDrawMaterial` (`b4`, `fog_materials[0..7]`) and rain-cover map (`t0`) `[shader]` |
| `Fog_DrawVolume` | `0xD76ECA29` | Not recorded | Fallback single-color exponential height fog blended toward/away from the sun `[decompile]` | Reads `m_fogColor` and light constants in `b3`; reads none of `b4` `[decompile]` |

The engine uses `VolFog_TppVolFog` whenever a game fog material is bound (standard gameplay) and falls back to `Fog_DrawVolume` when no material is supplied. `[decompile]` `GrPluginGlobalVolumetricFog.SwitchMethod` (`0x1DE750`) toggles bit `31` of the volumetric fog parameter at `+0x60`. `[decompile]`

### 2.1 `VolFog_TppVolFog` Constant Buffers

The draw binds four pixel-stage constant buffers and one texture:

- `FogDrawSystem` (`b0`, 64 bytes): `m_param`, `m_renderInfo`, `m_renderBuffer`, `m_dominantLightDir`. `[shader]`
- `FogDrawScene` (`b2`, 480 bytes): standard `cPSScene` including `m_view` (`c8..c11`), `m_projectionParam` (`c21`), `m_exposure` (`c23`), `m_fogParam[0..2]` (`c24..c26`), and `m_fogColor` (`c27`). `[shader]`
- `FogDrawMaterial` (`b4`, 128 bytes, `fog_materials[0..7]`):
  - `[0]`: `x` = scalar density, `y` = constant floor share of forward lobe, `z` = near start distance, `w` = scalar sun intensity (already exposed by `fogExposure`). `[shader]` `[decompile]`
  - `[1]`: `xyz` = sky color (already exposed by `fogExposure`), `w` = distance exponent `power`. `[shader]` `[decompile]`
  - `[2]`: `xyz` = forward scattering coefficient (`beta_M`), `w` = Schlick lobe sharpness `k = 1.55 g - 0.55 g^3`. `[shader]` `[decompile]`
  - `[3]`: `xyz` = blue/Rayleigh scattering coefficient (`beta_R`), `w` = gray/isotropic sky-lit scattering coefficient (`beta_U`). `[shader]` `[decompile]`
  - `[4].xyw`: rain-cover map center and top height. `[shader]`
  - `[7].xyz`: self-luminance color. `[shader]`
- `FogDrawObject` (`b5`, 208 bytes): `m_localParam[0].xyz` = eye position; `m_localParam[1].xyz` = direction toward the active sun or moon as drawn by the sky (the unclamped true direction, not the held surface-light direction). `[shader]` `[decompile]`
- `t0` (rain-occlusion map): a `512x512` `BGRA8` top-down texture of authored rain-shelter volumes spanning roughly `+-33` units around the camera and `50` units in height. `[capture]` The fog shader samples it once at the camera position to scale down forward-lobe sharpness `fog_materials[2].w` inside shelters. `[shader]` `[capture]` It holds no scene roofs or terrain geometry; captures show a few boxes at Mother Base and the ACC, and empty maps on the Afghanistan hillside and Fulton site. `[capture]`

### 2.2 Weather-to-Material Plumbing

`tpp::ef::impl::FogMediator::Update` (`0x6B8920`) interpolates `WeatherDesc` parameters into the global fog object each frame: density (`0x101`, processed by `CalcDensity` `0x6B8390`), distance power (`0x113`), near distance (`0x106`), self-luminance scale (`0x104`) and color (`0x102`), sky color (`0x108`), blue scattering color (`0x109`), forward scattering color (`0x10A`), anisotropy `g` (`0x10C`, capped at `0.937`), and sun scale (`0x114`). `[decompile]` The constant share of the forward lobe (`materials[0].y`) is `0.3` outside foggy weather and drops to `0.1` at full fog. `[decompile]` `CalcDensity` scales authored density by `1 - x^(1/3) + x^6` of a `0..1` input, adds script-driven extra density, and optionally caps density to keep the fog end beyond a minimum distance. `[decompile]` Cutscene tracks (`TppGlobalVolumetricFogFunctor_*`) and trap volumes (`TrapExecChangeVolumetricFogCallback::Interp`, `0x77FE60`) blend the same global object—there is no spatial per-region density grid. `[decompile]`

`tpp::ef::VolumetricFogDrawer::UpdateMaterial` (`0x7A0560`) normalizes the three scattering terms: it sums the authored forward, blue, and constant gray `(1, 1, 1)` colors, finds the sum's largest channel, divides all three vectors by that maximum, and multiplies by `density`. `[decompile]` Consequently, `max(beta_M + beta_R + beta_U) == density` in every gameplay capture, and the gray share represents whatever headroom the two tinted terms leave. `[capture]` `[decompile]`

## 3. Three Scattering Terms, Distance Warp, and Clamping

The unmodified fog model is spatially uniform across the frustum—it receives no shadow maps, no cloud shadows, no terrain shadows, and no local lights, so fog glows equally in sun and shade. `[shader]` `[capture]`

### 3.1 Phase Functions and Scattering Sources

Along a view ray whose unit world direction has dot product `cosine` with the direction toward the sun or moon (`m_localParam[1].xyz`), `VolFog_TppVolFog` computes two phase-weighted source terms and total extinction:

- **Forward (Mie-like) term (`materials[2].xyz`, `beta_M`)**: tinted toward the sun's color by weather (neutral gray at noon, warm `1 : 0.6 : 0.4` at low sun, bluish at night). `[capture]` Uses the Schlick phase approximation `forwardLobe = (1 / (4 * pi)) * (1 - k^2) / (1 - k * cosine)^2` (constant `0.0795774683`), blended with the unnormalized constant floor `c = materials[0].y`: `c + (1 - c) * forwardLobe`. `[shader]` `[decompile]`
- **Blue (Rayleigh-like) term (`materials[3].xyz`, `beta_R`)**: fixed blue ratio roughly `0.067 : 0.53 : 1` in clear weather (zero at night and in rain), weighted by the Rayleigh phase `(3 / (16 * pi)) * (1 + cosine^2)` (constant `0.0596831031`). `[shader]` `[capture]` Both `beta_M` and `beta_R` are multiplied by the single white scalar sun intensity `materials[0].w`. `[shader]`
- **Gray (isotropic sky-lit) term (`materials[3].w`, `beta_U`)**: neutral scalar multiplied only by the sky color `materials[1].xyz`, accounting for `37..39%` of total density in clear weather, `75%` in rain, and `86%` at the Fulton site. `[capture]`

Combined:

- `sunlit = (beta_M * (c + (1 - c) * forwardLobe) + beta_R * 0.0596831031 * (1 + cosine^2)) * sunScalar` `[shader]`
- `skylit = beta_U * skyColor` `[shader]`
- `scattering = beta_M + beta_R + beta_U` (per RGB channel; no separate absorption term) `[shader]` `[capture]`

### 3.2 Distance-Warped Optical Depth and Integration

Rather than linear distance, optical depth follows a power law past start distance `near = materials[0].z` with exponent `p = materials[1].w`:

`opticalDistance(d) = max(d - near, 0)^p` `[shader]` `[decompile]`

At `1` km, `p = 0.9` (day) yields `50%` of linear optical depth, `p = 0.8` (night/rain) yields `25%`, and `p = 0.7` (Fulton) yields `13%`. `[capture]` With `scattering` constant along a ray, integrated in-scattered light and transmittance to distance `d` evaluate analytically as:

- `transmittance(d) = exp(-opticalDistance(d) * density)` `[shader]`
- `inScatter(d) = ((sunlit + skylit) / max(scattering, 1e-6)) * (1 - exp(-scattering * opticalDistance(d))) + selfLuminance * (1 - transmittance(d))` `[shader]`

The sortie menu is a special case with `density = 0`, `near = 20`, and `p = 1.3`, exhibiting only self-luminance. `[capture]`

### 3.3 Normalization and Clamp Behavior

`VolumetricFogManager::Update` estimates the brightest in-scattered color (combining toward-sun, away-from-sun, and self-luminance) and writes a normalization factor into `m_fogParam[1].y` (`c25.y`). `[decompile]` `VolFog_TppVolFog` computes `max(inScatter, 0) / m_fogParam[1].y` and **clamps the stored RGB result to `1.0`** before writing the `RGBA16F` atlas. `[shader]` `[decompile]` At low sun elevations toward the horizon, the forward lobe pushes normalized in-scatter above `1.0`, so the retail clamp flattens bright sunrise and sunset haze. `[shader]` `[capture]` Readers multiply the clamped value back by `m_fogParam[1].y`. `[shader]`

### 3.4 Sun and Sky Scale Consistency

Because `fogExposure` is baked into `materials[0].w` and `materials[1].xyz` on the CPU, dividing `materials[0].w` by `m_exposure.z` yields `94,000` at Mother Base 12:30 (compared against surface sun irradiance `pi * color` of `79,000 / 70,000 / 55,000`) and `4.8` at 2 am (surface moon `8.3 / 11.8 / 16.8`). `[capture]` The fog's sky color matches the exact hue of the sky SH evaluated straight up, scaled per weather: `0.53` at 12:30, `0.64` on the Afghanistan hillside, `0.18` in rain, and `0.044` at 2 am. `[capture]`

## 4. Weather and Time-of-Day Fog Values (Mother Base)

The table below lists retail `VolFog_TppVolFog` parameters captured at Mother Base across forced weather states and times of day. `[capture]` Scattering shares are fractions of `density` per channel; `g` is inverted from `1.55 g - 0.55 g^3`; `Sun`, `Sky color`, and `Self-luminance` include `fogExposure`. `[capture]` Pouring produces identical values to rainy at Mother Base. `[capture]`

| State | Density | Power | Near | Far Slice | `g` | Lobe Const | Forward Share (`beta_M`) | Blue Share (`beta_R`) | Gray Share (`beta_U`) | Sun | Sky Color | Self-Luminance | Sun Elev. |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `noon-sunny` | `0.002` | `0.90` | `0` | `9840` | `0.60` | `0.30` | `(0.02, 0.02, 0.02)` | `(0.039, 0.314, 0.588)` | `0.39` | `6.95` | `(0.126, 0.213, 0.382)` | `(0.0001, 0.0002, 0.0004)` | `48.5` |
| `noon-cloudy` | `0.005` | `0.70` | `0` | `36761` | `0.50` | `0.30` | `(0.2, 0.2, 0.2)` | `(0, 0, 0)` | `0.80` | `5.91` | `(0.209, 0.221, 0.246)` | `(0.0001, 0.0002, 0.0002)` | `48.5` |
| `noon-rainy` | `0.007` | `0.80` | `0` | `6487` | `0.30` | `0.30` | `(0.211, 0.226, 0.248)` | `(0, 0, 0)` | `0.75` | `4.93` | `(0.157, 0.166, 0.185)` | `(0, 0, 0)` | `48.5` |
| `noon-pouring` | `0.007` | `0.80` | `0` | `6487` | `0.30` | `0.30` | `(0.211, 0.226, 0.248)` | `(0, 0, 0)` | `0.75` | `4.93` | `(0.157, 0.166, 0.185)` | `(0, 0, 0)` | `48.5` |
| `noon-foggy` | `0.01` | `1.00` | `3` | `788` | `0.25` | `0.10` | `(0.333, 0.233, 0.15)` | `(0, 0, 0)` | `0.67` | `9.18` | `(0, 0, 0)` | `(0.0007, 0.0007, 0.0007)` | `48.5` |
| `noon-sandstorm` | `0.09393` | `1.00` | `0` | `84` | `0.69` | `0.30` | `(0.333, 0.147, 0.067)` | `(0, 0, 0)` | `0.67` | `3.94` | `(0.209, 0.111, 0.0615)` | `(0.0009, 0.0007, 0.0006)` | `48.5` |
| `sunrise-sunny` | `0.002` | `0.90` | `0` | `9840` | `0.80` | `0.30` | `(0.178, 0.109, 0.075)` | `(0.051, 0.302, 0.552)` | `0.37` | `0.78` | `(0.203, 0.252, 0.262)` | `(0.0001, 0.0003, 0.0004)` | `0.9` |
| `sunrise-foggy` | `0.01` | `1.00` | `3` | `788` | `0.25` | `0.10` | `(0.333, 0.233, 0.134)` | `(0, 0, 0)` | `0.67` | `2.96` | `(0.0129, 0.0096, 0.0061)` | `(0.0009, 0.0009, 0.0009)` | `0.9` |
| `sunset-sunny` | `0.002` | `0.90` | `0` | `9840` | `0.80` | `0.30` | `(0.141, 0.099, 0.078)` | `(0.134, 0.333, 0.532)` | `0.39` | `1.04` | `(0.234, 0.287, 0.316)` | `(0.0003, 0.0006, 0.001)` | `-1.3` |
| `night-sunny` | `0.0005` | `0.90` | `0` | `45917` | `0.80` | `0.30` | `(0.074, 0.074, 0.074)` | `(0.037, 0.296, 0.556)` | `0.37` | `0.24` | `(0.0048, 0.0075, 0.013)` | `(0.0061, 0.0122, 0.0203)` | `54.8` |
| `night-rainy` | `0.011` | `0.80` | `0` | `3687` | `0.70` | `0.30` | `(0.333, 0.389, 0.444)` | `(0, 0, 0)` | `0.56` | `0.31` | `(0.0052, 0.0056, 0.0065)` | `(0, 0, 0)` | `54.8` |

Notable retail behaviors from this sweep:

- Far-slice distance tracks density tightly: `84` units in sandstorm, `788` units in fog, and `3.7` to `45.9` km in clearer weather. `[capture]`
- In `noon-foggy`, authored sky color is exactly `(0, 0, 0)`: all fog illumination derives from the scalar sun term through `beta_M` (giving the beige tint `(0.333, 0.233, 0.15)`) plus small self-luminance, while the `0.67` gray share scatters zero light. `[capture]`
- In `noon-sandstorm`, color comes from both `beta_M` and the orange sky color `(0.209, 0.111, 0.0615)`. `[capture]`
- In `noon-sunny`, the blue scattering coefficient equals roughly `0.0012` per unit—about `35x` real air. `[capture]` `[inferred]`
- `night-foggy` is omitted from the table because the sweep froze in the preceding state. `[capture]`
- Deferred composition swaps shader variants by weather: `DR_VolFog_TppTonemap` (`0x2EA8F13F`) runs in clear/cloudy states, while rain, fog, and sandstorm select other deferred composite variants (`DeferredRenderingFilmic_VolFog` `0xC973024D`, `DR_TonemapRainFilter` `0xBDE1F4CD`, `DR_TonemapRainFilter_NoIR` `0x6E29F0AB`, `DR_VolFog_TppTonemap_MD` `0x59B44963`). `[capture]` `[shader]`

## 5. Lamp Glow Cards and Painted Light Shafts

Because the unmodified fog volume excludes local lights and shadow maps, retail supplements atmosphere with billboard sprite cards drawn in the transparent forward primitive pass. `[capture]` `[shader]`

### 5.1 Lamp Glow Cards (`Primitive_TppFxScattering*`)

Sixteen pixel shader hashes under `Primitive_TppFxScattering*` render textured cards whose opacity multiplies by `saturate(offset + m_materials[0].w)`. `[shader]` The value is a CPU material constant (labeled as fog color alpha in shader source names) rather than a fog-atlas lookup; the CPU producer (`TppFxScatteringMaterial::SetupMaterialModule`) is not traced. `[decompile]` `[inferred]`

### 5.2 Painted Canopy Light Shafts (`Prim_Poly_Softblend_DL_VF`)

The sunbeams beneath the African jungle canopy are not volumetric fog. `[capture]` In the African canopy capture, `11` draws of `Prim_Poly_Softblend_DL_VF` (PS `0x94C2F79B`, `18` indices each, `234` total) execute after the reflection pass (`LocalReflection`) and before post-processing. `[capture]` They render into the scene target with the scene depth-stencil bound, using additive blending (`One`, `One`), and every draw binds the same `128x128` `BC3` texture at `t0`. `[capture]` Its path hash is recorded in `src/games/mgsv/docs/DESIGN.md` as `0x156a2f9f5bd8f512` (confirmed at one location only). `[capture]`

These cards add orange streaks aligned loosely along the sun's direction across `55%` of the frame (mean `+6 / 255` in 8-bit copies), soft-clipped against nearer scene depth but completely blind to the cascade shadow maps. `[capture]` The same pixel shader (`0x94C2F79B`) also draws unrelated sprites in the same frame using other textures (radial glow `additive`, `4096x2048` and `2048x2048` alpha-blended sheets, and additional additive cards), so identifying the shaft cards requires checking shader hash `0x94C2F79B`, additive blending, and the specific `t0` texture identity. `[capture]`

At clear-weather African fog constants (`density = 0.001`, exposed sun term `0.72`, roughly half density in sun-lit terms, `g = 0.9` giving phase value roughly `0.37` at `20 deg` from the sun), single scattering over `50` units of sunlit path produces only about `0.72 * 0.0005 * 0.37 * 50 = 0.007` in exposed units—roughly one-tenth the brightness contributed by the painted cards. `[inferred]`

## 6. Verification Notes

`shaders.hpp`, `docs/render-map.html`, `atmosphere/fog/fog_volume.hlsli`, `fog_medium.hlsli`, and `fog_read.hlsli` match `VolFog_TppVolFog` (`0x99BEE81F` PS, `0x13EEB68B` VS), `Fog_DrawVolume` (`0xD76ECA29` PS), `Prim_Poly_Softblend_DL_VF` (`0x94C2F79B` PS), the `512x256` `32x4` grid of `16x64`-cell slices, `FOG_CLIP_SCALE = (16/15, 64/63)`, the exponential slice depth formula `2^(s / 128 / m_fogParam[1].x)`, all three scattering terms and phase constants (`0.0795774683` and `0.0596831031`), optical depth `pow(max(d - near, 0), power)`, transmittance `exp(-opticalDistance * density)`, self-luminance `materials[7].xyz * (1 - transmittance)`, normalization factor `m_fogParam[1].y`, and the retail clamp to `1.0`.
