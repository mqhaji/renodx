# Forward models and glass

This note documents how unmodified retail build 1.0.15.4 of *Metal Gear Solid V: The Phantom Pain* routes, lights, and shades forward-drawn models and glass. It covers `ALPHA_MODEL`, `OVERLAY_MODEL`, the `PRIMITIVES` hand-off for forward meshes, the `cb3` and `cb5` lighting registers, emissive `fox3dfw_constant_*` shaders, the `fox3dfw_glass_*` and `tpp3dfw_MetalicBacteriaGlass` families, area and material reflection cubes, and which shaders receive directional light and shadows. Every virtual address assumes the retail image base `0x140000000` (`RVA = VA - 0x140000000`); the executable has PE timestamp `0x6A4CB898` and image size `0xA01D000`. Function and symbol names come from matched 2015 development-build symbols and are leads; behavioral claims rest on the retail code, shader dumps, and captures cited by each tag.

Evidence tags: `[decompile]` retail decompilation or exe disassembly/bytes (dev symbols used only for names); `[shader]` shader assembly, decompiled HLSL, or constant-buffer reflection; `[capture]` frame captures or draw censuses of the unmodified game; `[game files]` shader catalog entries or extracted asset data; `[inferred]` reasoning from the tagged evidence, not directly observed.

## Frame position of forward model passes

The deferred lighting pipeline writes the G-buffer, runs local and directional light passes, applies skin scattering, and composes the lit scene with volumetric fog before any forward model draws `[capture]`. Forward models and glass then execute in the following frame order `[decompile]`, `[capture]`:

- `SKY` renders the sky dome and baked atmospheric scattering into the composed HDR scene target `[capture]`, `[inferred]`.
- `ALPHA_MODEL` (stage 9, job 0) renders forward-routed model meshes after `SKY` and before `LOCAL_REFLECTION` and `PRIMITIVES` `[decompile]`, `[capture]`. It writes to the composed scene target and updates the forward depth buffer `[capture]`.
- `LOCAL_REFLECTION` runs the screen-space reflection trace and composite after `ALPHA_MODEL`, before either `PRIMITIVES` pass `[capture]`. Because `ALPHA_MODEL` draws precede `LOCAL_REFLECTION`, forward models appear in the scene buffer before water and particles run `[capture]`.
- `PRIMITIVES` pass A (stage 10, job 0) draws un-sorted primitives after `LOCAL_REFLECTION` and before the scene copy `[decompile]`, `[capture]`.
- The engine copies the lit scene target (used for refraction and distortion by later passes) `[capture]`.
- `PRIMITIVES` pass B (stage 11, job 0) draws depth-sorted primitives interleaved with particles, including forward model meshes flagged for the `PRIMITIVES` hand-off `[decompile]`, `[capture]`.
- `OPTICAL_CAMOUFLAGE` and `THERMOGRAPHY` execute as ExtendFx plugins after `PRIMITIVES` `[decompile]`, `[inferred]`.
- `POSTFILTER` (exposure metering, bloom, depth of field, motion blur, color-correction LUT, late `Tonemap`) and `FXAA` run after the scene passes `[capture]`.
- `OVERLAY_MODEL` (stage 13, job 0) and `PRIMITIVES_UNFILTERED` run after `POSTFILTER` and `FXAA`, directly on the post-tonemap primary color buffer `[decompile]`, `[capture]`.

All forward model and primitive shaders bind the volumetric fog atlas `g_tex_fog` at pixel slot `t12` (unless explicitly un-fogged), sample an ordered dither texture `inMesh` at `t15`, and end with a linear-to-sRGB encode followed by alpha premultiplication `[shader]`. All `ALPHA_MODEL` shaders write a single render target (`SV_Target0`); `_prim` variants executed inside `PRIMITIVES` write two render targets (`SV_Target0` and `SV_Target1`, where the second target masks pixels by a depth test against `inDepthTexture` at `t13` for the half-resolution shrink path) `[shader]`, `[inferred]`.

## Mesh and primitive routing flags

### Deferred model render layers and `GetRenderState`

During the deferred model job, the engine builds macro-packet streams simultaneously for every registered deferred model render layer `[decompile]`. Layer registrations observed in retail constructors pass the layer index to `Dg::RegisterDeferredModelRender` (`0x14025A690`) `[decompile]`:

- Layer 0 is `PluginDeferredGeometryOpaque` (constructor `0x1401C4200` passes `r8d = 0`) `[decompile]`.
- Layer 1 is `PluginDeferredGeometryMasked` (`0x1401C30DE` passes `r8d = 1`) `[decompile]`.
- Layer 2 has no registrant found in the executable `[decompile]`.
- Layer 3 is `PluginAlphaModel` (creator `0x1401CF0C1` passes `edx = 3` into thunk `0x1401C6280`) `[decompile]`.

`ModelRendering::ExecuteMultiModelDraw` (`0x14025D620`) calls `DrawModelArrayMultiObject` (`0x14025B210`), which iterates every mesh draw entry of every visible model and invokes `ModelPacketRenderControlBase::GetRenderState(meshFlags)` (`0x14025EF50`) for each layer's render control `[decompile]`. A non-zero returned render state assigns that mesh to the layer `[decompile]`.

`GetRenderState` accepts a mesh when `((meshFlags ^ ctl+0xF0) & ctl+0xF4) == 0` and an optional exclusion test using `ctl+0xF8` passes `[decompile]`. It then computes a render-state lookup index from the mesh flags: `blend = (flags & 0xF) + 1` when bit `0x10` is set (else `0`), `alpha = 2` when bit `0x4000` is set (else `(flags >> 7) & 1`), `cull` from bit `5` (`0x20`), and `depth` from bit `6` (`0x40`) `[decompile]`. The exact index formula is `(~(flags >> 5) & 1) + (((~(flags >> 6) & 1) + blend * 2) * 3 + alpha) * 2` `[decompile]`.

The filter constants written by each render control constructor are `[decompile]`:

| Render control (constructor) | `+0xF0` value | `+0xF4` mask | `+0xF8` exclusion | Routing condition |
|---|---|---|---|---|
| `DeferredRenderControlOpaque` (`0x1401C3DE0`) | `0x000` | `0x690` | `0x000` | Bits `0x10`, `0x80`, `0x200`, `0x400` all clear |
| `DeferredRenderControlMasked` (`0x1401C39C0`) | `0x090` | `0x600` | `0x090` | Bits `0x200` and `0x400` clear, and at least one of `0x10` or `0x80` set |
| `DeferredRenderControlDecal` (`0x1401C37B0`) | `0x050` | `0x600` | `0x090` | Decal variant; `0x200`/`0x400` clear, `0x40` set, and `0x10` or `0x80` set |
| `AlphaModelRenderControl` (`0x1401CF1D0`) | `0x410` | `0x410` | `0x000` | Bits `0x10` and `0x400` both set |
| `OverlayModelRenderControl` (`0x140208730`) | `0x000` | `0x000` | `0x000` (`+0xFC = 0xFF80`) | Accepts every mesh of an `OVERLAYMODEL` object |
| `ExtendFxModelRenderControl` (`0x1401E4300`) | `0x000` | `0x000` | `0x000` | Accepts every mesh of an ExtendFx model object |
| `DeferredRenderControlClone` (`0x1402076E0`) | `0x000` | `0x600` | `0x000` | Bits `0x200` and `0x400` clear; no separate masked clone pass |

A mesh is therefore routed to the forward layer (`ALPHA_MODEL` or `PRIMITIVES` pass B) when both bits `0x10` and `0x400` are set in its 32-bit routing flag word `[decompile]`. Because `DeferredRenderControlOpaque` and `DeferredRenderControlMasked` both include `0x400` in their mask with expected bit `0`, a mesh cannot belong to both the G-buffer and the forward layer `[decompile]`. In `AlphaModelRenderControl`, the blend table defines blend entries only for `(flags & 0xF)` values `0` and `1`, producing render-state blend IDs `8` and `9` `[decompile]`, which likely correspond to alpha blending and additive blending `[inferred]`.

The 32-bit routing flag word sits at offset `+0x20` of each `0x30`-byte draw-side mesh entry (`fox::gr::dg::Model::Initialize` at `0x14026B1D0` copies it unchanged from offset `+0x00` of the `.fmdl` file's `0x30`-byte mesh record) `[decompile]`. It is baked into the model asset rather than computed from the technique or material at load time `[decompile]`.

### The `ALPHA_MODEL` vs `PRIMITIVES` pass B hand-off (bit `0x8000`)

Bit `0x8000` of the per-mesh routing flag word controls whether a forward mesh draws inside `ALPHA_MODEL` or is handed off to `PRIMITIVES` pass B `[decompile]`. In `DrawModelArrayMultiObject` (`0x14025B210`), for layer 3, when `(flags >> 15) & 1` is set, the sort key becomes `(depth >> 1) | 0x80000000` before shifting left by 25 bits, placing the hand-off flag at bit 56 of the 64-bit macro-packet sort key `[decompile]`. `ALPHA_MODEL`'s command-list builder skips packets with key bit 56 set, and `PRIMITIVES` pass B draws them depth-interleaved with transparent particles after the scene copy `[decompile]`. Layer 3 meshes without bit `0x8000` are sorted by `depth >> 1` and drawn in `ALPHA_MODEL` before `LOCAL_REFLECTION` `[decompile]`.

### Primitive flags and pass A vs pass B

Non-model forward effects and particles are `fox::gr::Primitive` objects created via `Primitive::Create` (`0x1401E79E0`) `[decompile]`. The constructor (`0x1401E7560`) copies `PrimitiveDesc+0x04` into `Primitive+0x130` `[decompile]`. `Primitive::Initialize` (`0x1401E8100`) sets bit `0x800` whenever any bit in mask `0x7000` is set `[decompile]`. `BuildMacroPackets` (`0x140302560`) routes primitives without `0x800` to `PRIMITIVES` pass A (before the scene copy) and primitives with `0x800` to `PRIMITIVES` pass B (after the scene copy) `[decompile]`. Primitives whose descriptor sets bits 20 or 22 (`0x100000` / `0x400000`) leave the regular `PRIMITIVES` list; `0x100000` routes to `PRIMITIVES_UNFILTERED` after `FXAA` with exposure forced to `1.0` `[decompile]`, though no observed draw uses `PRIMITIVES_UNFILTERED` `[capture]`.

Bit `0x200000` on a primitive requests a per-primitive light search `[decompile]`. `PrimitiveSetupLauncherJob::Do` (`0x1402B7270`) submits primitives with bit `0x200000` to `LightSearchJob` using the `ApproximatedLight` record at draw parameters `+0x70`, and `BuildPrimitiveCommandsInstance::UpdateState` (`0x1403065D0`) uploads those constants with `SetVectors(cb3, 0, 8)` when bit `0x200000` is set `[decompile]`.

### How techniques select forward and primitive pixel shaders

Each material in an `.fmdl` references a shader technique by StrCode64 `[decompile]`. `ModelResourceData` replaces an empty technique name (`""`, StrCode64 `0xB8A0BF169F98`) with `"ModelDefault"` (`0x15BB64AED7D8`) `[decompile]`. At boot, `GrTools.SetShaderAssignTable` (`0x140200720`) parses a Lua table of `{technique, type, variation, shader}` entries and invokes `ShaderTechniqueManager::AssignShader` (`0x1402687A0`), which stores each shader in the technique's slot `AddShaderType(type) + AddShaderVariation(variation) + 1` `[decompile]`. Any technique ending in `_VR` is also linked to its non-VR base technique in the map at manager `+0x6E0` `[decompile]`.

At draw time, each plugin selects the shader type and fallback default shader `[decompile]`:

- `PluginAlphaModel::PreExec` (`0x1401CF7B0`) and `PluginOverlayModel::PreExec` (`0x140208D00`) select the `"Forward"` shader type (`g_forwardShaderType`, stored in manager `+0x74C`) with default shader `ModelForward` `[decompile]`, `[inferred]`.
- `PluginPrimitive::PreExec` (`0x1401E8D30`) selects the `"Primitive"` shader type `[decompile]`, `[inferred]`.
- `ShaderTechniqueManager::GetSelectedShader` (`0x140269BB0` / `0x140269C00`) returns the shader stored at the active select index or falls back to the plugin's default shader (manager `+0x738`) when that slot is empty `[decompile]`.

Consequently, `fox3dfw_*` pixel shaders are the `"Forward"` entries and `fox3dfw_*_prim` shaders are the `"Primitive"` entries of the same material techniques `[decompile]`, `[inferred]`. The compiled shader bytecode belongs to the `GrModelShaders_dx11_win64` package (`fox3dfw_*` engine model shaders and `tpp3dfw_*` game-specific model shaders) `[game files]`. The Lua shader-assign table itself lives in game data outside the executable `[decompile]`.

## Forward lighting constant buffers (`cb0`, `cb2`, `cb3`, `cb4`, `cb5`)

All forward model and primitive pixel shaders share a standard constant-buffer layout `[shader]`:

- `cb0` (`cPSSystem`, 64 bytes): `m_param` (offset 0; `.w` holds the alpha-test threshold), `m_renderInfo` (offset 16; `.xy` holds render resolution), `m_renderBuffer` (offset 32; `.zw` holds inverse buffer size), `m_dominantLightDir` (offset 48) `[shader]`.
- `cb2` (`cPSScene`, 480 bytes): `m_projectionView`, `m_projection`, `m_view`, `m_shadowProjection`, `m_shadowProjection2`, `m_eyepos`, `m_projectionParam`, `m_viewportSize`, `m_exposure` (offset 368 = slot 23; `.z` is the exposure multiplier), `m_fogParam[3]`, `m_fogColor`, `m_cameraCenterOffset`, `m_shadowMapResolutions` `[shader]`.
- `cb3` (`cPSLight`): `m_lightParams[11]`, holding the per-object hemisphere ambient pair, up to three approximated point/spot lights, and directional shadow fade parameters `[shader]`, `[decompile]`.
- `cb4` (`cPSMaterial`): `m_materials[8]`, the eight packed `float4` material vectors from `MaterialResource+0x30` `[shader]`, `[decompile]`.
- `cb5` (`cPSObject`): `m_viewWorld` (offset 0), `m_world` (offset 64), `m_useWeightCount` (offset 128; `.w` holds per-model alpha), `m_localParam[4]` (offsets 144, 160, 176, 192 = slots 9, 10, 11, 12) `[shader]`, `[decompile]`.

### Engine vector-index encoding

The engine writes shader constants through `DgDx11::SetVector` (`0x14024BAF0`), which forwards to `DgDx11::SetVectors` (`0x14024BB10`) and `ShadowConstantRegister::SetVector` (`0x1402C5F30`) `[decompile]`. The `type` parameter encodes `((float4 slot) << 4) | (cbuffer index)`: the low nibble is the constant buffer number, and bits 4–11 are the base `float4` slot `[decompile]`. `ShadowConstantRegister::SetVector` copies the vector immediately into the register bank's CPU backing memory (`memcpy`), so command buffers branched with `DgDx11::Branch` (`0x1402C5220`) or `CommandBuffer::Branch` (`0x1402D6F50`) duplicate the bank state set during a plugin's `PreExec` `[decompile]`, `[inferred]`.

| Vector index | Constant buffer and member | Writer |
|---|---|---|
| `0x03`, `0x13` | `cb3` `m_lightParams[0]`, `[1]` (hemisphere ambient pair; deferred sun direction/color in `PluginSunlight`) | `CommandBuffer::SetApproximatedLightConstants` (`0x1402D7700`) for forward/primitives; frame default in `PluginAlphaModel::PreExec` (`0x1401CF7B0`); `SetShaderParametersForDeferred` (`0x14026D6A0`) for deferred sun `[decompile]` |
| `0x23`–`0x73` | `cb3` `m_lightParams[2..7]` (up to three local lights: pos/k and color/offset pairs) | `CommandBuffer::SetApproximatedLightConstants` (`0x1402D7700`), slots 2–7 `[decompile]` |
| `0x83` | `cb3` `m_lightParams[8]` (directional shadow fade parameters) | `SetShaderParametersForForward` (`0x14026E7B0`) and `SetShaderParametersForPrimitive` (`0x14026E8E0`) `[decompile]` |
| `0x95` | `cb5` `m_localParam[0]` (sun direction; `.w` = fade start `light+0xD0`) | `SetShaderParametersForForward` (positive `light+0x60`) and `SetShaderParametersForPrimitive` (negated `-(light+0x60)`) `[decompile]` |
| `0xA5` | `cb5` `m_localParam[1]` (sun color × `1/π`; `.w` = fade rate `light+0xD4` if flag `0x400` set, else `0`) | Same setters `[decompile]` |
| `0xB5` | `cb5` `m_localParam[2]` (`.xyz` = per-light minimum distance for local lights 0–2) | `CommandBuffer::SetApproximatedLightConstants` (`0x1402D7700`) `[decompile]` |
| `0xC5` | `cb5` `m_localParam[3]` (primitive-specific vector; `.z < 0` activates alpha test in lit particles) | Primitive `UpdateShaderParameters` (`0x1403064E0`) `[decompile]`, `[shader]` |
| `0x172` | `cb2` `m_exposure` (offset 368 = slot 23; `.z` = exposure multiplier) | Scene camera/exposure setup `[shader]` |

### Hemisphere ambient and local lights (`LightSearchJob`)

Before packet construction, `Dg::StartDeferredModelRenderJob` (`0x14025A770`) calls `ModelRendering::CreateModelNeedLigthSearchJob` (`0x14025AFB0`), which queues `LightSearchJob` entries when local lights or spherical harmonics are enabled for the viewport `[decompile]`. `LightSearchJob::Do` (`0x1402D2950`) walks a list of 32-byte requests (count at job `+0x98`, i.e., list `+0x10` of job `+0x88`). Without pre-selected light sets it calls `LightSearchService::GetLightParamsIntersectOBB` (`0x140227660`); with selected light sets it calls `LightSearchService::createLightParams` (`0x1402281E0`). In both paths it writes the result via `ApproximatedLight::SetLightSearchResult` (`0x1402DF000`) `[decompile]`.

`SetLightSearchResult` packs `LightParams+0xC0` (upper / `+Y` color) and `LightParams+0xD0` (lower / `-Y` color) into the ambient pair `[decompile]`:

- `cb3[0].xyz` (offset `0x00`) = `(upper - lower) * 0.5` `[decompile]`.
- `cb3[1].xyz` (offset `0x10`) = `(upper + lower) * 0.5` `[decompile]`.
- `cb3[2..7]` (offsets `0x20..0x7F`) hold up to `min(count, 3)` local lights: `cb3[2 + 2*i]` stores world position `xyz` and quadratic attenuation `k` in `w`; `cb3[3 + 2*i]` stores color multiplied by `1/π` (`0x3EA2F983` at `0x1421050C0`) in `xyz` and a distance offset in `w`. Unused slots are zeroed `[decompile]`, `[shader]`.
- `cb5[11].xyz` (`m_localParam[2]`, offsets `0x20..0x22` of the `ApproximatedLight` record) stores each local light's minimum softening distance, and offset `0x24` stores the light count `[decompile]`.

Forward model shaders evaluate the ambient pair with the world normal's vertical component: `lp[0].xyz * N.y + lp[1].xyz`, which yields `upper` at `N = (0, 1, 0)` and `lower` at `N = (0, -1, 0)` `[shader]`. When an object has no `ApproximatedLight` record, `PluginAlphaModel::PreExec` (`0x1401CF7B0`) supplies the frame default `lp[0] = (0, 0, 0)` and `lp[1] = (0.25, 0.25, 0.25)` (constants at `0x1420F4E80` and `0x1420F4EA0`) `[decompile]`. For models, `CommandBuffer::SetApproximatedLightConstants` is called exclusively from `SetModelTransform` (`0x1402D7B40`) `[decompile]`.

The `upper` and `lower` colors come strictly from spherical harmonics in `createLightParams` (`0x1402281E0`): up to three `SphericalHarmonicsLightSource` probes are weighted front-to-back by `GetWeightAtLocation` and normalized by the sum of weights, so inside any probe the ambient pair is 100% probe light; when no probe is in range, the global light of type 4 (the sky SH light registered by `SphericalHarmonicsSkyLight::RegisterLightSearchService` at `0x1401F41D0`) supplies the coefficients `[decompile]`. Both directions are evaluated along `+Y` and `-Y` and clamped at zero `[decompile]`. This differs from the deferred SH lighting path, where the probe alpha leaves a remainder filled by the sky `[decompile]`. Because the ambient pair is evaluated on the CPU during frame recording and `ALPHA_MODEL` waits on the light-search sync (`Dg+0x70`), the pair is fixed before GPU work begins `[decompile]`.

Local lights in `createLightParams` include type 1 (point light) and type 2 (spot light); spot lights have their angular attenuation evaluated once at the object's center and are passed to forward shaders as approximated point lights `[decompile]`. All three local lights are unshadowed `[shader]`. In the glass shader, each lamp's falloff uses `softened = max(lamp_distance, m_localParam[2][i]) + lamp_color.w`, `d2 = softened * softened`, and `lamp_light = lamp_color.rgb * max(1.0 / d2 - lamp.w * d2, 0.0)` `[shader]`.

### Directional light storage and the three setters

Game-side `fox::gr::LightSource` and render-side `fox::gr::dg::DirectionalLightSource` share one parameter block: `LightSource::GetPeerProtoType` (`0x140319C10`) returns `*(light + 0x40)`, `SetColor` (`0x140261F60`, 12 bytes) writes a 16-byte vector straight to `*(light + 0x40) + 0x30`, and `GetColor` (`0x140261830`) reads that same address `[decompile]`. `DirectionalLightController::UpdateGrDirectionalLightColor` (`0x14079CE70`) multiplies the unscaled color by `context+0x100` (the sky-light sun scale), writes the result via `SetColor(controller+0x80, ...)`, and retains the unscaled color at `controller+0x00..0x0F` `[decompile]`.

The `1/π` constant (`0x3EA2F983` at `0x1421050C0`) is referenced by only six functions in the executable: the three directional-light setters below, the deferred point and spot setters (`0x14026DC20`, `0x14026DD70`), and `LightSearchService::createLightParams` (`0x1402281E0`) `[decompile]`. There is no single getter for forward sunlight; each plugin family reads `record+0x30` directly `[decompile]`:

- `DirectionalLightSource::SetShaderParametersForDeferred` (`0x14026D6A0`, called solely from `PluginSunlight::MainExec` at `0x14020DF50`, call site `0x14020E8E8`) writes `0x03` (`cb3[0]`) as the view-space direction toward the light, `0x13` (`cb3[1]`) as `record+0x30 * (1/π)` with `w = record+0xC0`, plus `0x63` (`record+0x70`), `0x73` (`record+0xC4`), and `0x95`/`0xA5`/`0xB5`/`0xC5` (including cloud shadow matrix rows) `[decompile]`. If the squared length of the stored color is below `1e-5` (`0x3727C5AC`), `MainExec` clears the draw-sun bit `[decompile]`.
- `DirectionalLightSource::SetShaderParametersForForward` (`0x14026E7B0`, called from `PluginModel::PreExec` at `0x1401CD4E0`, call site `0x1401CD594`, and `PluginAlphaModel::PreExec` at `0x1401CF7B0`, call site `0x1401CF926`) writes `0x95` = `+(light+0x60)` with `w = light+0xD0`, `0xA5` = `(light+0x30) * (1/π)` with `w = light+0xD4` when flag `0x400` in `light+0x54` is set (else `0`), and `0x83` = shadow fade parameters from `light+0x70`, `+0x78`, `+0x7C`, and `viewport+0x24C` `[decompile]`. The instruction bytes (`andps`/`andnps` against a `w`-only mask) keep the positive direction in `cb5[9].xyz` `[decompile]`.
- `DirectionalLightSource::SetShaderParametersForPrimitive` (`0x14026E8E0`, called solely from `PluginPrimitive::PreExec` at `0x1401E8D30`, call site `0x1401E8DBA`) writes the exact same offsets and values except that it negates the direction (`xorps` + `subps` stores `-(light+0x60)`) `[decompile]`. When the viewport's directional light (`viewport+0x270 -> +0xB8`) is null or disabled, `PluginPrimitive::PreExec` writes zeros to `0x95`, `0xA5`, and `0x83` `[decompile]`.

Consistent with the two setters, the forward glass shader negates `m_localParam[0].xyz` (`-g_psObject.m_localParam[0].xyz`), whereas the `_prim` glass variants read `g_psObject.m_localParam[0].xyz` directly without negation `[shader]`. All forward and primitive reads of `record+0x30` use aligned 16-byte SSE loads (`mulps`, `subps`, `andnps`) `[decompile]`.

Other callers of `LightSearchService::GetLightParamsIntersectOBB` (`0x140227660`) do not supply particle or cloud sunlight from that record: `tpp::ef::impl::GetExternalParameters` (`0x1406BA860`), `tpp::ef::impl::UpdateSkyModel` (`0x140736220`), and `GenerativeCloudsManagerImpl::Update` (`0x140737D70`) read only the hemisphere ambient color at `+0xC0` (generative clouds receive sunlight via `PRIMITIVES`' `m_localParam[1]`, not the search record) `[decompile]`. Only `tpp::ef::Utility::GetSunLight` (`0x1406AD890`, used by `WormholeModelShader::UpdateMaterial` at `0x1406C3B10`) and `tpp::ef::DominantLightSearchJob::Do` (`0x14079A5C0`, via `GetLightParamsIntersectAABB` at `0x1402271E0`) read the search record's sun color at `+0xA0` `[decompile]`. Meanwhile, the sandstorm (`tpp::ef::impl::MulSunLightColor` at `0x140704BD0`) and oceans read `TppAtmosphereJob::GetRawDirectionalLightColor` (`0x1406B22C0`), bypassing `record+0x30` altogether `[decompile]`.

### Summary of forward model limitations

Forward models never receive SSAO, screen-space reflections, or indirect illumination beyond the two-color vertical hemisphere `[decompile]`, `[shader]`. Each draw supports at most three unshadowed point/spot lights and samples a single shadow cascade (`m_shadowProjection2`) with one `SampleCmp` lookup at `t8` (bound by `PluginShadow::UpdateShaderShadowMatrices` during `PreExec`) `[decompile]`, `[shader]`. Cloud shadows and terrain self-shadows are not applied to forward draws `[decompile]`, `[shader]`.

## Forward model shader families

### Emissive `fox3dfw_constant_*` models

The emissive forward family comprises 15 shader sources (15 catalog hashes): `fox3dfw_constant` (`0xD726ED1E`), `fox3dfw_constant_srgb` (`0x6CA8AA97`), `fox3dfw_constant_srgb_auto` (`0xD823C6D0`), `fox3dfw_constant_atuo` (`0xB038207B`, note spelling in engine source), `fox3dfw_constant_ndr` (`0xE10CED4B`), `fox3dfw_constant_gradation_ndr` (`0x7821F6B6`), additive variants `fox3dfw_cnst_*_ad` (`0x8FEC6225`, `0xF1DF18D2`, `0x909EEB9A`, `0x521F58DE`), `_prim` variants (`0xCEFD8218`, `0x24B3F57D`, `0x50C0D2AA`, `0xE04673F6`), and `tpp3dfw_constant_scroll` (`0x941FCB02`) `[game files]`, `[shader]`. None of them reads `cb3` or receives shadows `[shader]`.

| Shader (hash) | Key inputs | Behavior |
|---|---|---|
| `fox3dfw_constant` (`0xD726ED1E`) | `t0` diffuse (linear) | Unlit `tex * m_materials[0].rgb * m_materials[1].x * exposure.z`, fog, dither, sRGB encode, premultiply `[shader]` |
| `fox3dfw_constant_srgb` (`0x6CA8AA97`) | `t0` diffuse (sRGB-decoded in shader) | `lin(tex.rgb) * m_materials[0].rgb * m_materials[1].x * exposure.z`, fog (`rgb * fog.a + fog.rgb * m_fogParam[1].y`), clamp to 32, sRGB encode, premultiply; `alpha = tex.a * m_materials[0].a * TEXCOORD1.z` `[shader]` |
| `fox3dfw_constant_srgb_auto` (`0xD823C6D0`) | Same as `_srgb` | Adds per-vertex scale factor from `v1.z` `[shader]` |
| `fox3dfw_constant_atuo` (`0xB038207B`) | `t0` (no sRGB decode) | Unlit with per-vertex scale `[shader]` |
| `fox3dfw_constant_gradation_ndr` (`0x7821F6B6`) | `t0.y` as alpha | Unlit two-color vertical gradient interpolating `m_materials[0]` to `m_materials[1]` by `uv.y`, dithered `[shader]` |
| `tpp3dfw_constant_scroll` (`0x941FCB02`) | `t0`, `t1` `g_tex_layer`, `t2` `g_tex_layerMask` | Unlit scrolling emissive layer using UV scroll rates in `m_materials[2]` `[shader]` |

Emissive forward models write depth and blend inside `ALPHA_MODEL` (or `PRIMITIVES` pass B for `_prim` variants) `[capture]`. In captures, `fox3dfw_constant_srgb` reaches 340 draws in the Mother Base 2:00 am frame (lamps, signs, and screens), `fox3dfw_constant_srgb_auto` reaches 11–17 draws at Mother Base, and `fox3dfw_constant_gradation_ndr` appears in 5 draws in the sortie frame (gradient cards/beams), while the Afghanistan hillside frame has almost none `[capture]`. Because the exposure multiply occurs inside the pixel shader, the emitted radiance before exposure is `texture * m_materials[0].rgb * m_materials[1].x` `[shader]`. The parameter names backing those two packed vectors reside in the Lua packing table, not the executable `[decompile]`.

### Lit forward models, `fox3dfw_water_cover`, and `OVERLAY_MODEL`

Non-glass lit forward model shaders include `ModelForward`, `fox3dfw_lambert` (`0x6E13C5A5`), `fox3dfw_lambert_prim`, `fox3dfw_blin`, and `fox3dfw_blin_nu` `[game files]`, `[shader]`. `fox3dfw_lambert` reads `t0` diffuse, `t1` normal, and `t8` shadow, evaluating hemisphere ambient + shadowed sun `N·L` + up to three approximated point lights, then fog, dither, sRGB encode, and premultiply `[shader]`.

`fox3dfw_water_cover` (`0xC717A298`) is an asset material drawn by `ALPHA_MODEL` and observed only in the ACC helicopter frame (plausibly rain streaking across the cabin glass) `[capture]`, `[inferred]`. It reads diffuse, normal, specular, animated subnormal, and animation-mask textures alongside `t8` shadow and `t10` `g_MaterialTexture`, receives shadowed sun + three point lights + hemisphere ambient, invokes `GetReflection` without declaring a cube texture, and applies volumetric fog `[shader]`.

`OVERLAY_MODEL` draws `fox::gk::OverlayModel` entities after `POSTFILTER` and `FXAA` `[decompile]`, `[capture]`. The only observed shader in that plugin is `tpp3dfw_TargetMaker` (`0xDE539683`, VS `0x3D3E9DE2`), which renders marked-enemy outlines through cover `[capture]`. It reads noise, gradient, and G-buffer depth (`t2`), reads no `cb3` lights, and blends alpha-over (`SrcAlpha`/`InvSrcAlpha`; `Zero`/`SrcAlpha`) `[shader]`, `[capture]`. `tpp3dfw_constant_sky` (`0x5333C257`), `tpp3dfw_generativeClouds` (`0x22DC672A`), `tpp3dfw_star` (`0x551928AF`), and `tpp3dfw_moon` (`0x94F60488`) are unlit sky/cloud models drawn in `ALPHA_MODEL` `[capture]`, `[shader]`. `tpp3dfw_Wormhole*` (`0xC4B7795C`/`0x91C4A87A`, `0x2B7E283E`/`0xC4BE6ECB`, `0x2B479DA0`/`0xE9351D6A`, `0xE847AD2B`/`0x9E5DECF7`) are unlit except for a material-supplied light direction and color updated by `WormholeModelShader::UpdateMaterial` `[decompile]`, `[shader]`. Unlit catalog siblings `fox3dfw_parallax_refrection(_prim)` and `VolginFire` do not read `cb3` `[shader]`.

## Glass shaders and reflection cubes

### The `fox3dfw_glass_*` family (8 shaders)

The core glass family comprises eight pixel shaders covering three compile-time flags: `USE_COMMONREFLECTION` (binds the area cube at `t11` instead of a material cube at `t2`), `USE_GLASSCOLOR` (uses `t0.rgb` to tint the reflection and `t0.a` as mask, instead of untinted reflection with `t0.r` as mask), and `USE_PRIMITIVE` (drawn in `PRIMITIVES` pass B with two render targets and non-negated `m_localParam[0]`) `[shader]`, `[decompile]`:

| Pixel shader | Hash | Cube slot | `USE_GLASSCOLOR` | `USE_PRIMITIVE` |
|---|---|---|---|---|
| `fox3dfw_glass` | `0xE8162B56` | `t2` (material) | No | No |
| `fox3dfw_glass_color` | `0xA8CEE145` | `t2` (material) | Yes | No |
| `fox3dfw_glass_prim` | `0xF10C0EF2` | `t2` (material) | No | Yes |
| `fox3dfw_glass_color_prim` | `0x9E13D9F8` | `t2` (material) | Yes | Yes |
| `fox3dfw_glass_commonref` | `0x435F181D` | `t11` (area) | No | No |
| `fox3dfw_glass_commonref_color` | `0x8BEEE980` | `t11` (area) | Yes | No |
| `fox3dfw_glass_commonref_prim` | `0xEDDAD3E3` | `t11` (area) | No | Yes |
| `fox3dfw_glass_cnmref_col_prim` | `0x9CA74948` | `t11` (area) | Yes | Yes |

All eight hashes match the shader table in `src/games/mgsv/lighting/forward/glass.hpp` `[shader]`. Texture bindings across the family are: `t0` `inDiffuseTexture` (`s0`), `t1` `inNormalTexture` (`s1`), `t2` or `t11` `reflection_cube` (`g_samplerLinear_Wrap`), `t8` `inShadowTexture`, `t10` `g_MaterialTexture`, `t12` `g_tex_fog`, `t13` `inDepthTexture` (`.y` used for the second render target's depth mask on `_prim` variants), and `t15` `inMesh` (ordered dither) `[shader]`.

Material parameters used by `fox3dfw_glass_*` are `[shader]`:

- `m_materials[0].x`: row index into `g_MaterialTexture` (`t10`), sampled with point wrap at `(m_materials[0].x, 0.75)` to retrieve `F0` `[shader]`. Across 299 glass materials in game data, `F0` is `0.0` on roughly 210 materials and `0.898` on roughly 75 `[game files]`.
- `m_materials[1].xyz`: reflection color tint (`reflection_color`) `[shader]`.
- `m_materials[2]`: `glass_color` (`rgb` tint and `w` paint weight controlling how strongly the glass color overrides the reflection away from grazing angles) `[shader]`.
- `m_materials[3].y`: roughness, mapped to a Blinn-Phong specular exponent via `specular_power = exp2(lerp(12.0, 1.0, m_materials[3].y))` `[shader]`. The reflection cube itself is always sampled sharply at mip 0 regardless of this roughness; roughness only widens the direct sun and lamp highlights `[shader]`.

The shader computes the mirror vector `reflect(eye_direction, normal)` and samples the cube map linearly with wrap addressing `[shader]`. Schlick Fresnel uses the SG approximation `f0 + (1.0 - f0) * exp2((-5.55473 * cosine - 6.98316) * cosine)` where `cosine = saturate(dot(normalize(mirror - eye_direction), mirror))` `[shader]`. Direct lighting uses `lit(LN, HN, specular_power)` across the three local lights in `cb3[2..7]` and the shadowed directional light in `cb5[9..10]` (with distance fade `1.0 - saturate((view_z - m_localParam[0].w) * m_localParam[1].w)` squared), plus hemisphere ambient `cb3[0].xyz * normal.y + cb3[1].xyz` `[shader]`. Critically, the native glass shader lights the baked cube map as though it were diffuse paint: `light = lerp(cube * tint, lerp(glass_color.rgb, cube * tint, fresnel), glass_color.w) * (diffuse + ambient) + specular`, with `opacity = fresnel * mask * vertex_alpha` `[shader]`. Output is multiplied by `m_exposure.z`, fogged from `g_tex_fog`, dithered from `inMesh.w / 128.0`, sRGB-encoded, and premultiplied `[shader]`.

Because every mesh receives a single per-object `ApproximatedLight` ambient pair, both faces of a window separating a dark interior from a bright exterior receive the exact same ambient level `[decompile]`, `[capture]`. In captures, `fox3dfw_glass_commonref(_color)` appears in the ACC helicopter and sortie screens, while `fox3dfw_glass_cnmref_col_prim` and `fox3dfw_glass_commonref_prim` appear in nearly every frame via `PRIMITIVES` pass B `[capture]`.

### `tpp3dfw_MetalicBacteriaGlass` and unused `Prim_TppFxGlassMat*`

In addition to the eight `fox3dfw_glass_*` shaders, the catalog contains two sources (four hashes due to engine shader twins) for metallic-archaea glass: `tpp3dfw_MetalicBacteriaGlass` (`0x7790263D` / `0x8D8CF70C`) and `tpp3dfw_MetalicBacteriaGlass_prm` (`0x223360FA` / `0x9E0B0D2D`) `[game files]`. They belong to the 10-source, 12-hash lit glass group and read `cb5[10]` (sun color) `[shader]`, `[game files]`. They are real asset shaders, though unobserved in the eight-frame forward census `[capture]`.

By contrast, the four particle glass shaders `Prim_TppFxGlassMat*` (`0x81FAB6BD`/`0xF18FBEE5`, `0xA2B54F80`/`0xFD0FEDD6`, `0x41E7233E`/`0xA154DC6D`, `0x2F33CB69`/`0x41CF3E00`, pool slots 30–33 in `tpp::ef::ShaderPoolManager`) are never referenced in retail data: `TppGlassMaterialNode` appears in `0` of `2,497` effect files extracted from every archive `[game files]`. Window glass shards created when a pane breaks are instead drawn by the `TppLiquidMaterial2` shader `Primitive_Liquid2Final` (`0x061E2812` / `0xA5CF9E98`), with 24 of the 321 liquid materials being shards using textures `fx_dstgls06n_ks_alp_clp` (`0x29D169C677B44`) and `fx_dstgls06n_ts_alp_clp` (`0x2B01C666376E9`) `[game files]`.

### Area and material reflection cubes (`t11` vs `t2`)

The area cube `g_ReflectionTexture` (`t11`) is bound once per frame in `PluginAlphaModel::PreExec` (`0x1401CF7B0`) from `SceneReflectionParameter::GetReflectionTextureHandle`, falling back to `ShaderTextures`' default reflection texture when unset `[decompile]`. It is neither a per-material texture nor driven by local SH light probes `[decompile]`. `SceneReflectionParameter::SetReflectionTexture` (`0x140258460`) loads an authored, baked `.ftex` cube map (forcing stream level 2) from four callers `[decompile]`:

- `fox::grx::ReflectionSettingBody::Setup` (`0x141C518E0`) and `Update` (`0x141C51A30`) for area-based setting volumes `[decompile]`.
- `tpp::ReflectionSettingTrapCallback::ExecCallback` (`0x14077DC70`) for trigger/trap volumes `[decompile]`.
- `tpp::sys::WeatherManager::SetReflectionTexture_Lua` and `SetDefaultReflectionTexture` for weather scripts `[decompile]`.
- `GrTools.SetSceneReflectionParameter` from Lua `[decompile]`.

Cube-map resolutions vary by area: 64 texels per face in open Afghanistan terrain, 256 at Mother Base, and up to 512 in special interior areas `[game files]`. Because `t11` is authored at a clear noon and unoccluded by scene geometry, interior glass reflects the exterior area cube `[decompile]`, `[inferred]`. The non-`commonref` glass variants bind a per-material cube map at `t2` instead `[shader]`. The shared table `g_MaterialTexture` at `t10` is backed by global `DAT_142B77F0C` `[decompile]`, `[inferred]`.

## Which forward shaders receive sun and shadows

A scan of the dumped shader assembly finds 144 shaders reading `cb5[10]` (`m_localParam[1]`) through `GetExposureAdjustedSunLightColor` or `GetSunLightColor` `[shader]`: 131 pixel shaders and 13 vertex shaders (exact 13 vs 14 vertex split not re-counted) `[shader]`. No deferred G-buffer shader (`fox3ddf_*`) reads `cb5[10]` `[shader]`.

- 43 `fox::fx` lit particle pixel shaders (`Prim_Poly_*`, `Prim_Trail_*`, `Prim_Poly_SpecLit`) `[shader]`.
- 6 other `fox::fx` primitive pixel shaders (`Prim_Decal*`, `Prim_Sprite_Liquid*`) `[shader]`.
- 62 `tpp` primitive pixel shaders (`Primitive_Liquid*`, rain, smoke, glass shards, rivers, marsh) `[shader]`.
- 14 forward model pixel shaders (`fox3dfw_*`, `ModelForward`) `[shader]`.
- 6 `tpp3dfw_*` pixel shaders (generative clouds, constant sky, bacteria glass) `[shader]`.

By functional group, sun, shadow, ambient pair, local-light, and cube-map inputs break down as follows `[shader]`, `[decompile]`:

| Forward group | Sources / hashes | Writes depth | `cb3[0..1]` ambient | Local lights (`cb3[2..7]`) | Sun (`cb5[9..10]`) and shadow (`t8`/`t14`) | Reflection cube |
|---|---|---|---|---|---|---|
| Sky (`Sky_Draw_*`, `Prim_TppSkyCld3*`, `constant_sky`, `generativeClouds`, `star`, `moon`) | 17 / 19 drawn | No (sky), pass A (dome) | Generative clouds read `+0xC0` only from `GetLightParamsIntersectOBB` | No | Generative clouds and `constant_sky` read `cb5[10]`; no shadow | No |
| Emissive models (`fox3dfw_constant*`, `cnst_*_ad*`, `constant_scroll`) | 15 / 15 | Yes (`ALPHA_MODEL`) | No | No | No | No |
| Lit forward models and glass (`ModelForward`, `lambert(_prim)`, `blin(_nu)`, 8 `fox3dfw_glass*`, `water_cover`, `MetalicBacteriaGlass(_prm)`) | 16 / 18 | Yes (`ALPHA_MODEL`) | Yes (`lp[0]*N.y + lp[1]`) | Up to 3 unshadowed | Yes; 1 cascade (`m_shadowProjection2`), 1 `SampleCmp` | Area `t11` or material `t2` on glass |
| Ocean (`FourierOceanHQ/LQ/Fill`, `24hOcean`, `BaseOcean`) | 5 / 10 (3 drawn on PC) | HQ/LQ yes; Fill no | No | No | Uses `GetRawDirectionalLightColor`; HQ reads `cb3[8]` + 1 shadow map | Constant colors |
| Rivers and marsh (`Prim_TppRiver*`, `MarshModelPrim*`) | 14 / 28 | No | Yes (rivers search at `lightCaptureLocator`) | Rivers 0; marsh 2 | Rivers shadowed (`cb3[8]`); marsh unshadowed | Per-river/marsh cube `t2` |
| Lit particles (`Prim_Poly_Lit*`, `Trail_Lit1*`, `SpecLit`, `Smoke_*`, `HighSpeedDust`) | 48 / 57 | Only `opaque` in pass A | Yes (`lp[0] + lp[1]`, no normal) | 0 to 3 unshadowed | Yes; `_NS` none, base/`_VF` 1 cascade, `_VF_EX` 2 cascades | No |
| Lit fx decals and tracers (`Prim_Decal(_VF)`, `BloodAnm(_VF)`, `BulletLine_Lit(_VF)`) | 6 / 6 | No | `Decal`, `BulletLine`: yes; `BloodAnm`: no | 2 (`Decal`) or 3 (`BloodAnm`, `BulletLine`) | Shadowed (`BloodAnm` also reads `inLightAccDiffuse`) | Specular cube on `BloodAnm` |
| Liquids and rain (`Liquid*`, `LiqSprt*`, `Prim_Sprite_Liquid(_VF)`, `TppFxRain(_Boost)`) | 18 / 29 (lit subset) | No | Liquids: yes; rain: no | 1–2 (liquids), 1–3 (rain) | `Liquid2` shadowed (3-cascade tap); rain has no sun | Fixed `gr_cub01_ks_cbm_nmp.ftex` (`t2`/`t3`) |
| Unlit particles, screen effects, discs, thermography, overlays | ~75 sources | Only `Thermography` | `SandWind`: yes; rest no | No | `SandWind`: yes (unshadowed); rest no | No |

Note on `ALPHA_MODEL` and `ModelForward` shadow behavior: the `fox3dfw_glass_*` shader reads `m_shadowProjection2` with a single `SampleCmp` at `t8` `[shader]`. `OVERLAY_MODEL` (`tpp3dfw_TargetMaker`) binds no lights and no shadow map `[shader]`, `[capture]`.

## Open questions

- Where the FMDL exporter derives the baked routing bits `0x10`, `0x400`, and `0x8000` (and the remaining bits `0x40` and `0x200`) inside the source asset pipeline `[inferred]`.
- The full contents of the Lua shader-assign table mapping every technique name to its `"Forward"` and `"Primitive"` shader names `[game files]`.
- The exact SH-to-hemisphere conversion formula inside `LightSearchService::createLightParams` (`0x1402281E0`), and whether light type 4 represents a global hemisphere light or an SH sky source `[decompile]`.
- Whether `ApproximatedLight` fills the exact same sky/ground packing for primitives as for forward models `[inferred]`.
- Whether any `ALPHA_MODEL` mesh in retail data is completely opaque (`alpha == 1.0` everywhere) `[game files]`.
- Which `OverlayModel` entities exist in retail data besides `TargetMaker`, and which thread runs each plugin's `PreExec` and `MainExec` `[decompile]`.
- Whether `tpp3dfw_MetalicBacteriaGlass` ever draws in mission 10140 or other retail scenes outside the sampled captures `[capture]`.
