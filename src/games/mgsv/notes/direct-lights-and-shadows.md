# Direct Lights, Shadows, and Draw Distance

This note documents how unmodified Metal Gear Solid V: The Phantom Pain (retail build 1.0.15.4, PE timestamp `0x6A4CB898`, image size `0xA01D000`, base `0x140000000`) renders directional and local direct lights, manages shadow atlases and face culling, steps the sun and moon, clips local-light volumes, and controls level of detail and draw distance. All addresses are RVAs relative to the executable base unless written as full `0x140...` virtual addresses. Provenance tags mark the source of each claim: `[decompile]`, `[shader]`, `[capture]`, `[game files]`, and `[inferred]`.

## 1. Directional Light and Cascade Shadow Atlas

### 1.1 Two-Draw Architecture and Stencil Masking

The engine draws the active directional light (the sun by day, or the moon at night) as one light split across two deferred passes separated by stencil volume draws. `[capture]` First, `SSLighting2_Stencil` renders a 36-index box covering the shadow cascade frustums into the stencil buffer. `[capture]` Next, the shadowed directional shader executes: `SunLight_DL_CS_ES` (`0x5AFD2E17`) in clear weather or `SunLight_DL_CS` (`0xFB8F891F`) in rain. `[capture]` `SSLighting2_Stencil` then renders a full-screen quad, followed by the unshadowed directional shader: `SunLight_DL_ES` (`0x712F7222`) in clear weather or `SunLight_DL` (`0xB067B01D`) in rain. `[capture]` Both directional draws carry identical `cPSLight` (`b3`) constants and test `(stencil & 0xA) == 0xA`. `[capture]` The two stencil regions never overlap, every geometry pixel belongs to exactly one region, and no pixel outside the active region changes in either light target. `[capture]` The unshadowed draw simply shades the same light beyond the cascade box. `[capture]`

Other directional pixel shader variants present in the retail catalog are `SunLight_ES` (`0x34B04FB1`, sky-reflection-only without direct light), `SSLighting2_Sun_LargestCascade` (`0x0C708B4B`, which blends cascade shadows into a world shadow mask bound at `t13`). `[shader]`

### 1.2 Atlas Layout, Format, and Filtering

The directional shadow map is a single `8192x8192` `D24S8_TYPELESS` atlas partitioned into four `4096x4096` quadrant tiles, one per cascade. `[capture]` Shaders bind the atlas at pixel shader slot `t3` through a depth-readable shader resource view (`R24_UNORM_X8_TYPELESS` inferred for D3D11 views of `D24S8_TYPELESS`, reported as D24S8 by RenderDoc) and sample it with comparison sampler `s15`. `[shader]` `[capture]` `[inferred]` Depth is reversed so larger values lie nearer the light. `[shader]`

All four cascades render every frame in typical gameplay, though the Aerial Command Center (ACC) renders only three cascades, leaving tile 3 at its clear value with cascade scales `1`, `1.17`, `1.13`, and `1.11`. `[capture]` In an inspected midday frame, the four cascades span roughly `13.2`, `31.8`, `64.9`, and `122.9` game units, yielding texel sizes of `0.003`, `0.008`, `0.016`, and `0.030` units. `[capture]`

Scene constants bind at `b2` (`cPSScene`, 30 `float4` vectors, 480 bytes): `m_shadowProjection` occupies `c12..c15`, `m_shadowProjection2` occupies `c16..c19`, `m_eyepos` is `c20`, `m_projectionParam` is `c21`, `m_viewportSize` is `c22`, `m_exposure` is `c23`, `m_fogParam[0..2]` are `c24..c26`, `m_fogColor` is `c27`, `m_cameraCenterOffset` is `c28`, and `m_shadowMapResolutions` is `c29`. `[shader]` `[capture]` Using row-vector multiplication (`mul(float4(viewPos, 1), M)`), the shader projects view-space positions via `q = mul(float4(viewPos, 1), m_shadowProjection).xyz`. `[shader]` Cascade 0 uses `q` directly; cascades 1 through 3 transform `q` by `q * m_shadowProjection2[i - 1].w + m_shadowProjection2[i - 1].xyz`, where each row holds an XYZ offset and a W scale. `[shader]` Stored depth is `(1 + q.z) * m_shadowProjection2._m30` (`c16.w` in column-major layout). `[shader]`

Cascade selection checks cascade 0 against an inner square edge of `1 - 8 / resolution`. `[shader]` When `m_shadowProjection2._m33` (`c19.w`) is nonzero, cascades 1 and 2 enable dithered border blending by shrinking their selection boundary by up to a quarter of the tile via screen-space noise from `g_RandomTexture` (`t12`, sampled at `screenTexCoord / 32`). `[shader]` Cascade 3 acts as the fallback with no bounds check. `[shader]` All light shaders evaluate shadows using a four-tap comparison pattern with pixel-checkerboard offsets (`0.625 / -0.375` or `0.375 / -0.625` texels scaled by projected W before division) and convert average occlusion into visibility via `(1 - occlusion * 0.25)^2`. `[shader]`

The shader reads a cloud shadow texture at `t4` (`g_CloudTexture`), projected via `m_localParam[0..1]` with threshold and strength in `m_localParam[3].zw`; in all inspected captures this slot binds a `1x1` texture with threshold and strength equal to `1`, producing no visible cloud shadows. `[capture]` `[shader]`

### 1.3 Direction, Sign Convention, and Lighting Units

The directional light's `cPSLight` (`b3`, 11 `float4` vectors, 176 bytes) stores the view-space direction toward the light in `m_lightParams[0].xyz`. `[capture]` `[shader]` Across all inspected daylight and moonlight captures, `m_lightParams[0].xyz` agrees with `normalize(m_shadowProjection._m02_m12_m22) * sign(m_shadowProjection2._m30)` to a dot product of `1.000000`. `[capture]` `m_lightParams[1].xyz` holds the unexposed light color (irradiance divided by pi), and `m_lightParams[1].w` holds the specular highlight angular sine (observed at `0.0436`, approximately `sin(2.5 deg)`). `[capture]` `[shader]` `m_lightParams[2].y` scales environment specular (`0.8` at midday, `0.22` at night, `0` in rain). `[capture]` `m_lightParams[6]` and `m_lightParams[8]` define the shadow distance fade sphere (`m_lightParams[8].x` center view depth, `[8].y` radius, `[6].x` fade rate), pulling the fade closer in rain (`67` and `46` versus `101` and `75` in clear midday). `[capture]` `[shader]`

The diffuse lighting convention has no extra `1 / pi` factor in the shader: the draw adds `m_lightParams[1].xyz * m_exposure.z * saturate(N dot L) * shadow`. `[shader]` `[capture]` For certain surfaces, a material parameter wraps `N dot L` via `saturate(max((1 - NL^2) * w + NL, a * w))`, with `w = 0` for ordinary surfaces. `[shader]` Observed midday sun color is `(25086, 22379, 17435)` at `m_exposure.z = 7.38e-5`; observed 2 am moon color is `(2.64, 3.75, 5.34)` at `m_exposure.z = 0.0545`. `[capture]`

### 1.4 Front-Face Culling and Texel Snapping

Shadow casters in the directional atlas are rendered with front faces culled, so the map stores back-facing (far) depth sides of opaque geometry. `[capture]` Consequently, surfaces facing away from the light often compare against their own stored depth rather than self-shadowing heavily; at midday, 22 percent of fully lit lookup samples face away from the light (`2.25M` facing versus `0.63M` away). `[capture]`

Shadow-edge stability depends on flag bit `0x800` (bit 11) in the light parameter block (`light + 0x40`, flags at `+0x54`). `[decompile]` In `fox::gr::PluginShadow::MainExec` (RVA `0x1EB190`), when bit 11 is clear, the engine snaps each cascade's projected origin to the atlas texel grid using `Round(x * res / 2) * 2 / res - x` before building the matrix. `[decompile]` When bit 11 is set, texel snapping turns off and cascade edges move freely with camera motion. `[decompile]` `SetShadowEdgeAdjustment(false)` sets this bit whenever stepped sun movement is disabled or while easing between steps, which causes shadow edges to crawl as the camera moves. `[decompile]` `[inferred]`

## 2. Alpha-Tested Casters and Vegetation

Masked shadow casters execute `ModelForward_Shadow_ps` (`0x996CF0BB`), discarding fragments where `alpha < 0.5 * m_param.w`. `[shader]` In captures, `m_param.w` is `1` in 355 of 360 masked shadow draws at night at Mother Base (and `0` in 5) and in all 198 draws on the Afghanistan hillside, fixing the effective shadow alpha threshold at `0.5`. `[capture]` Opaque shadow shaders (`0xAD5F619E`, `0xD2FBC7B0`) perform no alpha test. `[shader]`

Masked G-buffer draws (`fox3ddf_blin_ps` `0x9719E840` and sibling `fox3ddf` shaders) discard when `alpha < g_tex_mesh.a * m_param.w` or when the fade input `v1.w < g_tex_mesh.r`. `[shader]` `g_tex_mesh` (`t15`) is an `8x8` `B8G8R8A8_UNORM` texture tiled in screen space with a point wrap sampler at `pixelPosition / 8`. `[shader]` `[capture]` Three `t15` textures appear in captures: a constant-alpha texture (`64/255 = 0.251`) used by most draws with `m_param.w` set to `0` (opaque), `1` (masked), or `1/256` (decals); an ordered-dither alpha texture spanning `8/255` to `134/255` (mean `0.278`) bound with `m_param.w = 1` on `blin_clone`, `translucent_clone`, `normal_wave`, and selected `blin` draws; and a decal texture with alpha `1/255` to `127/255`. `[capture]` In the first two textures, the red channel stores an ordered dither from `1/255` to `253/255` for screen-door fade-outs. `[capture]` Because the shadow pass tests at `0.5` while the G-buffer tests near `0.251` (or mean `0.278`), shadows cast by masked foliage and cutouts are thinner than their visible silhouettes wherever texture alpha falls between `0.25` and `0.5`. `[capture]`

All instanced (`clone`) draws—grass and bushes—are absent from every sun shadow pass across all inspected captures. `[capture]` On the Afghanistan hillside, 127 instanced draws (`9,170` instances, `247,935` triangles) cover `23.9%` of the screen without casting shadows; in Africa shafts, 71 instanced draws (`4,409` instances, `430,877` triangles) cast none; during the Fulton capture, 139 instanced draws (`17,991` instances, `577,881` triangles) cast none. `[capture]` Trees are drawn as single (non-instanced) models and cast shadows. `[capture]` Grass and bushes share G-buffer material ID `43` (`.z` of the material target) with tree leaves; trunks are `25`, terrain is `20`, rock and soil are `19`, buildings are `21`, and the player is `100`. `[capture]`

## 3. Sun and Moon Controller and Stepping

The atmosphere object stores its `DirectionalLightController` at `+0x1F0`, the true sun direction at `+0x140`, the true moon direction at `+0x160`, their fade weights at `+0x1D0` and `+0x1D4`, and a time-change dirty bit in bit 0 of `+0x3E0`. `[decompile]` Elevation is `-direction.y`. `[decompile]`

True astronomical directions are computed by `EphemerisCalculator::GetSunAndMoonPosition` (RVA `0x79C700`), calling `ComputeSunPosition` (`0x79C090`) and `ComputeMoonPosition` (`0x79BA00`) from `TppAtmosphere` properties `latitude` (`+0x208`), `longitude` (`+0x20C`), `northAngle` (`+0x204`), `gmtTimeDifference` (`+0x280`), and `month` (`+0x28C`), then rotated into world space by `Atmosphere::CalculateSunAndMoonDirection` (`0x79DC30`). `[decompile]` The `w` component stores `+1` while rising and `-1` while setting (also copied to `+0x1DC` and `+0x1E0`). `[decompile]`

Key controller functions and offsets (relative to `DirectionalLightController`, RVA `0x79D330` for `UpdateLightDirection` and `0x79CE70` for `UpdateGrDirectionalLightColor`):

| Offset | Field / Role | Notes |
|---|---|---|
| `+0x00` | Unscaled light color | Written by `UpdateGrDirectionalLightColor` (`0x79CE70`) before weather scaling. `[decompile]` |
| `+0x10`, `+0x20`, `+0x30`, `+0x40` | Held directions | Fixed vectors for sunrise, sunset, moonrise, and moonset (`y = -sin(limit)`). `[decompile]` |
| `+0x60`, `+0x70` | True sun and moon directions | Copied from `params + 0x80` and `params + 0xA0`. `[decompile]` |
| `+0x80` | `fox::gr::LightSource*` | Runtime directional light object updated by the controller. `[decompile]` |
| `+0x88`, `+0x8C` | Sun and moon hold angles (degrees) | Loaded from `dirLightSunLimitAngle` (`+0x264`) and `dirLightMoonLimitAngle` (`+0x268`). `[decompile]` |
| `+0x90`, `+0x94` | Sun fade start and end angles | From `dirLightAttenuStart` (`+0x26C`) and `dirLightAttenuEnd` (`+0x270`). Code treats `+0x94` as an end angle rather than a length. `[decompile]` |
| `+0xBC` | Step ease duration | Smoothstep blend time per step, default `3` seconds (weather property `0x238`). `[decompile]` |
| `+0xC8` | Active body selector | `0` none, `1` sun, `2` moon. `[decompile]` |
| `+0xCC`, bit 3 (`0x8`) | Stepped movement flag | Set by weather property `0x23A`. `[decompile]` |
| `+0xD0` | Step division count | Default `175` (weather property `0x239`). `[decompile]` |

Each frame inside `TppAtmosphereJob::Do` (`0x6B0F20`), `UpdateGrDirectionalLightColor` chooses the active body: the sun is selected while its fade weight exceeds `0.0001` or exceeds the moon's weight; otherwise nothing is selected if the moon's weight is at most `0.0001`; otherwise the moon is selected. `[decompile]` The moon's weight rises linearly over `0.3` degrees below the sun's end angle. `[decompile]` Colors and intensities blend across the hand-over, but the light direction switches bodies in a single frame. `[decompile]`

`UpdateLightDirection` clamps low elevations so surface lighting and shadows do not travel along the horizon. `[decompile]` When true elevation `asin(-dir.y)` is at or below the hold angle (typically `29` degrees, computed once by `TppAtmosphere::ComputeLimitAngles` at RVA `0x76E060`), the light direction becomes `normalize(dir.x, fixed.y, dir.z)`, preserving true azimuth while pinning the Y component to `-sin(limit)`. `[decompile]` The resulting clamped elevation equals `atan(sin(limit) / cos(trueElevation))`, reproducing captured pairs (`25.9 deg` for true `1.6 deg`, `26.0 deg` for `6.1` and `5.3 deg`, and `27.2 deg` for `19.1 deg` with a `29 deg` limit). `[capture]` `[inferred]`

When stepped movement (bit 3 of `+0xCC`) is enabled, the light advances in discrete jumps only after moving past `2 * sin(((90 - limit) / divisions) * 0.5 deg)`, easing each step with a smoothstep over `+0xBC` seconds. `[decompile]`

Different subsystems read different directions: deferred sun and moon shading, shadow cascades, forward models, primitives (`SetShaderParametersForDeferred` `0x26D6A0`, `SetShaderParametersForForward` `0x26E7B0`, `SetShaderParametersForPrimitive` `0x26E8E0`), and player lighting queries all receive the clamped, stepped direction; the sky dome, clouds, and volumetric fog (`TppAtmosphereJob::GetLightDirection` `0x6B1D50`) receive the active body's unclamped true direction; and both ocean renderers and heat haze (`TppAtmosphereJob::GetSunDirection` `0x6B2490`) always receive the true sun direction, even at night. `[decompile]`

## 4. Local Lights (Spot and Point)

### 4.1 Execution Structure and Draw Counts

`fox::gr::PluginLocalLight::MainExec` (RVA `0x20AA00`) executes on the build thread, finishes its command list, and branches worker jobs through `fox::gr::dg::plugins::LightRendering::RequestDrawAllLocalLightOnJob` (`0x2A43E0`, vtable slot at `0x211E8D8`). `[decompile]` One worker records unshadowed spot and point groups; other workers record each shadowed light's shadow clear, caster list, and light draw. `[decompile]` `BuildLightLocalLightSortJob::Do` (`0x2CB160`) sorts candidate lights by intensity over distance squared so distant lights cannot evict brighter nearby lamps when hitting the active count limit. `[decompile]`

Each local light renders in two draws with the same shader: a stencil pass (color writes disabled, depth test `GreaterEqual`) followed by a shading pass (depth writes disabled, depth test `Less`, stencil test enabled). `[capture]` Local light draw counts vary widely by scene: `sortie` has 2 spots, `hillside` has 2 points, `mb_nossr` has 5 spots, `acc_gold_rain` has 7 points and 9 spots (4 shadowed spots), `mb_1230` and `mb_rain` have 57 spots (10 shadowed), `mb_refl` has 75 spots and 2 points (10 shadowed spots), and `mb_2am` draws 512 lights covering 505 distinct positions (`278` `SSLighting2_Spot_NoShadow`, `216` `_NoSpec_NoShadow`, `16` shadowed `SSLighting2_Spot`, `2` `Lighting_Spot_NA_NShdw`). `[capture]` Afghanistan hillside and Fulton captures draw 0 local lights during daylight. `[capture]`

### 4.2 Local Shadow Atlases, Projections, and Culling

Shadowed local lights bind their shadow map at `t3` and use the same comparison sampler `s15` and four-tap `(1 - occlusion * 0.25)^2` filter as the sun. `[shader]`

- Spot lights use a single `4096x4096` `D24S8_TYPELESS` target reused sequentially across shadowed spots in the frame. `[capture]` Projection is standard perspective: `m_shadowProjection` maps directly to UV after dividing by `w`, with reversed depth `a + b / w` where `a = dot(M._m02_m12_m22, wAxis) / dot(wAxis, wAxis)` and `b = M._m32 - a * M._m33`. `[shader]` In `mb_2am`, 16 shadowed spots submit `2,117` depth-only draws: `1,810` cull front faces, `307` cull none (two-sided), and `0` cull back faces. `[capture]` `ExecuteDrawSpotLightShadow` (`0x2FBB40`) calls `RequestDrawFrustumShadowModelOnJob` with no face-cull inversion flag. `[decompile]`
- Point lights use an `8192x4096` dual-paraboloid map split into two halves rather than a cube map. `[shader]` `[decompile]` Shaders mirror X (`float3(-1, 1, 1)`), offset receiver view Z by `m_lightParams[3].w * m_lightParams[7].w`, project into the front or back hemisphere (`isBack = z <= 0 ? -1 : 1`), shrink by two texels, and store reversed depth `1 - distance * m_lightParams[7].z`. `[shader]` `ExecuteDrawPointLightShadow` (`0x2FB610`) draws hemisphere index `1` then index `0` (direction `-1`), passing `index == 0` into `RequestDrawHemisphereShadowModelOnJob` (`0x2A47A0`) to select inverted face-cull passes (`0x209250`, `0x209670`), keeping consistent faces relative to the light across the mirrored `-1` hemisphere. `[decompile]` `[inferred]` No inspected retail capture contains a shadowed point light; every point light captured uses a `NoShadow` shader variant. `[capture]`

### 4.3 Runtime Light Structure, Flags, and Source Size

Every runtime `fox::gr::LightSource` stores a pointer to its parameter block at `+0x40`. `[decompile]` Accessors span RVAs `0x261810..0x2633C0`, with `PointLightRenderer::Draw` at `0x2F9D00` and `SpotLightRenderer::Draw` at `0x2FA0B0`. `[decompile]`

| Location | Field | Notes |
|---|---|---|
| Block `+0x00` | Clipping box center (`float4`) | World-space center. `[decompile]` |
| Block `+0x10` | Clipping box size (`float4`) | Full side lengths along the box axes; halved on use by `0.5` at `0x1420C0CE0`. `[decompile]` |
| Block `+0x20` | Clipping box rotation (`float4`) | Unit quaternion `(x, y, z, w)`. `[decompile]` |
| Block `+0x30` | Color | `GetColor` (`0x261830`). `[decompile]` |
| Block `+0x50` | Shadow rate | Strength faded by `calcLODShadowRate` (`0x262BE0`); `-1` if unshadowed. `[decompile]` |
| Block `+0x54` | Flags | Bit 0 enabled; bit 1 static; bit 2 (`0x4`) clipping box; bit 4 casts shadow (`0x2619D0`); bit 7 no specular (`0x2619E0`); bit 8 has mask texture (`0x2619C0`); bit 10 distance fade on; bit 11 (`0x800`) shadow edge adjustment off; bit 12 distance fade level; bit 13 new attenuation; bits 16..19 attributes (`0x10000` static, `0x20000` dynamic, `0x40000` level-authored `TppPointLight`). `[decompile]` |
| Block `+0x59..+0x5B` | Priority, LOD radius level, LOD fade type | Per-light culling metadata. `[decompile]` |
| Block `+0x5C` | Light type | `0` directional, `1` point, `2` spot, `4` sky SH. `[decompile]` |
| Block `+0x60` | Position | `PointLightSource::SetPosition` (`0x262300`). `[decompile]` |
| Block `+0x70` | Virtual source size | `LocalLightSource::GetVirtualSourceSize` (`0x2619A0`), authored `lightSize`. `[decompile]` |
| Block `+0xA0`, `+0xA4` | Point shadow bias, outer radius | Point light parameters. `[decompile]` |
| Block `+0xD4`, `+0xDC` | Spot view bias, umbra angle | Spot light parameters. `[decompile]` |
| Light `+0x80` | LOD center | From authored `irradiationPoint` (`0x2621B0`). `[decompile]` |
| Light `+0x90`, `+0x94` | Inner and outer radius | Falloff bounds. `[decompile]` |
| Light `+0x9C` | Dimmer (half float) | `GetDimmer` (`0x261840`). `[decompile]` |
| Light `+0xA0..+0xD0` | Spot rotation, umbra/penumbra, shadow umbra/penumbra, exponents, irradiation point | Separate shadow cone fields exist on `SpotLightSource`. `[decompile]` |

Authored entities (`TppPointLight` `0x78BED0`, `TppSpotLight` `0x78CF00`) carry an `isBounced` property, but `TppPointLightBody::ActivateObjects` (`0x788020`) does not copy `isBounced` to any runtime flag, so the renderer cannot distinguish fill lights from physical lamps. `[decompile]` `[inferred]` Lamps linked to breakable fixtures or generators are paired in `TppGimmickLightLinkSetData` (`0x65ED30`) and `TppGimmickLightGroupingLinkSetData` (`0x5F3250`); `UpdateLinkedLightEntity` (`0x65F270`) scales the linked light's color and source size and calls `TppLightProbeManager::SetLightRate`. `[decompile]` Time-of-day and weather animation runs through `tpp::light::TppLightManager` (`0x7900E0..0x790230`). `[decompile]`

### 4.4 Local Light Constants and Falloff

For local light pixel shaders, `cPSLight` (`b3`, 11 vectors) stores view-space position in `m_lightParams[3].xyz`, color in `[4].xyz`, virtual source size in `[4].w`, spot axis in `[5].xyz`, attenuation terms in `[6]` (`x` bias, `z` new attenuation factor, `w` legacy attenuation factor), spot penumbra in `[7]` (`x` umbra cosine, `y` inverse penumbra range, `z` exponent), and per-output scale in `[8].xy`. `[shader]` `[capture]` `cPSMaterial` (`b4`) `m_materials[7]` supplies `innerRange` (`x`) and `maxAttenuate` (`w`). `[shader]` Legacy diffuse falloff evaluates `clamp(1/d^2 - c6.w * d^2, 0, m_materials[7].w)`; new attenuation evaluates `(1/d^2) * (1 - c6.z * min(d^16, FLT_MAX))`. `[shader]` Spot cone cutoff computes `pow(saturate((dot(axis, -L) - c7.x) * c7.y), c7.z)`. `[shader]` Specular shading passes `c4.w` into `AdjustLightSizeFromDistance(size, dist) = saturate(size / dist * 0.9)`. `[shader]` In `mb_2am`, local-light reach derived from `c6.w^(-1/4)` spans `0.2` to `30` m (median `5` m). `[capture]`

### 4.5 Clipping Boxes

Clipping boxes never appear in any pixel shader constant buffer; no local-light shader tests a box. `[decompile]` `[shader]` Instead, the CPU (`0x2A19C0`, `0x2A3840`) builds each light's volume mesh in clip space (`R32G32B32A32_FLOAT`, drawn by a passthrough vertex shader reading only `cVSSystem`) and clips it against the six planes of the box before issuing the stencil and shading draws. `[decompile]` `[capture]` Unclipped lights draw fixed template meshes: an 8-vertex, 36-index cube of half-size outer radius for points, and a 10-vertex, 48-index octagonal double cone with its apex at vertex 8 for spots. `[decompile]` `[capture]` A cached-box path exists when the uninitialized global at `0x142B97AFC` is `50` or higher, but that global stays `0` at load and appears unused. `[decompile]`

At Mother Base, every local light passes through the cutting path (even unclipped 10-vertex cones carry reordered indices): `mb_1230` and `mb_rain` have `18` cut volumes (14 to 33 vertices) and `39` uncut cones; `mb_2am` has `418` cut volumes (14 to 35 vertices) and `87` uncut cones, with `18%` of spots having the box cut off the light's own apex. `[capture]` Outside Mother Base (`sortie`, `hillside`, `acc_gold_rain`), all local light volumes match the exact uncut templates. `[capture]` Box widths in `mb_2am` span roughly `2.8` to `24.1` m, aligned to world axes or rotated 45 degrees. `[capture]`

### 4.6 Emissive Forward Models Near Lamps

At night at Mother Base (`mb_2am`), `fox3dfw_constant_srgb_ps` draws `338` lamp meshes (323 distinct origins) with `SelfColor * SelfColorIntensity = 2500`; `174` have a local light within `1` m and `279` (`86%`) within `3` m. `[capture]` Two draws use intensity `30000` with no nearby light, `11` `fox3dfw_constant_srgb_auto_ps` draws use `10..25`, and `16` `fox3dfw_constant_srgb_auto_prim_ps` draws use `80` and `2000` at `670..1010` m away. `[capture]` At noon (`mb_1230`), only `9` `fox3dfw_constant_srgb_ps` lamp meshes appear at value `2500`, none within `3` m of a drawn light. `[capture]`

## 5. Shadow Range Globals

The weather system updates directional cascade reach nearly every frame via `tpp::ef::WeatherClimateUpdator::Update` (RVA `0x6B96E0`), calling `fox::gr::DirectionalLightSource::SetShadowRange` (body RVA `0x4454BF0`) and `fox::gr::PluginShadow::SetForcalLengthShadowRangeLimit` (`0x1F06B0`, a 9-byte leaf called at `WEATHER_CLIMATE_UPDATE + 0x900`). `[decompile]`

On `fox::gr::DirectionalLightSource`, `+0x74` stores the overall range, `+0x78` stores the first cascade's range (value `4`), `+0x7C` stores extra range, and `+0x80` stores fade distance. `[decompile]` Effective reach is `min(zoomFactor * range * scale, limit)`, where the weather sets `limit = 180` (default `1000`). `[decompile]` Weather sets `ShadowRange` (property `0x20A`) to `35..44` in Afghanistan and `55` at Mother Base, with `ShadowRangeExtra` (property `0x20B`) at `40` at Mother Base. `[decompile]` `CascadeShadowRangeScale` (`2` on Extra High) scales both the total range and the first cascade's width, reaching `88` units in Afghanistan and `110` units (+ `40` extra) at Mother Base. `[decompile]` The far ocean (`Primitive_TppFourierOceanLQ`) never reads the cascade shadow atlas. `[shader]`

## 6. Level of Detail and Draw-Distance Globals

An object remains visible while `(distance - bias) * pixels <= size * widthTerm`; mesh LOD transitions scale with the same width term. `[decompile]` `fox::gr::Viewport::CalcLodParameter` (RVA `0x1B87B0`, a leaf function called just before `DgDx11::InitViewport`) writes three stored LOD scales into `fox::gr::Viewport` at `+0x608`, `+0x60C`, and `+0x610`. `[decompile]` Four leaf getters also read `fox::gr::g_LodRejectionVirtualWidthSize` (`0x2B73434`) directly and return a four-float struct whose first element is the width term:

| Function | RVA | Callers / Subsystems |
|---|---|---|
| `Viewport::GetDrawLodCalculationParameter` | `0x1BA370` | Decals, terrain `LodCalculationOnJob`, raw decals. `[decompile]` |
| `Viewport::GetDrawModelLodCalculationParameter` | `0x1BA3E0` | Models, alpha/extend-fx models, local lights, thermography, velocity, deferred models, terrain decals, optical camouflage. `[decompile]` |
| `Viewport::GetShadowLodCalculationParameter` | `0x1BA740` | `PluginShadow::MainExec`. `[decompile]` |
| `Viewport::GetRejectCalculationScreenWidth` | `0x1BA710` | `PluginClone::MainExec`. `[decompile]` |

Retail Extra High global defaults (written only by `MySettings::AbstractSettingCall` during startup, `GameSequence::SetupGraphicConfig`, or options changes; constant across all areas):

| Global / Field | RVA | Extra High Default | Notes |
|---|---|---|---|
| `g_LodRejectionVirtualWidthSize` | `0x2B73434` | `0` | `0` means follow the render viewport's width (e.g., `11.76` scale at `1920`, `23.52` at `3840`). `[decompile]` `[capture]` |
| `PluginModel` rejection length bias | `0x2B74394` | `128` | Read inline in `PluginModel::MainExec` (`0x1CCD80 + 0x530`). `[decompile]` |
| `PluginClone` rejection length bias | `0x2B78014` | `250` | Read inline in `PluginClone::MainExec` (`0x206630 + 0x434`). `[decompile]` |
| `ObjectBrushPluginSkeletonModel::s_extraLodBias` | `0x2A16B30` | `2` | `1` below Extra High; read in `GetMaxLodLength` (`0x652F10 + 0x27`), cached at `0x2A163D0`. `[decompile]` |
| `PluginLocalLight` rejection length bias | `0x2B785E4` | `200` | Returned by `GetRejectionLengthBias` (`0x20A6A0`), called from `RequestSelectDrawableLocalLightOnJob` (`0x2A4C00 + 0x66B`). `[decompile]` |
| Local light LOD level bias | `0x2B785DC` | `-0.5` | Light culling bias. `[decompile]` |
| Local light max count | `0x2B785D8` | `512` | Maximum drawn local lights per pass. `[decompile]` |

The width global is also written by the script setter at `0x1BB2D0` (`GrTools:SetLodFactorResolution`). `[decompile]` In retail Extra High graphics scripts, `EnableCascadeShadowBlend` is `1`, directional atlas resolution is `8192`, spot resolution is `4096`, and point resolution is `8192`. `[game files]` `[capture]`

## 7. Verification Notes and Discrepancies

- **Local light virtual source size (`cPSLight` `m_lightParams[4].w`)**: `src/games/mgsv/lighting/shadows/NATIVE_LIGHTING.md` states `0 in every spotlight and point light inspected`. However, retail capture reads in `mb_2am` measure nonzero values across `376` of `512` shading draws (`0.05`, `0.099`, `0.175`, `0.177`, `0.238`, `0.356`, and `0.421` m), including shadowed spotlights (`0`, `0.099`, `0.356`, `0.421`), while `mb_1230` and all other captures hold `0`.
- **Fourth viewport LOD field (`+0x614`)**: `build.hpp` verifies three stored viewport LOD scales at `+0x608`, `+0x60C`, and `+0x610`. Research notes also observe a value at `+0x614` (`6.86`) that remains unchanged with width; that offset is not in `build.hpp`.
- **`SetShadowRange` thunk**: `0x262590` is a thunk to body `0x4454BF0`; `build.hpp` verifies only `0x4454BF0`.
- **All other verified symbols match**: `build.hpp` matches every RVA and structure offset cited above for `PluginLocalLight::MainExec`, `PointLightRenderer::Draw`, `SpotLightRenderer::Draw`, `DirectionalLightSource::SetShadowRange`, `WeatherClimateUpdator::Update`, `PluginShadow::SetForcalLengthShadowRangeLimit`, `UpdateLightDirection`, `UpdateGrDirectionalLightColor`, `SetShaderParametersForDeferred/Forward/Primitive`, `CalcLodParameter`, the four LOD getters, and all five Extra High LOD/distance globals.
