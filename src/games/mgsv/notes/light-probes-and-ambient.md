# Light Probes, Sky Light, and Forward Ambient Lighting

This note documents how unmodified Metal Gear Solid V: The Phantom Pain (retail build 1.0.15.4, PE timestamp `0x6A4CB898`, image size `0xA01D000`, base `0x140000000`) stores and blends spherical-harmonic (SH) light probes, draws the sky light and SH sphere-map atlas, composites deferred ambient volumes and dynamic occlusion volumes, and supplies approximated ambient and local lighting to forward-rendered geometry, particles, and rivers. All addresses are RVAs relative to the executable base unless written as full `0x140...` virtual addresses. Provenance tags mark the source of each claim: `[decompile]`, `[shader]`, `[capture]`, `[game files]`, and `[inferred]`.

## 1. Sky Light Source and SH Coefficients

The engine drives the global sky light from baked spherical-harmonic tables indexed by time of day and weather ratio. `[decompile]` `tpp::ef::atmosphere::Atmosphere::UpdateSkyLight` (RVA `0x79ECC0`) runs from `Atmosphere::Execute` (`0x79E3A0`) only when dirty bit `0x20000` of `Atmosphere + 0x3E0` is set, indicating that time or weather changed. `[decompile]` It skips locations without a baked file. `[decompile]`

`TppAtmosphereBakedData::GetSHCoefficients` (`0x7C3550`) reads the key-time table at `baked + 0x18` (seconds since midnight), the key count at `baked + 0x20`, and the coefficient payload at `baked + 0x10`. `[decompile]` It brackets the current time between two keys (wrapping past midnight by adding `86400`), computes the linear interpolation fraction, and invokes `GetSHCoefficinetsByDivRatio` (`0x7C3620`) to blend between clear and cloudy sets using the weather ratio (`cloudiness` at `*(Atmosphere + 0x198) + 0x1E0`, driven by weather parameter `0x205`). `[decompile]` A single key disables time interpolation. `[decompile]` The resulting sky table in retail holds `19` time keys, adding `0.00`, `6.04`, `6.11`, `18.20`, and `18.27` hours beyond the probe files' `14` keys, and a single shared table object serves Afghanistan, Africa, and Mother Base. `[capture]` Each sky-table key contains a tenth entry that stores the sun color by day or a constant moon color `(27.6, 39.3, 55.9)` at night. `[inferred]`

`fox::gr::SphericalHarmonicsSkyLight::SetCoefficients` (`0x1F4330`) writes the nine resulting `float4` SH vectors to `*(light + 0x48) + 0x90`, scaling RGB by the atmosphere buffer's scale (`+0xA0`) while leaving alpha unscaled. `[decompile]` `UpdateSkyLight` is its only caller. `[decompile]` Three subsystems read those nine vectors:

- `SphericalHarmonicsLighting::ExecuteDrawSphereMap` (`0x2810D0`), which renders tile 0 of the SH sphere-map atlas for deferred sky lighting and specular fallback. `[decompile]`
- `fox::gr::Viewport::UpdateSkyLuminance` (`0x1BBB70`), which computes `0.282095 * dot(L0.rgb, (0.2127, 0.7152, 0.0722)) * SceneAtmosphereParameter+0x294` and caches it at `Viewport + 0x578` for the exposure meter's sky pixels. `[decompile]`
- `LightSearchService` / `createLightParams` (`0x2281E0`), which evaluates the type-4 global sky light for forward-rendered objects. `[decompile]`

The SH quadratic form evaluated by the sky tile matches L2 spherical harmonics exactly (fit error `1.5e-10`). `[capture]` Converting irradiance-over-pi SH coefficients to directional radiance multiplies each band by `pi / A_l`: `1` for `l = 0`, `1.5` for `l = 1`, and `4` for `l = 2`. `[capture]` At midday, deconvolved sky radiance reaches `(1866, 4961, 10754)` straight up and `(5276, 3067, 610)` straight down; L2 ringing produces negative radiance in `0%` to `8%` of directions (`7.8%` on the Afghanistan hillside). `[capture]`

## 2. Spherical Harmonic Probe Storage and Blending

### 2.1 File Entry Layout and Flags

Each probe's loaded coefficient entry stores packed records of nine `half4` vectors (`0x48` bytes per record), representing L2 SH for RGB plus a fourth scalar channel (sky visibility / open share). `[decompile]` `ConvertCoefficientsHalfVector4ToVector4` (`0x76A780`) unpacks half-float records to `float4`; the converter extends values beyond the normal `65504` FP16 ceiling when reading noon sky entries. `[decompile]` `[capture]`

Entry flags at `entry + 0x20` mirror the entity's `localFlags` at `TppLightProbe + 0x1F8`:

| Flag Bit | Name / Meaning | Effect on Record Layout |
|---|---|---|
| `0x01` | `enable24hSH` | Multiple time-of-day keys (`N = *(entry + 0x38)` at seconds `entry + 0x40`); otherwise `N = 1`. `[decompile]` |
| `0x02` | `enableWeatherSH` | Adds a cloudy key set of `N` records after the clear key set. `[decompile]` |
| `0x04` | `enableRelatedLightSH` | Appends a two-record lamp pair (`on` then `off`) after the sky/weather keys. `[decompile]` |
| `0x08` | Unnamed extra record | Counted by `loadLpsh` (`0x7C2C30`), unread by any identified function, and unused in Afghanistan, Africa, and Mother Base. `[decompile]` `[capture]` |
| `0x10` | `enableOcclusionMode` | Marks the probe dynamic occlusion-only (`SphericalHarmonicsLight::SetDynamic`, `0x1F43C0`). `[decompile]` |

Total records per probe entry equal `(bit2 + 1) * N + 2 * bit4 + bit8`. `[decompile]` Clear key `k` sits at index `k`; cloudy key `k` sits at `N + k`; the lamp `on` and `off` pair sit at `(1 + bit2) * N` and `(1 + bit2) * N + 1`. `[decompile]`

### 2.2 Time, Weather, and Lamp Blending

`TppLightProbeSet` (global at `0x2BED420`) stores current seconds of day (`+0x5C`, pending `+0x64`), weather ratio (`+0x58`, pending `+0x60`), dirty bits (`+0x68`), and a spin lock (`+0x20`). `[decompile]` `Atmosphere::Execute` feeds time via `SetTimeIndex` (`0x76BA70`) and cloudiness via `SetWeatherRatio` (`0x76BAF0`). `[decompile]` `UpdateAll` (`0x76BE80`) processes dirty probes time-sliced across frames using the slice index and count at `Atmosphere + 0x3EC/+0x3ED`. `[decompile]`

`TppLightProbeSet::CalcurateCoefficients` (`0x76A150`) computes each probe's nine live vectors by blending across weather (`cloudiness`) and time (linear between bracketing keys, wrapping at midnight) for all four channels, then adding the related-light pair to RGB only: `rgb += lamp_on * rate + lamp_off * (1 - rate)`. `[decompile]` The fourth channel receives no contribution from lamps. `[decompile]` When a linked lamp or switch changes state, `TppLightProbeBody::SetLightRate` (`0x762ED0`) updates `body + 0x104` (sum of related lights' rate times weight) and refreshes that probe immediately. `[decompile]`

In live retail memory dumps, this exact blending rule reproduces the active `SphericalHarmonicsLight` coefficients of all `384` Afghanistan probes and all `280` Africa probes to cosine `1.0` and scale `1.0`. `[capture]`

### 2.3 Measured Probe Populations and Behavior

Retail locations differ sharply in probe composition:

| Location | Baked Probes | Breakdown by Flags | Occlusion-Only Volumes |
|---|---|---|---|
| Afghanistan (`afgh`) | `384` (across `26` coefficient files) | `25` with flags `3` (24h + weather), `359` with flags `7` (+ lamps) | `61` `[capture]` |
| Africa (`mafr`) | `280` | `25` with flags `3`, `203` with flags `7`, `52` with flags `4` (lamp-only) | Not reported `[capture]` |
| Mother Base (`mtbs`) | `0` | None | `627` (color `0`, open rates `0.35..2.12`) `[capture]` |

All probe files in Afghanistan and Africa share `14` time keys: `4.73`, `5.40`, `5.73`, `6.08`, `6.53`, `7.52`, `10.37`, `14.17`, `17.07`, `17.78`, `18.24`, `18.58`, `18.90`, and `19.57` hours. `[capture]` Probe DC divided by sky DC holds a per-key median of `0.52..0.68` in Afghanistan and `0.45..0.67` in Africa throughout the day—even at `6.08` h when sun color is `0.3`—indicating probes represent local sky light scaled per location rather than strong direct sun bounce. `[capture]` `[inferred]` In cloudy weather, the baked cloudy sky table is roughly `1.9x` brighter than the clear sky by day, while cloudy probes are roughly `0.9x` the clear probes, leaving overcast interiors roughly half as bright relative to open ground as in clear weather. `[capture]` For lamp pairs, the `off` record is zero in every probe checked, and the `on` record is small (median DC `6%` in Afghanistan and `12%` in Africa relative to the `4.73` h base). `[capture]`

### 2.4 Entity Properties

`TppLightProbe::RegisterEntity` (`0x761830`) exposes `lightArea` (`+0x150`), `innerArea` (`+0x178`), `shCoefficientsData` (`+0x1A0`), `onLights` (`+0x130`), `offLights` (`+0x140`), `occlusionModeOpenRate` (`+0x1C8`), six `innerScale*` floats (`+0x1CC..+0x1E0`), `priority` (`+0x1E4`), `exposure` (`+0x1F4`), `localFlags` (`+0x1F8`), `shapeType`, `drawRejectionLevel`, `debugMode`, and `packingGeneration`. `[decompile]` Two effect-graph nodes also spawn runtime probes: `TppLightProbeShapeNode` (`0x7991D0`) and `TppLightProbeProgramEffectNode` (`0x793130`). `[decompile]` Debug enum modes include `DEBUG_CUBEMAP`, `DEBUG_SH_VALUE`, `DEBUG_SH_OCCLUSION`, `DEBUG_SH_WITH_SKY`, `DEBUG_SH_ONLY_COL`, `DEBUG_SH_ONLY_SUB_COL`, and `DEBUG_SH_ONLY_LIGHT_ALL`. `[decompile]`

## 3. SH Sphere-Map Atlas (`SH_SphereMap`)

Each frame, `SH_SphereMap` (PS `0x0E691525`, VS `0x49BA01E2`) renders `16x16` tiles into a `128x512` `RGBA16F` atlas (up to `64` tiles visible in a pass; `SelectedSHLightJob::Do` at `0x27F750` keeps the nearest `N` probes, reading `N` from parameter packet `+0x20`). `[capture]` `[decompile]` Tile `0` at viewport `(0, 0, 16, 16)` holds the global sky light; remaining tiles correspond to local baked probes (`0` at Mother Base, `2` at the sortie menu, `1` at the ACC, `57` on the Afghanistan hillside). `[capture]`

`BuildSphericalHarmonicsSphereMapsJob::SetOutputBuildSphericalHarmonicLightCommandsParameters` (`0x283B90`) and `SphericalHarmonicsLighting::RegisterDrawOnJob` (`0x281EF0`) schedule the tile draws. `[decompile]` For tile `0`, `PsWork` (`b7`) rows `0..11` store three `4x4` symmetric SH matrices (one per RGB channel), evaluated as `v^T * M * v` with `v = (-world.x, -world.z, world.y, 1)` and multiplied by `m_exposure.z` (`cPSScene` `b2` `c23.z`). `[capture]` Rows `12..15` (the sky-visibility matrix) and `16..27` (the sky slot) are zero for tile `0`. `[capture]` Dynamic occlusion-mode probes are skipped when building sphere-map tiles. `[decompile]`

**Unresolved contradiction between earlier captures and decompile notes:** Some capture notes state that every local probe tile's sky slot (`PsWork` rows `16..27`) equals tile 0's matrices (verified on all `57` hillside tiles) and that probe tiles output `local + saturate(alpha) * sky`. By contrast, reading `SphericalHarmonicsLighting::ExecuteDrawSphereMap` (`0x2810D0`) indicates tile `0` expands RGB with three matrices while each probe tile expands its own four channels (RGB plus alpha) with four matrices and adds no sky to the tile. Which behavior occurs on probe tiles in retail requires verifying `ExecuteDrawSphereMap` against a live tile-readback capture.

## 4. Hull Shapes and Deferred Volume Blending

The engine supports four convex probe volume shapes selected by the 16-bit `shapeType` index at `*(SphericalHarmonicsLight + 0xA0) + 0x156` (`GetShapeTypeIndex`, `0x1F3640`), populated by `TppLightProbeBody::SetupLight` (`0x763120`) and `createLightSource` (`0x766160`). `[decompile]` `LocalDrawSphereMap` (`0x307240`) reads the index at draw record `+0x18` and selects the corresponding pixel shader (indices above `3` fall back to `0`). `[decompile]`

| Kind | Executable Name | Hull Vertices | MultiBlend Shader | Occlusion Shader |
|---|---|---|---|---|
| `0` | `DEFAULT` (box) | `8` | `SSLighting2_SH_MultiBlend` (`0x4C4D58DA`) | `SSLighting2_SH_Occlusion` (`0xCF257ADB`) |
| `1` | `TRIALGULAR_PRISM` | `6` | `SSLighting2_SH_MultiBlend_Type1` (`0x265CB788`) | `SSLighting2_SH_Occlusion_Type1` (`0x5E9F953F`) |
| `2` | `SEMI_CYLINDRICAL` | `18` | `SSLighting2_SH_MultiBlend_Type2` (`0x0C682C5B`) | `SSLighting2_SH_Occlusion_Type2` (`0x308E6A87`) |
| `3` | `HALF_SQUARE` | `8` | `SSLighting2_SH_MultiBlend_Type3` (`0x2C2DD73B`) | `SSLighting2_SH_Occlusion_Type3` (`0xD1FDCD67`) |

The executable's exact spelling for kind 1 is `TRIALGULAR_PRISM`. `[decompile]` The vertex count table `[8, 6, 18, 8]` sits at RVA `0x21102B8`. `[decompile]` All four shapes share the same job, pass, and constant layout; only the hull mesh and the pixel shader's analytic box cut differ. `[decompile]` `[shader]`

For each probe volume, `Stencil_Dummy` first marks the volume's screen footprint, then the `MultiBlend` shader executes:

- It reads the half-resolution normal buffer (`t0`) and depth buffer (`t2`) at `samplePosition.xy / samplePosition.w + local_params[1].xy`, sampling with `g_samplerPoint_Wrap` (`s8`). `[shader]`
- Normal decode computes `xy = enc.xy * 2 - 1`, `z = enc.z^2 * 2 - 1`, `omzz = 1 - z^2`, and `n = float3(omzz * xy * rsqrt(dot(xy, xy) * omzz + 1e-7), z)`. `[shader]` The `+ 1e-7` literal (`0x33D6BF95` in all four retail shaders) prevents `NaN` sphere-map coordinates for normals facing directly toward or away from the camera. `[shader]`
- Local box coordinates `(-1..1)` are reconstructed from clip position and depth via `PsWork` (`b7`) rows `0..2` multiplied by `projection_param.z / (depth - projection_param.w)` (`cPSScene` `b2` `c21`). `[shader]`
- Edge fade computes `faded = min(saturate((1 - local) * materials[2].xyz), saturate((local + 1) * materials[3].xyz))` (`cPSMaterial` `b4`). `[shader]` Shape cuts multiply `faded`: Type1 clips against two 45-degree planes (`dot((0.707, -0.707, 0), local) >= 0` and `dot((-0.707, -0.707, 0), local) >= 0`); Type2 clips outside a cylinder (`length(local.xy + (0, 1)) < 0.981`); Type3 clips `local.y >= 0`. `[shader]`
- Weight equals `faded.x * faded.y * faded.z * materials[2].w`. `[shader]`
- Sphere-map lookup maps view-space normal to tile coordinates via `radius = sqrt(n.z * 0.5 + 0.5)`, `dir = normalize(n.xy)` (defaulting to `(1, 0)` when `length(n.xy) == 0`), and `uv = (-dir * radius * 0.40625 + 0.5) * local_params[0].zw + local_params[0].xy`, sampling `g_sphericalMaps` (`t3`) with `g_samplerLinear_Wrap` (`s10`). `[shader]`
- Output is `max(float4(sample.xyz * weight, 1 - weight), 0)`. `[shader]` Because the shader reads only `.xyz` from the sphere map and writes `1 - weight` to alpha, the deferred path ignores any fourth-channel sky-visibility value stored in the probe tile itself. `[shader]` `[decompile]`

Volume blending uses front-to-back compositing with independent blend disabled: color blends as `src * dstAlpha + dst`, and alpha blends as `src * dstAlpha`. `[capture]` Stencil tests `NotEqual 0` with mask `2` and `Replace`. `[capture]` The accumulated half-resolution probe sum is cleared in one command list, filled by the volume job in another, copied by `CopyRenderBuffer` to slot `t4`, and then consumed by the sky-light encode pass. `[capture]`

## 5. Dynamic Occlusion-Mode Volumes

Probes with `enableOcclusionMode` (`0x10`) act solely as darkening volumes rather than emitters. `[decompile]` `TppLightProbeBody::LocalUpdate` (`0x7607E0`) marks them dynamic (`bit 1` of `light + 0x48`) and zeroes all SH RGB coefficients, leaving only the first vector's alpha set to `occlusionModeOpenRate` multiplied by a scale constant. `[decompile]` They are excluded from sphere-map tile generation and drawn in a separate volume pass using the `SSLighting2_SH_Occlusion` shaders (`0xCF257ADB`, `0x5E9F953F`, `0x308E6A87`, `0xD1FDCD67`) into a dedicated half-resolution target. `[decompile]` Mother Base relies exclusively on these volumes (`627` occlusion-only volumes, zero baked probes). `[capture]`

## 6. Deferred Sky Light Encode (`SSLighting2_SH_SkyLight_Encode`)

After the probe volume sum is copied into `t4`, `SSLighting2_SH_SkyLight_Encode` (PS `0x4FBDBB39`, VS `0xEBEB9846`) runs before deferred lighting passes and overwrites the probe-sum render target with the final half-resolution ambient image: `(1 - mask) * lerp(sky(n), sum.rgb, 1 - saturate(sum.a))`. `[shader]` `[capture]` Because `sum.rgb` is already weighted by `weight` inside `MultiBlend`, partially covered pixels receive the probe's light multiplied by `(1 - a)` twice. `[capture]` `[shader]` Where `mask == 0` and the sky weight is `1`, the half-resolution ambient target matches `m_exposure.z * v^T * M * v` at the pixel's world normal: median ratios in captures are `1.004 / 1.001 / 0.998` at Mother Base 12:30 (`52%` of pixels, p10..p90 `0.89..1.11` due to `16x16` tile filtering), `0.997..0.998` at 2 am and in rain, `0.94..1.02` on the Afghanistan hillside (`10%`), `0.89..0.97` at the sortie menu (`2%`), and `1.19..1.32` inside the ACC (`0.5%`). `[capture]`

The sky tile draw executes before deferred light passes and binds the frame's `cPSScene` (`b2`) with the same camera and `m_exposure` used by the sun draw. `[capture]` A `BilateralUpscale2x2` pass subsequently upsamples the half-resolution ambient buffer. `[capture]`

## 7. Forward Ambient and Local Lighting (`LightSearchService` and `ApproximatedLight`)

Forward-rendered objects, lit particles, and rivers do not sample the deferred half-resolution ambient buffer; instead, the CPU computes an approximated light record per object on worker threads. `[decompile]`

### 7.1 `LightSearchJob` and Request Records

Two producers enqueue `fox::gr::dg::LightSearchJob` (`Do` at RVA `0x2D2950`, vtable `0x14211C2E8` slot 2) on `JobHolder::m_instance + 0x4E0`: `ModelRendering::CreateModelNeedLigthSearchJob` (`0x25AFB0`, once per view for eligible models) and `PrimitiveSetupLauncherJob::Do` (`0x2B7270`, once per primitive list). `[decompile]` Jobs execute concurrently across `fox::WorkerThread` pool workers (`0x2C1F0`). `[decompile]`

Each request record is `0x20` bytes (array at `job + 0x88 -> +0x08`, count at `+0x10`, `LightSearchService` at `+0x00`; packet offsets `+0x128`, `+0x130`, `+0x120`):

| Field | Models (`ModelSetupLauncher::Do`, `0x229E20`) | Model Arrays | Primitives (`PrimitiveSetupLauncherJob::Do`) |
|---|---|---|---|
| `+0x00` world matrix | `Model + 0x40` | Instance matrix, `0x40` stride | `Primitive + 0x40` |
| `+0x08` local AABB | `Model + 0x80` | Base model `+0x80` | `Primitive + 0xA0` |
| `+0x10` destination | `*(Model + 0x188 -> +0xA0) + 0x10` | Per instance, `0x60` stride | `*(Primitive + 0x100) + 0x70` |
| `+0x18`, `+0x19` masks | `0x0F`, `0x0F` | `0x0F`, `0x0F` | Low and high nibble of `Primitive + 0x15A` |

A model requests light search when bit `4` of `ModelResourceData + 0xAC` is set; a primitive requests it when `Primitive + 0x130 & 0x200000` is set. `[decompile]` The job transforms the local bounding box into world space via `BoundingBox::CreateWithBoundingBoxAndTransform` and queries at the bounding box's center, producing one ambient pair per whole model, per array instance, or per entire effect emitter batch (not per particle). `[decompile]`

### 7.2 `createLightParams` and Probe Evaluation

`LightSearchJob::Do` calls `LightSearchService::GetLightParamsIntersectOBB` (`0x227660`) when the view has neither selected local lights nor probes, or `createLightParams` (`0x2281E0`) otherwise, filling a `0x180`-byte stack `LightParams` struct: `+0x00` three local lights (`0x30` bytes each), `+0x90..+0xB0` strongest directional light (direction, color times `1 / pi`, extra vector), `+0xC0` up color, `+0xD0` down color, `+0xE0` nine blended SH coefficients, `+0x170` darkening multiplier, `+0x174` local light count, and `+0x17C` probe-in-range flag. `[decompile]`

Unlike the deferred path, `createLightParams` explicitly evaluates each probe's nine coefficients straight up and straight down using constants `0.282095`, `2 * 0.244301`, and `2 * 0.315392`, clamps at zero, and adds the sky light through the fourth channel: `up = sum_i w_i * (probe_i.rgb + probe_i.a * sky_up)`. `[decompile]` Up to three probes are sorted by priority (`probe + 0x150`), weighted front to back by `SphericalHarmonicsLightSource::GetWeightAtLocation` (`0x26CE80`), and normalized. `[decompile]` `GetWeightAtLocation` ignores `shapeType` and evaluates only the box and its inner scales, so forward objects sitting inside the cut-away half of a prism, half-cylinder, or half-square still receive that probe's light. `[decompile]` Probes whose float at `+0x158` is below `1` act as darkening volumes by multiplying the final `up` and `down` colors via `LightParams + 0x170`. `[decompile]`

### 7.3 `ApproximatedLight::SetLightSearchResult`

`fox::gr::dg::ApproximatedLight::SetLightSearchResult` (RVA `0x2DF000`, 843 bytes, leaf function with no outgoing calls) is the sole function packing `LightParams` into the `0x94`-byte `ApproximatedLight` output. `[decompile]`

| Output Offset | Content | Source in `LightParams` |
|---|---|---|
| `+0x00` (`xyz`) | `(up - down) * 0.5` (`w` preserved) | `up` (`+0xC0`), `down` (`+0xD0`) `[decompile]` |
| `+0x10` (`xyz`) | `(up + down) * 0.5` (`w` preserved) | Same `[decompile]` |
| `+0x20 + 0x20 * i` | Local light `i` position `xyz`, attenuation term `w` | `+0x30 * i` (`+0x00`, `+0x2C`) `[decompile]` |
| `+0x30 + 0x20 * i` | Local light `i` color `xyz` (`* 1/pi`), offset `w` | `+0x30 * i` (`+0x10`, `+0x20`) `[decompile]` |
| `+0x80` (`xyz`) | Per-light minimum distance | `+0x30 * i + 0x0C` `[decompile]` |
| `+0x90` | Local light count (`<= 3`; unused slots zeroed) | `+0x174` `[decompile]` |

When shaders upload these records:

- Forward models route through `DrawModelMacroPacket` (`0x2D6310`) -> `CommandBuffer::SetModelTransform` (`0x2D7B40`, bit 1) -> `SetApproximatedLightConstants` (`0x2D7700`), writing the ambient pair to `cb3` slots `0` and `1`, three lights to `cb3` slots `2..7`, and minimum distances to `cb5` slot `0xB`. `[decompile]`
- Primitives route through `BuildPrimitiveCommandsInstance::UpdateState` (`0x3065D0`), uploading `cb3` slots `0..7` from `drawParams + 0x70` when flag `0x200000` is set. `[decompile]` Objects without a record retain the `PluginAlphaModel::PreExec` default (slot `0 = 0`, slot `1 = 0.25` gray). `[decompile]`
- Lit effect materials setting `0x200000` are `LightInfluenceMaterial` (`0x1B500D0`), `TppLiquidMaterial` (`0x791F00`), `TppLiquidMaterial2` (`0x792690`), `TppFxSmokeMaterial` (`0x794780`), `TppFxGlassMaterial` (`0x794E00`), and `TppFxSpecularLightInfluenceMaterial` (`0x796A40`). `[decompile]` Unlit materials (constant, dynamic-luminance, distortion) never set it. `[decompile]`
- Rivers use the same path, except `tpp::ef::PrimRiverModelInstance::UpdateLightSearchPosition` (`0x6E5420`) replaces the river primitive's matrix with an identity matrix at the player's position plus `0.3` m up (unless instance byte `+0x14` is set), so a river's ambient pair samples the light near the player rather than over the water. `[decompile]` Oceans never use `ApproximatedLight`. `[shader]`

Other engine callers sharing `GetLightParamsIntersectOBB` or `createLightParams` (bypassing `SetLightSearchResult`) are `UpdateSkyModel` (`0x736220`), `GenerativeCloudsManagerImpl::Update` (`0x737D70`), `Utility::GetSunLight` (`0x6AD890`), `GetExternalParameters` (`0x6BA860`), `DominantLightSearchJob::Do` (`0x79A5C0`), `WormholeModelShader::UpdateMaterial` (`0x6C3B10`), and `fox::demo::Utility::GetLuminance` (`0x1AF0DE0`). `[decompile]`

## 8. Verification Notes and Discrepancies

- **Probe tile sky-slot contradiction**: As noted in Section 3, `SSLighting2_SH_MultiBlend_0x4C4D58DA.ps_5_0.hlsl` reads only `.xyz` from `g_sphericalMaps` (`t3`) and writes `1 - weight` in alpha. `src/games/mgsv/atmosphere/sky/game_light.hpp` copies only `PsWork` rows `0..11` from tile `0` and does not inspect rows `16..27` on probe tiles.
- **Verified RVAs and fields**: `build.hpp` verifies `SPHERICAL_HARMONICS_CALCULATE_LIGHT_VOLUME` (`0x27EF80`), `SPHERICAL_HARMONICS_REGISTER_DRAW_ON_JOB` (`0x281EF0`), `SPHERICAL_HARMONICS_SET_OUTPUT` (`0x283B90`), `SPHERICAL_HARMONICS_VOLUME_VERTEX_COUNTS` (`0x21102B8` = `[8, 6, 18, 8]`), `APPROXIMATED_LIGHT_SET_SEARCH_RESULT` (`0x2DF000`), and `APPROXIMATED_LIGHT_AMBIENT_MEAN` (`+0x10`). Shader hashes `0x0E691525`, `0x4FBDBB39`, `0x4C4D58DA`, `0x265CB788`, `0x0C682C5B`, and `0x2C2DD73B` match `shaders.hpp` and `docs/render-map.html`. Probe-loading symbols (`loadLpsh`, `CalcurateCoefficients`, `TppLightProbeSet`) are outside `build.hpp` and rely on decompile/runtime-dump provenance.
- **Unverified edge items**: `SelectedSHLightJob::Do`'s exact cap value `N`, the purpose of flag bit `0x08`, whether `LightSearchJob` runs for secondary mirror/reflection viewports, and runtime confirmation of the river's player-relative lookup remain unverified.
