# Scene Exposure, Eye Adaptation, and Fog Exposure

This note documents how unmodified Metal Gear Solid V: The Phantom Pain (retail build 1.0.15.4, PE timestamp `0x6A4CB898`, image size `0xA01D000`, base `0x140000000`) computes scene exposure (`g_psScene.m_exposure`), runs automatic eye adaptation using the diffuse light accumulation buffer, applies the authored `TWPF` exposure tables, calculates a separate exposure for volumetric fog, and pre-exposes or cancels exposure in specific forward and particle shaders. All addresses are RVAs relative to the executable base unless written as full `0x140...` virtual addresses. Provenance tags mark the source of each claim: `[decompile]`, `[shader]`, `[capture]`, `[game files]`, and `[inferred]`.

## 1. Scene Exposure (`g_psScene.m_exposure`, `b2 c23`)

### 1.1 Register Packing and Writers

The engine packs scene exposure into `cPSScene` (`b2`) register `c23` (`m_exposure`, constant ID `0x172`, where the high nibble selects vector index `23` and the low nibble selects cbuffer slot `2`). `[decompile]` `[shader]` Every frame inside `fox::gr::Render::buildRendering` (RVA `0x1BEEC0`), the renderer runs `DgDx11::InitViewport` (vtable `+0x60`, call at `0x1BF15B`), pushes `0x142` (`m_eyepos`, `c20`), `0x182` (`m_fogParam`, `c24`), and `0x1B2` (`m_fogColor`, `c27`), and then pushes `0x172` from `fox::gr::Viewport::GetExposureParam` (`0x1BA450`, called at `0x1BF329` / `0x1BF33C`) before executing any viewport plugins. `[decompile]` Render types `5` and `6` push `(1, 1, 1, 1)` instead. `[decompile]` `PluginPrimitiveUnfiltered::PreExec` (`0x1E8ED0`) is the only other retail writer of `0x172`, pushing `(1, 1, 1, 1)` for its unfiltered primitives. `[decompile]`

`Viewport::GetExposureParam` computes:

- `E = add(EV) + comp + EV`, where `EV` is stored at `vp + 0x594`, `comp` (`exposureCompensation`) is at `vp + 0x5A0`, and `add(EV)` is evaluated by `Camera::AdaptiveAddExpCompParameter::GetAdaptiveAddExpComp` (`0x1BA240`) over the three-point table at `vp + 0x728`. `[decompile]`
- `m_exposure.x = 2^E / g_lightingColorScale`. `[decompile]`
- `m_exposure.y = g_lightingColorScale`. `[decompile]`
- `m_exposure.z = 2^E` (the multiplier applied directly to unexposed lights across deferred and forward shaders). `[decompile]` `[shader]`
- `m_exposure.w = *(vp + 0x5B4)` (initialized to `0` by `Viewport::Viewport` at `0x1B7EE0`, with no other writer found). `[decompile]`

In the executable image, `g_lightingColorScale` (`0x29E50FC`) stores `4.0`. `[game files]` Its only writer (`SetLightingColorScale` at `0x1BB2C0`) is called from obfuscated code at `0x3E939F0`, so the runtime value is not statically verified. `[decompile]`

### 1.2 EV State Storage and Writers

`fox::gr::Viewport::SetExposure` (`0x1BB1E0`) is the sole writer of `vp + 0x594` (`EV`). `[decompile]` It copies the outgoing EV into `vp + 0x6EC` and writes a five-entry history ring buffer at `vp + 0x6B8` (current index at `vp + 0x6CC`). `[decompile]` Callers are `PluginTonemap::LightAdaptation` (`0x1FC380`, the primary gameplay path), `PluginSettingsBody::Update` / `ResetPlugins` (which pins EV to `0` when tone mapping is disabled), and sub-viewports such as mirrors, avatar photos, cigarette smoke, and the texture drawer. `[decompile]`

### 1.3 Lighting-to-Exposure Convention

Across deferred sun, moon, local light, sky, and forward lit shaders, unexposed light colors represent irradiance divided by pi (`E / pi`), and shaders multiply directly by `m_exposure.z` without an additional `1 / pi` factor. `[shader]` `[capture]` Measured `m_exposure.z` values span several orders of magnitude: roughly `7.38e-5` at Mother Base 12:30 (clear midday sun `(25086, 22379, 17435)`), `2.4e-4` on the Afghanistan hillside (log2 `-12.0`, roughly EV `-10.6` with `add = -1.4`), and `0.0545` at Mother Base 2 am (log2 `-4.2`, roughly EV `-2.4` with `add = -1.8`; moon `(2.64, 3.75, 5.34)`). `[capture]` `[inferred]`

## 2. The Light Meter and Automatic Adaptation

### 2.1 GPU Luminance Metering (`Tonemap_Lum_Lacc`)

`TonemapFilterDx11::Draw` (`0x30C8A0`), invoked first inside `PluginTonemap::MainExec` (`0x1FC610`), runs the GPU metering chain:

1. `CopyRenderBuffer` copies the source buffer into `EXPOSURE_SOURCE` (`TonemapResources + 0x84`, StrCode64 `0x80726D23BE27`, allocated at `rendererSize / 4`: `480x270` at 1080p, `960x540` at 4K). `[decompile]` `[capture]` When `isLightAdaptationFromACC` (`0x1BC150`) is true—which retail enables via `GrPluginSettings` flags `3599` (bit 9 `isLightAdaptationFromLACC`)—the source is the resident diffuse light accumulation buffer `LIGHTACC_DIFFUSE` (`0x29E6B50`, resource `2196` in captures). `[decompile]` `[game files]` `[capture]` Otherwise, the source is the current scene color (Dg slot `+0x528`). `[decompile]`
2. `Tonemap_Lum_Lacc` (StrCode64 `0x619264E92F7F`; PS `0x96BE4659`, VS `0x972C9016`) reads `EXPOSURE_SOURCE` at `t0` and `SHRINK_HALF_DEPTH` (`rendererSize / 2`, `1920x1080` at 4K) at `t1`, writing a `128x128` `RGBA16F` luminance target (`TonemapResources + 0x80`). `[decompile]` `[shader]` `[capture]` The non-ACC path uses `Tonemap_Lum` (`0x3782ED263980`). `[decompile]`
3. For geometry pixels (reverse-Z depth > `0`), `Tonemap_Lum_Lacc` computes `max(0, dot(rgb, (0.2125, 0.7154, 0.0721)))` at a point sample offset by `m_localParam[3]`. `[shader]` Because `LIGHTACC_DIFFUSE` receives only sun, moon, and local direct lights (no albedo, no specular, no forward surfaces), the meter measures incident diffuse irradiance arriving on opaque geometry. `[capture]` No draw modifies `LIGHTACC_DIFFUSE` between the sun pass and the `CopyRenderBuffer` copy. `[capture]`
4. For sky pixels (depth `== 0`), the shader substitutes `m_localParam[2].x = m_exposure.z * *(vp + 0x578)`. `[shader]` `[decompile]` `Viewport::UpdateSkyLuminance` (`0x1BBB70`) sets `vp + 0x578` to `0.282095 * dot(SH_sky_L0.rgb, (0.2127, 0.7152, 0.0722)) * SceneAtmosphereParameter+0x294`, where `+0x294` comes from `TppAtmosphere.skyLightLuminanceScale` (entity `+0x278`, copied in `TppAtmosphereBody::UpdateSkyParameters` `0x774BB0`). `[decompile]` Thus the meter never samples the drawn sky dome pixels. `[decompile]` Observed `m_localParam[2].x` sky constants across captures are `0.37` (`mb_2am`), `0.75` (`hillside`), `0.81` (`mb_rain`), `0.91` (`mb_refl`), `0.98` (`fulton`), `1.13` (`mb_1230`), `1.33` (`sortie`), `1.95` (`africa_shafts`), `2.32` (`mb_nossr`), and `3.89` (`acc_gold_rain`). `[capture]` Alpha output is always `1`. `[shader]`
5. `blur_box2D` (`0x84C4B5E89C93`) reduces the `128x128` image into the current `32x32` `RGBA16F` ring target `vp + 0x658[ring]` (named `<viewport>_LUMINANCE_<n>`, four slots created by `Viewport::InitLuminance` `0x1BAC30`), then copies it to staging texture `vp + 0x648[ring]`. `[decompile]`

### 2.2 CPU Readback and Adaptation Step

Once per viewport per frame inside `DgDx11::InitViewport` (`0x249BE0`), the engine advances the ring index (`vp + 0x6F0 = (vp + 0x6F0 + 1) & 3`) and calls `Viewport::UpdateAverageLuminance` (`0x1BB760`) followed by `UpdateSkyLuminance`. `[decompile]` `UpdateAverageLuminance` maps the `32x32` staging buffer and writes `vp + 0x4E0`:

`L = exp(sum(min(ln(R + 2) * A, maxLum)) / sum(A)) - 2` `[decompile]`

Here `maxLum` sits at `Dg + 0xAC` (`maxLuminanceValue = 1.4` in retail `GrPluginSettings`, overriding the code default `32`), clamping each metered sample at `R <= e^1.4 - 2 = 2.06`. `[decompile]` `[game files]` Because `A` is always `1`, `L` is an offset geometric mean. `[decompile]` Advancing a four-entry ring before reading gives the meter four frames of latency relative to the current frame's `Draw`. `[decompile]` `[inferred]`

`PluginTonemap::LightAdaptation` (`0x1FC380`) then updates `EV`:

- `EV0 = clamp(vp.EV, minEV, maxEV)` `[decompile]`
- `s = 2^-(add(EV0) + comp)` `[decompile]`
- `target = clamp(log2(key + 0.001) - log2(s * L + 0.001) + *(desc + 0x74) + EV0, minEV, maxEV)` (where `*(desc + 0x74)` is `0`) `[decompile]`
- `dt = clamp(*(camera + 0x130), 0.001, 0.1)` (the running mean frame time `(dt * 59 + frame) / 60` maintained by `CameraSelector::Act` `0x437B60`) `[decompile]`
- `step = ((target - EV0) - 0.75 * (EV[n - 2] - EV[n - 5])) * 0.5 * 1.19994 * tonemapSpeed * dt` `[decompile]`
- `EV = EV0 + clamp(step, -1.44, +1.44)` (`g_tonemapExposurePropotionalLimit` at `0x29E5674` = `1.44`, spelling matches executable) `[decompile]`

Because the meter reads an already-exposed buffer, `s * L = 2^EV * L_scene`, so `target` converges to `log2(key / L_scene)`: neither `comp` nor `add(EV)` feeds back into the steady-state adaptation target. `[inferred]` The `-0.75 * (EV[n - 2] - EV[n - 5])` term compensates for recent EV changes that the four-frame-delayed meter reading has not yet observed. `[decompile]` At retail `tonemapSpeed = 6` and 60 fps, the per-frame gain is roughly `0.06` (time constant about `0.28` s). `[inferred]`

### 2.3 Ordering Within a Frame

Within one viewport frame, the sequence is: (1) `InitViewport` reads the meter written four frames earlier and copies camera exposure parameters; (2) `buildRendering` pushes `cPSScene.m_exposure` (`0x172`) from the EV computed at the end of the previous frame; and (3) scene, sky, forward, and post plugins execute, ending with `PluginTonemap::MainExec` running `Tonemap_Lum_Lacc` and `LightAdaptation`. `[decompile]` `[inferred]` `m_exposure` is never re-pushed after `LightAdaptation`, so the sky draw, deferred lighting, forward draws, and the meter's own sky substitute all share the exact same EV for the entire frame. `[decompile]`

## 3. Authored Exposure Inputs (`TWPF` and `GrPluginSettings`)

### 3.1 Parameter Plumbing from Weather Files to Viewport

`DgDx11::InitViewport` selects exposure limits, compensation, key table, and adaptive add table from `gr::Camera` (`vp + 0x570`) when bit `3` of `camera + 0x100` (`useDefaultExposureValue`) is clear, or from `Dg` defaults otherwise. `[decompile]` `CameraSelector::Act` (`0x437B60`) copies those fields from `gk::Camera` (`+0x54..+0x5C`, `+0xB0..+0xDC`, `+0xE5`), which `PlayerCameraImpl::PostUpdate` (`0x1115ED0`) populates via `WeatherController2Impl::AdaptParameterToCamera` (`0x9AEB60`, cutscene cameras use `tpp::gk::CopyWeatherParam` `0x5B5680`):

| `TWPF` Parameter | `CameraInterface` | `gk::Camera` | `gr::Camera` | `Viewport` | Meaning |
|---|---|---|---|---|---|
| `0x301` | `+0x24` | `+0x54` | `+0x170` | `+0x598` | `minExposure` (EV) `[decompile]` |
| `0x302` | `+0x28` | `+0x58` | `+0x174` | `+0x59C` | `maxExposure` (EV) `[decompile]` |
| `0x304` | `+0x2C` | `+0x5C` | `+0x178` | `+0x5A0` | `exposureCompensation` `[decompile]` |
| `0x309` | `+0x84` | `+0xB4` | `+0x1A8..` | `+0x710..` | Key value (`+0x80` / `+0x710` = `-99`) `[decompile]` |
| `0x30F`, `0x30E` | `+0x98`, `+0x9C` | `+0xC8`, `+0xCC` | `+0x1C0`, `+0x1C4` | `+0x728`, `+0x72C` | Add curve `(EV_0, add_0)` `[decompile]` |
| `0x311`, `0x310` | `+0xA0`, `+0xA4` | `+0xD0`, `+0xD4` | `+0x1C8`, `+0x1CC` | `+0x730`, `+0x734` | Add curve `(EV_1, add_1)` `[decompile]` |
| `0x313`, `0x312` | `+0xA8`, `+0xAC` | `+0xD8`, `+0xDC` | `+0x1D0`, `+0x1D4` | `+0x738`, `+0x73C` | Add curve `(EV_2, add_2)` `[decompile]` |

`Viewport::GetAdaptiveKeyValue` (`0x1BA2D0`) returns `vp + 0x714` when `vp + 0x710 < -90` (true for all observed writers, which write `-99`), else `vp + 0x71C`. `[decompile]` The `add(EV)` table has descending EV knots: it clamps to `add_0` above `EV_0`, clamps to `add_2` below `EV_2`, and interpolates linearly between knots. `[decompile]` After reading weather parameters, `PlayerCameraImpl::PostUpdate` adds offsets from two unidentified player effect interfaces (likely goggles/night-vision/damage) to `exposureCompensation`; while either is active, it overrides `min`/`max`, sets `key = 1`, and substitutes the add table `(-16, 0), (0, 0), (0, 4)`. `[decompile]` `[inferred]`

When no `TWPF` is active (`useDefaultExposureValue` set), `Dg` falls back to `GrPluginSettings` (`resident_common_sky.fox2`, applied by `PluginSettingsBody::Update` `0x1C57310`): `exposureCompensation = 0`, `minExposure = -15`, `maxExposure = 0`, `keyValue = 0.2`. `[game files]` `[decompile]` Always-active `GrPluginSettings` values are `tonemapSpeed = 6` (`PluginTonemap + 0xA4`), `maxLuminanceValue = 1.4` (`Dg + 0xAC`), and flags `3599` (enabling tonemap, bloom, motion blur, depth of field, `isLightAdaptationFromLACC`, decals, and `isShrinkSHBuffer`). `[game files]`

### 3.2 Authored `TWPF` `default` Tag Values

In the location climate files (`<loc>_climateSettings_dx11.twpf`), every exposure parameter under the `default` tag has a single key at `00:00`—nothing varies by time of day. `[game files]` Apparent time-of-day exposure variation comes entirely from automatic eye adaptation reacting to the changing lit scene, which also causes the brightness spike at twilight when authored sky radiance rises relative to dim ground lighting. `[inferred]`

| Parameter (`default` tag) | Afghanistan (`afgh`) | Africa (`mafr`) | Mother Base (`mtbs`) |
|---|---|---|---|
| `minEV` (weather 0 / others) | `-14.7` / `-14.5` | `-14.7` / `-14.5` | `-14.7` / `-14.5` `[game files]` |
| `maxEV` (weather 0 / others) | `0.5` / `0` | `0.5` / `0` | `0.5` / `0` `[game files]` |
| `exposureCompensation` | `0` | `0` | `0` `[game files]` |
| `key` | `1` | `1` | `1` `[game files]` |
| `(EV_0, add_0)` | `(-4, -3.7)` | `(-4, -2.6)` | `(-4, -1.8)` `[game files]` |
| `(EV_1, add_1)` | `(-11.5, -1.1)` | `(-11.5, -0.7)` | `(-11.5, -1.0)` `[game files]` |
| `(EV_2, add_2)` (non-rain / weather 2) | `(-13.5, 0 / -1.1)` | `(-13.5, 0.3 / -0.3)` | `(-13.5, -0.1 / -0.6)` `[game files]` |

Area tags selected by trap volumes override these values (for example `exposureAdd_1` shifts `add_0` to `-3.1 / -2.0 / -1.2`, and `exposureSub_1` shifts `add_2` to `-0.4 / -0.1 / -0.5`; indoor, space, heli, and facility tags supply their own entries). `[game files]` Only the debug tag `probe_check` carries time-of-day keys, pinning `min = max` at `-4` (night), `-13` (day), and `-5..-11` across dawn (`04:44..07:31`) and dusk (`17:04..19:34`). `[game files]`

Other systems read exposure without writing it: `ColorCorrectionController::UpdateParameters` (`0x6B5F50`) reads `vp + 0x594 / +0x5A0` to blend LUTs by exposure, and `TonemapValueHolder` (`TppTonemap` threshold/range) configures the tone curve for sky, ocean, and cloud materials rather than exposure. `[decompile]`

## 4. Separate Volumetric Fog Exposure (`GetExternalParameters`)

Volumetric fog does not expose its lighting directly by `m_exposure.z`. `[decompile]` Instead, `tpp::ef::impl::GetExternalParameters` (RVA `0x6BA860`) computes an independent fog exposure and writes it to offset `+0x50` of its external parameters output struct (instruction `+0x137`):

`fogExposure = 2^(ev + k * y(ev))` `[decompile]`

Here `ev = log2(m_exposure.z) = EV + comp + add(EV)`, and `y(ev)` is interpolated from a three-point offset table copied by `FogMediator::Update` (`0x6B8920`) from `TWPF` parameters `0x10D..0x112` (`GlobalVolumetricFogParam` `exposureOffsetTargets` / `exposureOffsetValues`). `[decompile]` `[game files]` The table is identical across Afghanistan, Africa, and Mother Base in every weather:

- Daytime (`06:32` to `17:47`): targets `(-2, -12, -14)` with offset values `(-12, -2, 0)`. `[game files]` For any scene `ev` in `[-14, -2]`, `ev + y(ev) = -14`, holding daytime fog exposure constant at `2^-14 = 6.104e-5` regardless of camera adaptation. `[game files]` `[capture]`
- Nighttime (`18:35` to `05:44`): targets `(0, -4, -10)` with offset values `(-10, -4, 0)`. `[game files]` Transitions between the day and night tables interpolate linearly in time. `[game files]`

Runtime measurements in Afghanistan confirm `fogExposure = 6.104e-5` (`2^-14`) across both outdoor yard and dim interior cameras at 12:00 (clear, cloudy, rain) and 07:00 (clear, cloudy), and night values matching the table to two decimal places: at 02:00 clear, `2^-8.94` (yard, scene `2^-6.81`) and `2^-8.40` (room, scene `2^-3.21`); cloudy, `2^-9.18` and `2^-8.31`; rain, `2^-8.86` and `2^-8.15`. `[capture]`

Consequently, the ratio `c = fogExposure / m_exposure.z` shifts dramatically between bright outdoors and dark interiors:

| Time / Weather (`afgh`) | `c` (Yard) | `c` (Interior Room) |
|---|---|---|
| 12:00 clear | `0.92` | `0.07` `[capture]` |
| 12:00 cloudy | `0.83` | `0.07` `[capture]` |
| 12:00 rain | `0.61` | `0.06` `[capture]` |
| 07:00 clear | `0.30` | `0.05` `[capture]` |
| 07:00 cloudy | `0.27` | `0.04` `[capture]` |
| 02:00 clear | `0.23` | `0.03` `[capture]` |
| 02:00 cloudy | `0.32` | `0.10` `[capture]` |
| 02:00 rain | `0.21` | `0.05` `[capture]` |

At Mother Base, measured `c` values are `0.63` (12:00 cloudy), `0.58` (12:00 rain), and `0.09` (02:00 rain). `[capture]` This decoupling keeps fog brightness nearly constant within a weather state even when the camera adapts into a dark room, preventing indoor views from amplifying distant exterior haze. `[decompile]` `[capture]`

## 5. Shaders That Pre-Expose or Cancel Exposure

Different classes of forward models, particles, and sky elements handle `m_exposure.z` in distinct ways:

- **Dynamic-luminance self-lit particles (`_DL` shaders, flames, sparks, embers, glows)**: Effects authored with `FxDynamicLuminanceMaterialNode` (`FX_SELF_LIT_SETUP_MATERIAL` at `0x1B519C0`) specify screen-relative brightness rather than physical cd/m2. `[decompile]` `[shader]` Their vertex shaders divide exposure out into `params.x` and `params.y` (brightness and exposure whose product remains constant across adaptation), and the pixel shaders multiply `particle.rgb *= input.params.x * input.params.y` without reading `m_exposure.z`. `[shader]` This family comprises `Prim_Poly_FastDraw_DL` (`0x15E45F7D`), `Prim_Poly_FastDraw_DL_VF` (`0x07EFBA51`), `Prim_Poly_Softblend_DL` (`0x0F9A3B02`), `Prim_Poly_Softblend_DL_VF` (`0x94C2F79B`), `Prim_Poly_TexAnmSoftBlend_DL` (`0xDE2EC2B4`), `Prim_Poly_TexAnmSoftBlend_DL_VF` (`0x866654FD`), `Prim_Trail_Softblend_DL` (`0x6CD83BDE`), `Prim_Trail_Softblend_DL_VF` (`0xFD4DF766`), and `Primitive_TppFxFire` (`0x3C0926F2`, twin `0x5102BECC`). `[shader]`
- **Physical-luminance constant particles (`FxConstantMaterialNode`)**: Particles using `FxConstantMaterialNode` (`FX_CONSTANT_SETUP_MATERIAL` at `0x1B4E1C0`) author luminance in cd/m2 (stored in `g_psObject.m_localParam[3].x`) and multiply by `m_exposure.z` rather than pre-dividing it out. `[decompile]` `[shader]`
- **Emissive forward models (`fox3dfw_constant*`)**: Models such as night lamps author `SelfColor * SelfColorIntensity` (typically `2500` at Mother Base at night, occasionally `30000` or `80..2000` on distant markers) as unexposed intensity scaled by the scene's exposure. `[capture]`
- **Unfiltered primitives (`PluginPrimitiveUnfiltered::PreExec`)**: Push constant `m_exposure = (1, 1, 1, 1)` into `b2 c23`, bypassing scene exposure altogether. `[decompile]`
- **Lit particles, glass, liquids, and rivers**: Read `m_exposure.z` directly in pixel shaders to expose sun, lamp, and ambient inputs (`particle.hlsli`, `lit_particle.hlsli`, `liquid.hlsli`, `glass.hlsli`, `ocean.hlsli`). `[shader]`
- **Sky disc sprite**: The sky vertex shader computes `BoundedExposure = exposure * (1 - 0.5 * saturate((log2(exposure) + 8) / 2.5))` from `cb2[23].z` to attenuate the sun/moon sprite at high exposures. `[shader]`
- **Volumetric fog (`VolFog_TppVolFog`)**: Bakes `fogExposure` into its material sun term and sky color on the CPU before drawing the fog atlas, rather than multiplying by `cPSScene.m_exposure.z` in the pixel shader. `[decompile]` `[capture]`

## 6. Verification Notes and Discrepancies

- **Time-of-day exposure keys**: Every `TWPF` `default` exposure key sits at `00:00` only; only the debug tag `probe_check` carries multiple time keys.
- **`EXPOSURE_SOURCE` dimensions**: `rendererSize / 4` (`480x270` at 1080p in `docs/render-map.html`, `960x540` at 4K).
- **Verified RVAs and offsets**: `build.hpp` verifies `FOG_EXTERNAL_PARAMETERS` (`0x6BA860`), `FOG_EXTERNAL_PARAMETERS_EXPOSURE` (`+0x50`), `FX_SELF_LIT_SETUP_MATERIAL` (`0x1B519C0`), and `FX_CONSTANT_SETUP_MATERIAL` (`0x1B4E1C0`). `cPSScene.m_exposure` at `b2 c23` matches `rendering/game_shader_common.hlsli` and `atmosphere/sky/game_light.hpp`. `Tonemap_Lum_Lacc` (`0x96BE4659` PS, `0x972C9016` VS) matches `docs/render-map.html`.
- **Unverified obfuscated/runtime items**: The runtime value of `g_lightingColorScale` (`0x29E50FC`, file value `4.0`, obfuscated writer at `0x3E939F0`), the retail body of `gr::SetKeyValue` (`0x1BB280`), the exact identities of the two player effect interfaces inside `PlayerCameraImpl::PostUpdate`, and direct memory confirmation of `EV`, `L`, and `key` during gameplay remain unverified.
