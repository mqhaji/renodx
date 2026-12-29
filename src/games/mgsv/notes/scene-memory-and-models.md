# Scene memory and models

This note documents how unmodified retail build 1.0.15.4 of *Metal Gear Solid V: The Phantom Pain* stores, locks, streams, skins, instances, and shades its 3D scene in memory. It covers the scene semaphore and frame-build lock point, resource handles and manager singletons, `.fmdl` vertex/index/bone buffers, the skinned bone ring and vertex skinning formula, settled flags and hidden parked models, material technique texture/parameter/packing lists, instanced clones and vegetation streams (including off-screen tree block hiding), the terrain height atlas and hole list, and local light lists with LOD fades. Every virtual address assumes image base `0x140000000` (`RVA = VA - 0x140000000`); PE timestamp `0x6A4CB898`, image size `0xA01D000`.

Evidence tags: `[decompile]` retail decompilation or exe disassembly/bytes (dev symbols used only for names); `[shader]` shader assembly, decompiled HLSL, or constant-buffer reflection; `[capture]` frame captures or runtime scene censuses of the unmodified game; `[game files]` shader catalog entries or extracted asset data; `[inferred]` reasoning from the tagged evidence, not directly observed.

## Scene semaphore, lock point, and frame build

### Locking and scene type lists

The scene list semaphore `g_queueSceneObjectSemaphore` (`0x142B93C98`) is initialized with count `1` and maximum `1` (`0x141FDE740`) `[decompile]`. It has only four runtime users `[decompile]`:

- `DgDx11::Start` (`0x14024C220`): waits on the semaphore as its final statement `[decompile]`.
- `EndBuildRenderingWin::Do` (`0x140311D70`): posts the semaphore as its only work `[decompile]`.
- `Scene::DequeueImmediate` (`0x1401B5330`) and `DelayedDequeueManager::ExecuteReservedDequeue` (`0x1401B5640`): wait, unlink the object under `g_sceneMutex`, and post `[decompile]`.

Between `DgDx11::Start` and `EndBuildRenderingWin::Do`, no object can be removed from any scene type list `[decompile]`. Objects join type lists only during `Scene::QueueUpdate` (`0x1401B5BF0`, called solely from `Scene::Update` at `0x1401B60F0`) under the scene's pending-queue spin lock (`scene+0x50`, queue at `+0x38`, count at `+0x48`) `[decompile]`.

The frame build runs in `fox::gr::Render::BuildRenderingALL` (`0x1401BD390`), invoked by pool job `fox::gr::BuilderJob::Do` (`0x140297790`, registered by `fox::gr::Daemon::createJobs` at `0x1401FE4C0`) `[decompile]`:

1. `GraphicsSettingManager::Update`; skips the build if it returns `false` `[decompile]`.
2. `Scene::ExecuteDelayedDequeue` (`0x1401B5500`) `[decompile]`.
3. Acquires `g_renderMutex` `[decompile]`.
4. `DgDx11::Start` (`0x14024C220`): runs `Dg::SwitchClock` (`0x140205330`: runs every manager's `ExecManagement`, then `ResourceAccessor::SwitchBuffer` at `0x14029E140`), resets state, starts a command list cluster, and waits on `g_queueSceneObjectSemaphore` `[decompile]`.
5. For each scene in the chain starting at `g_sceneTop` (`0x142B73298`): runs `Scene::Update` (`0x1401B60F0`) → `QueueUpdate`, bound-cluster updates, and light-search updates `[decompile]`.
6. For each scene: runs `Scene::SetModelSetupLauncherJob` (`0x1401B5F20`, when `scene+0xE8` bit `2` is set; enumerates `Model`, `ModelArray`, `TextureRequestObject`, and `TerrainDraw2` lists) and `dg::JobStack::Flush` `[decompile]`.
7. For each render: runs `Render::buildRendering` (`0x1401BEEC0`), or only `UpdateViewportList` (`0x1401BEA90`) when rendering is disabled `[decompile]`.
8. `DgDx11::End` (`0x1402478F0`), releases `g_renderMutex` `[decompile]`.

`EndBuildRenderingWin::Do` (`0x140311D70`, 32 bytes, dispatched via vtable by `EndBuildRenderingJob::Do` at `0x1402DC6E0`) is created in `DgDx11::Initialize` (`0x1402BA1B0`) with sync point `1` as input and sync point `10` as output `[decompile]`. `BuilderJob` and `Scene::SetModelSetupLauncher` (`0x14022B7B0`) both output sync point `1` (and when the texture streamer is active, texture enumeration waits on the "model setup end" packet at `scene+0xA0`) `[decompile]`. At the entry of `EndBuildRenderingWin::Do`, the semaphore is still held, list membership cannot change, and this frame's bone rings and world matrices are finalized `[decompile]`, `[capture]`. Runtime census confirms it executes once per `Present` on varying worker pool threads, and the frame's scene lists are built, recorded, and executed within the same `Present` interval `[capture]`.

Each scene keeps type lists at `scene+0x30`, indexed by `(typeNumber - 1)`, with global type numbers `[decompile]`:

- `Model`: `0x1429E51B4` (`ModelArray`: `0x1429E5B7C`) `[decompile]`.
- `LightSource`: `0x1429E6230` (`SphericalHarmonicsLightSource`: `0x1429E55B4`, sky SH light: `0x1429E55B8`) `[decompile]`.
- `Clone`: `0x1429FED14`, `CloneDecal`: `0x1429FED18`, `CloneDataStream`: `0x1429FED38` `[decompile]`.
- `TerrainDraw`: `0x1429E5614`, `TerrainDraw2`: `0x1429E5618`, terrain depth plugin: `0x1429E5654` `[decompile]`.
- `TextureRequestObject`: `0x1429E55F4`, occluder: `0x142B75D60` `[decompile]`.

Note that game code writes fields such as `Model+0x1A4` (hidden mask) without acquiring the semaphore; the semaphore guarantees list membership stability only `[decompile]`.

### Resource handles and manager singletons

A resource handle is a 32-bit integer: bits `0–6` (`handle & 0x7F`) hold the type code, and bits `17–31` (`handle >> 17`) hold the entry index into `*(manager + 8) + index * entrySize` `[decompile]`.

| Type code | Resource | Entry size | Manager singleton global |
|---|---|---|---|
| `0x01` | Texture | `0x50` | `0x142B73420` `[decompile]` |
| `0x02` | Shader resource | `0x30` | `0x142B73668` `[decompile]` |
| `0x03` | Model resource | `0x40` | `0x142B743A0` `[decompile]` |
| `0x04` | Shader technique | `0x50` | `0x142B743A8` `[decompile]` |
| `0x05` | Clone resource | `0x60` | Accessed via `DgDx11::CreateClone` (`0x1402BE2C0`) `[decompile]` |
| `0x06` | Input layout | `0x30` | Used via `ModelReader::GetPacketVertexAttrib` (`0x1402D96D0`) `[decompile]` |
| `0x07` | Material | `0xD0` | `0x142B743B0` `[decompile]` |
| `0x09` | Render state | `0x30` | `0x142B77F18` `[decompile]` |
| `0x0C` | Shader file | `0x50` | `0x142B77F70` `[decompile]` |
| `0x0D` | Shader object | `0x30` (size unverified) | Used by 6-argument `setMaterial` (`0x1402D6770`) `[decompile]` |
| `0x13` | Vertex buffer | `0x40` | Used via `ModelReader::GetPacketVertexAttrib` (`0x1402D96D0`) `[decompile]` |
| `0x14` | Index buffer | `0x40` | Used via `ModelReader::GetPacketIndices` (`0x1402D95F0`) `[decompile]` |
| `0x15` | Vertex stream | `0x60` | Used via `ModelReader::GetPacketVertexAttrib` (`0x1402D96D0`) `[decompile]` |

## `.fmdl` buffers, vertex formats, mesh tables, and LOD

### Buffer creation and file-memory lifetime

`gn::dx11::buffer::Create` (`0x1419F64F0`) forwards a `D3D11_BUFFER_DESC` and `D3D11_SUBRESOURCE_DATA` straight to `ID3D11Device::CreateBuffer`, storing `ByteWidth` (`+0x08`), `BindFlags` (`+0x0C`), and `ID3D11Buffer*` (`+0x10`) `[decompile]`. The engine buffer resource stores `{size (+0x20), usageCode (+0x24), sourcePtr (+0x28), sourceOffset (+0x30)}` and points at a 16-byte `{bufferWrapper, cpuPtr}` pair at `+0x10` `[decompile]`:

- Vertex buffer usage `1` (`0x1402BC030`): `D3D11_USAGE_DYNAMIC`, `CPU_ACCESS_WRITE`, no initial data; `cpuPtr` aliases caller memory `[decompile]`.
- Vertex buffer usage `2`: `DYNAMIC`, `CPU_ACCESS_WRITE`, owns an aligned CPU copy freed on destruction (`0x1402BC1D0`) `[decompile]`.
- Vertex buffer usage `3`: `D3D11_USAGE_IMMUTABLE`, `CPUAccessFlags = 0`, `MiscFlags = 0`, initialized from `sourcePtr + sourceOffset`, `cpuPtr = null` `[decompile]`.
- Index buffer usage `1` and `3` (`0x1402BC630`): `D3D11_USAGE_IMMUTABLE`, `CPUAccessFlags = 0`, `MiscFlags = 0`; usage `2` is `DYNAMIC` with an owned CPU copy `[decompile]`.

Models use **usage code `3`** for both vertex and index buffers (`ModelResourceData::ModelResourceData`, `0x1402641D0`), with `MiscFlags = 0` (non-shareable) `[decompile]`. `GetBufferAddress` (vtable `+0x20`, `0x1402BC8E0`) returns `sourcePtr + sourceOffset` for usage codes `1` and `3` `[decompile]`.

Model resource slots (`0x40` bytes in `ResourceManagerBase<ModelResource>::m_instance` at `0x142B743A0`, capacity `+0x10`, used `+0x14`, 12-byte info array at `+0x20`) store the low 50 bits of the file path StrCode64 (`+0x08`), `ModelResourceData*` (`+0x10`), path (`+0x20`), `FmdlFile*` (`+0x28`), and mapped `.fmdl` memory pointer (`+0x30`, magic `'FMDL'`) `[decompile]`. Handles are `(index << 17) | 3` with no generation bits `[decompile]`. `FmdlFile::~FmdlFile` (`0x140212230`) calls `DeleteResource` before freeing the file buffer, and `Model::~Model` (`0x1401C8120`) releases its file pointer (`+0x118`) two delayed-free clocks after releasing the resource, keeping file bytes valid for the entire lifetime of any referencing model `[decompile]`. Resource destruction executes in `ExecManagement` (`0x140267250`) two builds after refcount reaches zero `[decompile]`. `Model::ReloadResource` (`0x1401CD930`) and `CloneManager::ReloadResource` (`0x140299E00`) run from `FmdlFile::DidLoadFile` (`0x1402122E0`) only when reload flag `+0x84` is set `[decompile]`.

### Vertex element tables and packed input layouts

Engine element types map to `DXGI_FORMAT` via table `0x1429FF2A8` (read in `InputLayoutResourceDx11`, `0x1402BB4A0`; byte sizes in `InputLayoutParameter::Determination`, `0x1402794C0`) `[decompile]`:

| Type | `DXGI_FORMAT` | Name | Bytes |
|---|---|---|---|
| `0` | `2` | `R32G32B32A32_FLOAT` | `16` |
| `1` | `6` | `R32G32B32_FLOAT` | `12` |
| `2` | `16` | `R32G32_FLOAT` | `8` |
| `3` | `41` | `R32_FLOAT` | `4` |
| `4` | `14` | `R16G16B16A16_SINT` | `8` |
| `5` | `38` | `R16G16_SINT` | `4` |
| `6` | `10` | `R16G16B16A16_FLOAT` | `8` |
| `7` | `34` | `R16G16_FLOAT` | `4` |
| `8` | `28` | `R8G8B8A8_UNORM` | `4` |
| `9` | `30` | `R8G8B8A8_UINT` | `4` |

File semantic numbers (`0x14210D270`) map through engine semantics (`0x1429FF2D0`) and names (`0x142B49020`) to D3D11 semantics: `0` `POSITION0`, `1` `BLENDWEIGHT0`, `2` `NORMAL0`, `3` `COLOR0`, `4` `COLOR1`, `7` `BLENDINDICES0`, `8–13` `TEXCOORD0–5`, `14` `TANGENT0`, `15` `BINORMAL0` (`5` and `6` unused) `[decompile]`. `ModelResourceData` reads positions as three floats (type `1`) and `TEXCOORD0` as two halves (type `7`) when computing triangle/UV areas `[decompile]`.

`InputLayoutParameter::AddElement` (`0x140278F90`) packs word 0 as: type (bits `0–3`), engine semantic (`4–7`), semantic index (`8–11`), stream slot (`12–15`), extra (`16–19`, `0` for models), byte offset within stream (`20–27`), placeholder/"not in file" flag (bit `28`), and word 1 (`+0x04`) as instance step rate `[decompile]`. Missing semantics in mask `0x7F8F` are inserted with type `9` and bit `28` set `[decompile]`.

File tables inside `.fmdl` are: buffers (`0x10` bytes: `u16` kind `0`=VB/`1`=IB, `u32` size, `u32` offset), layouts (`8` bytes: `u8` stream count, `u16` first stream, `u16` first element), streams (`8` bytes: `u8` buffer index, `u8` element count, `u8` stride, `u8` slot, `u32` buffer offset), and elements (`4` bytes: `u8` semantic, `u8` type, `u8` offset) `[decompile]`. `fox::gr::dg::Model::Initialize` (`0x14026B1D0`) creates per-instance vertex stream resources (type `0x15`, `0x60` bytes: slot mask at `+0x24`, four 12-byte `{vbHandle, byteOffset, stride}` entries from `+0x28`), setting `byteOffset = streamOffset + minElementOffset` and layout element offset `fileOffset - minElementOffset` so their sum recovers the exact offset inside the file buffer `[decompile]`.

### Mesh entries, 16-bit indices, visibility, and LOD

`fox::gr::Model` stores its draw-side `dg::Model*` at `+0x188` and model resource handle at `+0x1B4` `[decompile]`. Inside `dg::Model`: group count `u16` at `+0xB6`, group array at `+0x40` (`0x20` bytes each: `+0x00` file flags, `+0x04` `u16` visibility-group index, `+0x06` `u16` rigid matrix index or `0xFFFF`, `+0x08` `u32` mesh count, `+0x10` first mesh pointer), contiguous mesh array at `+0x48`, LOD table at `+0x50` (8 bytes per `{u32 firstIndex, u32 indexCount}`), LOD count byte at `+0xC2`, and material handle array at `+0x60` (count at `+0x58`) `[decompile]`.

Each `0x30`-byte draw-side mesh entry copies from the file's `0x30`-byte mesh record (`0x14026B1D0`): `+0x00` `u16` material index (file `+0x04`), `+0x02` `u16` bone group or rigid matrix index (file `+0x06`), `+0x04` index buffer handle (first IB in `ModelResourceData+0x18`), `+0x08` vertex stream handle, `+0x0C` input layout handle, `+0x10` optional shader object, `+0x18` pointer into LOD table, `+0x20` `u32` routing flags (file `+0x00`), `+0x24` `u16` minimum index (file `+0x0C`), `+0x26` `u16` vertex count (file `+0x0A`) `[decompile]`, `[inferred]`. Indices are strictly **16-bit (`R16_UINT`, format `0x39`)** with no base vertex (`DrawIndexed(count, first, 0)`) and at most `65,535` indices per macro packet `[decompile]`.

Per-model draw checks in `ExecuteModelDraw` (`0x14025C9B0`) require `(model+0x1A4 & ctx+0x14) == 0`, `(ctx+0x1C & (model+0x1AC ^ ctx+0x20)) == 0`, `(model+0x1A8 & ctx+0x24) != 0`, and a non-zero transform handle at `*(model+0x188) + 0x98` `[decompile]`. In `PluginModel::MainExec` (`0x1401CCD80`), `ctx+0x14 = 1 << viewport+0x5E4` (per-viewport hide mask; `StaticModelBody::SetVisible` writes `0` or `0xFFFFFFFF`), `ctx+0x1C = 0x30`, `ctx+0x24 = viewport+0x70C` (view group mask), and `ctx+0x30` is the main camera position `*(viewport+0x570)+0x60` `[decompile]`. `PluginShadow::MainExec` (`0x1401EB190`) writes the **same main camera position** into its shadow packet, so sun shadow cascades select model LODs relative to the camera, not the sun `[decompile]`. Model LOD selection (`Model::CalcLodParam2Vector`, `0x1401C8B20`) is computed transiently per pass and never stored back on the `Model` `[decompile]`. Mesh routing bits `16–19` compare against the size-based rejection level `out[1] = clamp(6 * f + 1, 0, 8)`, not the LOD index `[decompile]`. Per-group visibility bytes live at `Model+0x178` (`bit 0` main hide, `bit 1` shadow hide `[inferred]`), and `Model+0x1B8` stores fade alpha `[decompile]`.

CPU-side geometry changes are rare: `ModelDeform2` runs only from `AvatarMeshEditor::ActDeformSkeleton` (custom avatar face), and `ModelVertexColorChange` (`TppDirtyModel`) modifies vertex colors only `[decompile]`.

## Skinned bone ring, vertex skinning, and parked models

The standard deferred vertex shader `fox3ddf_blin_vs` (`0xD5B254ED`) declares `cVSObject` at `b5` (`m_viewWorld` at `0`, `m_world` at `64`, `m_useWeightCount` at `128`, `m_localParam[4]` at `144`) and `VSBones` at `b6` (`float4x3 m_boneMatrices[32]` at offset `0` for the current frame and `1536` for the previous frame) `[shader]`. When `m_useWeightCount.x != 0`, it computes `blend = sum(weight[i] * rows(3 * index[i] .. 3 * index[i] + 2))` with integer indices and unnormalized weights, transforms position (`w = 1`), normal (`w = 0`), and tangent (`w = 0`) in **model space**, and only then applies `m_viewWorld` and projection `[shader]`.

`setupModel` (`0x1402AF610`) builds the palette in model space for both representations `[decompile]`:

- When `Model+0xFA` bit `0` is clear, bones at `Model+0xE0` (`64` bytes each, count `Model+0xF8`) are in world space and are multiplied by the inverse of `Model+0x40` (world matrix); when set, they are already in model space `[decompile]`.
- Each bone writes one `0x30`-byte entry (three `float4` rows) into the ring buffer at `drawSide + 0x78 + 8 * slot`, adding the rotated negative bind position (`float4` at `+0x20` of the file's `0x30`-byte bone record) so the inverse bind transform is a pure translation `[decompile]`.
- Mesh vertex bone indices index into the mesh's bone group (`mesh+0x02`, up to 32 bones), mapping to model bone indices in the ring `[decompile]`, `[inferred]`.

Ring advancement is governed by flags in `Model+0x1AC` `[decompile]`:

- `0x04`: pose or transform changed since the last setup `[decompile]`.
- `0x40`: jump / do not advance the ring `[decompile]`.
- `0x08`: settled (nothing changed) `[decompile]`.

When `0x04` is set and `0x40` is clear, `previousSlot` (`+0xC4`) becomes `(current - step(+0xB0) + length(+0xC5)) % length` and `currentSlot` (`+0xC3`) becomes `(current + 1) % length` `[decompile]`. Otherwise, if `0x08` is already set, `setupModel` returns immediately without rewriting the palette; if not, it sets `0x08`, copies current world to previous world, and sets `previousSlot = currentSlot` `[decompile]`. Bits `0x04`, `0x40`, and `0x2000` are cleared at the end (`Model::ReloadResource` sets `0x04` and clears `0x08`) `[decompile]`. The draw-side transform's `+0x1E` bit `0` mirrors the settled flag for motion vectors `[decompile]`. Always read the active slot byte at `+0xC3` rather than slot `0`; likewise, **never read bone matrices back from `VS b6`** because each mesh overwrites only its bone group's slice (leaving stale bones from prior draws in the rest) and the main pass never writes the previous-frame half at offset `1536` `[capture]`.

### Scene census snapshot (retail spots)

Reading the type lists at the entry of `EndBuildRenderingWin::Do` (`0x140311D70`) yielded the following steady counts (1,104 of 1,104 character draws across 24 frames matched the ring slot read at that point) `[capture]`:

| Metric (standing still) | Afghanistan | Africa | Mother Base |
|---|---|---|---|
| Total models (skinned) | `1,463` (`818`) | `1,454` (`935`) | `1,620` (`300`) |
| Visible skinned models (of which trees) | `548` (`342`) | `591` (`530`) | `101` (`0`) |
| Moving visible skinned models / total bones | `232` / `2,809` | `232` / `1,582` | `94` / `2,613` |
| Hidden skinned models (nearly all parked at origin) | `270` | `344` | `199` |
| `ModelArray` instances | `4,306` | `4,437` | `5,230` |
| `CloneDataStream` streams / instances | `446` / `95,866` | `327` / `28,684` | `0` / `0` |
| `LightSource` entries on list | `50` | `240` | `1,121` |
| Distinct `.fmdl` files | `462` | `363` | `482` |

Hidden parked pools account for 199–344 skinned models per area sitting near the world origin `[capture]`.

## Material techniques, packing, textures, and alpha test

### `MaterialResource` and `ShaderTechnique`

Each `MaterialResource` entry (type `7`, `0xD0` bytes, manager `0x142B743B0`) contains: name StrCode64 (`+0x08`), content hash (`+0x18`), technique handle (`+0x20`, type `4`), packed vector count (`+0x24`), texture count low nibble and VS texture count high nibble (`+0x25`), eight `float4` packed vectors (`+0x30..+0xAF`), and eight `uint32` texture handles (`+0xB0..+0xCF`) `[decompile]`. `BindShaderTechnique` (`0x14027A660`) presets slot `0` to `GRAY` and slot `1` to `DUMMY_NORMAL` `[decompile]`.

Each `ShaderTechnique` entry (type `4`, `0x50` bytes, manager `0x142B743A8`) stores name (`+0x08`), texture name list (`+0x20`), parameter name list (`+0x28`), packing list (`+0x30`), and `0x10`-byte shader table entries (`+0x38`, count `+0x40`) `[decompile]`. All three lists share `{u32 count; u32 capacity; T* data (+0x08); inline storage (+0x10)}` `[decompile]`. Name lists hold low-32-bit StrCode hashes (`Base_Tex_SRGB` `0x7BE81B61`, `WindDir` `0xCA1F3B7A`) `[decompile]`. In the packing list, byte `c` of vector `v` encodes `(parameterIndex << 2) | sourceComponent` (`0x14027A1C0`, `0x140268A00`), letting components scatter across vectors `[decompile]`. Lists are populated from Lua via `GrTools.SetShaderParameterPackingTable` (`0x140200C00`) `[decompile]`.

Neither `ShaderTechnique` nor `MaterialResource` holds alpha-test, two-sided, or decal flags; those live in the mesh routing word `[decompile]`.

`dg::Model::InitializeMaterial` (`0x14026C750`) fills each material from `0x10`-byte `.fmdl` records (`+0x04` technique index, `+0x06` texture count, `+0x07` parameter count, `+0x08` first texture ref, `+0x0A` first parameter ref), calling `GetReplaceTechniqueHandle` (`0x1402695A0`) and `NormalizeMatParamIndex` (`0x140269D30`) `[decompile]`. At draw time, `setMaterial` (`0x1402D6A60` ordinary; `0x1402D6770` with pass overrides when flags `& 0xFFFF80 != 0`) and `CommandBuffer::SetMaterial` (`0x1402D7920` for clones, decals, primitives, and 2D) bind `cb4` `m_materials[8]` and pixel textures `t0..tN` directly by slot order without name lookup `[decompile]`.

Runtime edits go through `MaterialModifier2` arrays on `Model+0x138` (count `+0x130`): `+0x10` material ID, `+0x14` bit `0` dirty, `+0x20`/`+0x28` sorted 8-byte `{u32 nameHash, u32 info}` (bit `31` dirty, bits `29–30` kind `1`=vector/`2`=texture, bits `0–28` index), `+0x38` vectors, `+0x48` texture handles `[decompile]`. `Model::UpdateMaterial` (`0x1401CEA50`) calls copy-on-write `DetachResource` (edits in place if refcount is `1`, else allocates a new handle), applies updates, and re-attaches `[decompile]`.

### Textures, streaming, and sRGB replacement

Texture entries (type `1`, `0x50` bytes, manager `0x142B73420`) hold `TextureResourceDataDx11*` (`+0x10`), streamer proxy index (`+0x34`, `-1` if non-streamed), streaming scale (`+0x3C`), and flags (`+0x44` bit `0` = sRGB) `[decompile]`. `TextureResourceDataDx11` stores the `gn` texture (`+0x00`, `ID3D11Texture2D*` at `+0x10`), staging copy (`+0x08`), `gn` SRV (`+0x10`, `ID3D11ShaderResourceView*` at `+0x08`), CPU sub-resource table (`+0x60`, stride `0x20`), type (`+0x68`: `1`=2D, `2`=3D, `3`=cube), engine format (`+0x74`), creation flags (`+0x78`: bit `0` CPU copy, bit `0x2000` sRGB), dimensions (`+0x7C`/`+0x7E`/`+0x80`), mip count (`+0x82`), flags (`+0x84`: `0x100` created, `0x80` sRGB, `0x20` cube, `0x10` BC), and array size (`+0x86`) `[decompile]`. All textures are created with `D3D11_USAGE_DEFAULT`, `BindFlags = 8` (SRV), `CPUAccessFlags = 0`, and `MiscFlags = 0` (`4` for cubes) — never shareable `[decompile]`.

Streamed textures allocate up to `0x1310` (`4,880`) `0x78`-byte proxies at `*(*(0x142B79AE8) + 8)` with at most 3 levels (minimum resident size `full >> 2`) `[decompile]`. Each level creates a brand-new D3D11 texture (`full >> (top - L)`, `0x1402197F0`); `DgTextureStreamer::PostCreation` (`0x14021E2D0`) swaps it onto the texture entry and places the old object on the delayed-free list at streamer `+0x69178` (called from `DoLoadEntry`, `DoUpgradeEntry`, `doDegrade`, `pftxsWaitForDecompression`) `[decompile]`. `ApplySrgbCorrection` (`0x14023DF50`) / `ReplaceTextureForSRGBCorrection` (`0x140240290`) likewise replace the D3D11 texture when the sRGB flag flips `[decompile]`. Texture streaming density is evaluated across all models in `enumrateGrModelTexture` (`0x1402B1A50`) with **no frustum culling** `[decompile]`.

Engine format codes to `DXGI_FORMAT` (`0x14023FAD0–0x14023FC11`): `0x4000` `71`/`72` (BC1/sRGB), `0x4001` `74`/`75` (BC2/sRGB), `0x4002` `77`/`78` (BC3/sRGB), `0x4003` `83` (BC5), `0x84` `87`/`91` (BGRA8/sRGB), `0x81` `65` (A8), `0x82` `49` (R8G8), `0x53` `85` (B5G6R5), `0xA4` `24` (R10G10B10A2), `0x101` `56` (R16), `0x104` `11` (RGBA16 UNORM), `0x1104` `10` (RGBA16F), `0x1102`/`0x10001102` `34` (RG16F), `0x1201` `41` (R32F), `0x1204` `2` (RGBA32F), `0x2101`/`0x3101` `55` (D16), `0x2182` `45` (D24S8), `0x3182` `20` (D32FS8) `[decompile]`.

### Alpha test and G-buffer pixel shaders

G-buffer pixel shaders write three targets (albedo, normal, material — no emission) and share two discards using ordered-dither texture `g_tex_mesh` (`t15`, point wrap at `(SV_Position.xy - 0.5) * 0.125`): `diffuse.a - g_tex_mesh.w * cb0[0].w < 0` and `COLOR0.w - g_tex_mesh.x < 0` `[shader]`. Render-state bits `4–7` (`0x1402BBC20`) select the threshold and texture built in `0x14023C5D0` (`8×8`, ordered table `b = 0..63`): mode `1` (`(0,0,0,0)`, no discard), mode `2` (`1/256`), modes `3` and `5` (`1.0` with `GRAY_FLAT` `(B=1, G=1, R=4b+2, A=64)` → fixed `64/255 ≈ 0.251` alpha test), and mode `4` (`1.0` with `MESH_PATTERN` `(B=1, G=1, R=4b+2, A=2b+1)` → stipple passing alpha `>= 0.5`) `[decompile]`, `[shader]`.

- `fox3ddf_blin_ps` (`0x9719E840`): `t0` diffuse (sRGB), `t1` normal (`X` in `A`, `Y` in `G`), `t2` SRM (`R` specular, `G` roughness, `B` to normal alpha), `m_materials[0].x` palette index `[shader]`.
- `fox3ddf_blin_layer_bl_ps` (`0x1845869B`): adds `t3` layer (`TEXCOORD0.zw`) and `t4` layerMask (`R`, `TEXCOORD0.xy`), blending in linear light `[shader]`. (`fox3ddf_blin_layer_mul_ps` `0x35DD2BDE` shares bindings `[shader]`.)
- `fox3ddf_blin_dirty_ps` (`0x235FDC90`): adds `t3` `g_tex_Dirty` weighted by vertex `COLOR0.rgb` (`w.z` wetness, `w.y` dirt, `w.x` blood), adjusting albedo and roughness `[shader]`.
- `fox3ddf_translucent_ps` (`0x58919848`): adds `t3` `g_tex_translucent` to RT2 alpha `[shader]`.
- `fox3ddf_fast_wave2_clone_ps` (`0x558D8C92`): `t0` only, `m_materials[0].x / 255` palette index, `m_materials[1].y` roughness, `m_materials[1].x` specular `[shader]`.

## Instanced clones, vegetation streams, and `ModelArray`

### `CloneDataStream`, `Clone`, and `ModelArray`

Grass, bushes, scattered props, and distant trees live on two scene lists: `CloneDataStream` (`0x120` bytes, `0x14029F660`) and `Clone` (`0xE0` bytes, `0x14029E170`) `[decompile]`. `CloneResourceDataDx11` (`0x1402BD420`) builds input layouts from the same `.fmdl` file pointer with four per-instance elements in slot `3`: `TEXCOORD2..5`, type `0` (`R32G32B32A32_FLOAT`), offsets `0x00, 0x10, 0x20, 0x30`, instance step `1` `[decompile]`.

- `CloneDataStream` holds: view exclusion mask (`+0x40`), draw-side clone object (`+0x50`), clone resource handle (`+0x58`, type `5`), 24-byte placement record pointer (`+0x68`, pointing straight into `.obr`/`.obrb` memory), optional 16-byte second array (`+0x70`), transform mode (`+0x80`: `1` angles/scales, `2` shear, `3` Y-rotation + uniform scale), bounding box (`+0x90`/`+0xA0`), 16-byte state record array (`+0xB0`), count (`+0xBC`, max `65,535`), mesh pattern array (`+0xC8`/`+0xCC`/`+0xD0`, 8 bytes each), block origin (`+0xF0`), scale min/range (`+0x100`/`+0x104`), and texture request (`+0x118`) `[decompile]`.
- **24-byte placement record**: `+0x00` `float Y`, `+0x04` `i16 X` (`* 1/255` from origin), `+0x06` `i16 Z` (`* 1/255` from origin), `+0x08..+0x0E` four half-floats quaternion `(x, y, z, w)`, `+0x10` `u16` block ID, `+0x12` `u8` plugin class ID, `+0x13` `u8` scale byte (`byte / 255 * scaleRange + scaleMin`), `+0x14` `u32` flags `[decompile]`.
- **16-byte state record**: byte `0` bit `0` hidden, byte `1` alpha (`0–255`), byte `2` mesh pattern (group index), `+0x04` `float` LOD distance factor, `+0x08` parameter copied to instance vertex `+0x30`, `+0x0C` zero `[decompile]`.
- `Clone` holds an array of `0x50`-byte instance records (`+0x90`, count `+0x9C`, capacity `+0xA0`): `+0x00` 4×4 world matrix, `+0x40` hidden bit, `+0x41` alpha byte, `+0x42` pattern byte, `+0x44` LOD factor, `+0x48` parameter `[decompile]`. Creators include bush fade/interaction sets, gimmicks, shell casings, dung, and `fox::fx::CloneShape` `[decompile]`.

Every frame, `PluginClone::MainExec` (`0x140206630`) uses rejection bias `DAT_142B78014` (`fox::gr::PluginClone` rejection length bias per `engine/build.hpp`) and dispatches `InCloneMatirxVisibility::Do` (`0x1402D1DA0`) → `calcCloneMatrixVisibilityAndCreateVertex` (`0x1402DD800`), culling per view and emitting dynamic 64-byte instance vertices (`{s*R00..02, X}`, `{s*R10..12, Y}`, `{s*R20..22, Z}`, `{param, alpha, 0, 0}`) drawn with `DrawIndexedInstanced` using LOD `0` only (`0x1402DD3E0`) `[decompile]`. **No clone of any kind is ever drawn into a shadow map**: only `PluginClone::MainExec` (deferred `0x140207C10` and wireframe `0x1402083E0`) and `CloneManager::ReloadResource` read the clone type numbers, whereas `PluginShadow::MainExec` (`0x1401EB190`) and local-light shadow jobs (`0x1402A4530`, `0x1402A47A0`) walk `Model` and `ModelArray` only `[decompile]`. `DeferredRenderControlClone` (`0x1402076E0`) uses value `0`, mask `0x600`, exclusion `0`, performing alpha testing inside pixel shaders using `cb0[0].w` and `MESH_PATTERN` (`0x1402E9C00`) `[decompile]`, `[shader]`.

`fox::gr::ModelArray` (`0x70` bytes, `0x140239770`/`0x1402398E0`) stores `SharedPtr<Model>` (`+0x40`), count (`+0x4C`), and `dg::ModelArray*` (`+0x60`, world matrix array at `+0x20`) `[decompile]`. Unlike clones, `ModelArray` objects (used by static brush models and gimmicks) do cast shadows `[decompile]`.

### Wind, block streaming, and off-screen tree block hiding

`ObjectBrushBody` loads 128×128 m `.obr`/`.obrb` blocks (`s_initBlockSizeW/H = 128`, `0x142A0D0F0`/`0x142A0D0F4`; block center `origin + ((id % numW)*2 + 1 - numW)*sizeW*0.5` at `0x14048C600`) `[decompile]`. Active streams follow camera **position**, not camera direction (`446` to `407` streams across a 300-unit flight; identical across 8 look directions) `[capture]`.

`BushManager::s_instance` (`0x142BDAFE8`) supplies wind velocity without turbulence (`+0x80`), wind speed (`+0x200`), main camera position (`+0xA0`), main viewport (`+0x208`), and six camera frustum planes (`+0x180..+0x1FF`) `[decompile]`. `ObjectBrushPluginFlutteringGrassImplement::SegmentUpdate` (`0x1405C1570`) and `ObjectBrushPluginBushImplement` (`0x14059E390`) register seven `MaterialModifier2` wind parameters updated by `BushBody::UpdateWind` (`0x1405A3330`): `WindDir` (`0xCA1F3B7A`), `WindOffset` (`0xA89867D5`), `OldWindDir` (`0x5D23D82E`), `WindAmplitude` (`0xA68983EF`), `WindAnimTime` (`0xDE6E7819`), `OldWindAnimTime` (`0xD4EC7988`), and previous amplitude (`0x9DB2FF47`) `[decompile]`. In `fox3ddf_fast_wave2_clone_vs` (`0x13D70FA8`), sway is driven by `UV` weights, `TEXCOORD5.x` (phase), `TEXCOORD5.y` (fade alpha), and `cVSMaterial` `m_materials[1..5]` `[shader]`. Bushes update mesh pattern LODs one quarter per tick (`0x1405A29E0`) and stay unhidden beyond `70` units (`DeactivateImpl` `0x14059D0B0` calls `SetupCloneLongDistance` only) `[decompile]`.

**Off-screen tree block hiding**: `ObjectBrushPluginSkeletonModelImplement::UpdateImpl` (`0x140653870`) tests each tree block (center `+0x50`, radius `+0x84`, range `+0x80`) against `BushManager`'s camera position and six frustum planes `[decompile]`. When outside the frustum, `dispOffAll` (`0x140654260`) sets the hidden bit on every instance across all four LOD streams (`+0xB8..+0xD0`) and dequeues every real tree `Model` (`0x140656AA0`) `[decompile]`. Although `BrushModelObjectInfo::CalcLODLevel` (`0x140654750`) flags squared distance `<= 1225` (`35` units) with `s_extraLodBias` (`0x142A16B30`), runtime census shows **trees in view are mostly real skinned `Model`s at any distance** — up to **508 units** at default Object Distance `2` `[capture]`. In one African view, 695 of 960 tree placements were missing from the active scene lists (though 940 of 960 appeared across look directions, and 500 of 567 in Afghanistan), and **25 Africa tree units use transform mode `0`** rather than mode `3` `[capture]`. The 24-byte placement records at `stream+0x68` remain readable even while hidden `[capture]`.

## Terrain height atlas and hole list

Every terrain draw binds the `128×128` `B8G8R8A8` tile map at `VS t0`, the `1024×2048` `R16_UNORM` height atlas at `VS t1`, `b4` (16 bytes: tile counts and page share), and `b5` (208 bytes: map world origin and size) `[capture]`, `[decompile]`. Capture `hillside` contained 397 terrain draws: 20 `NewTerrain_Depth`, 7 `NewTerrain_PackedMaterial_Near`, 13 `NewTerrain_PackedMaterial`, 5 `NewTerrain_DecalOrthogonal`, 301 `NewTerrain_Decal`, and 51 `NewTerrain_Shadow` `[capture]`. Non-Near terrain pixel shaders also bind `inWorldTexture` at `t9`, a `2048×2048` BC1 whole-map top-down albedo with 10 mips (alongside `t0` 4096² albedo, `t1` BC3 normal, `t2` BC1 SRM, `t4` tile map, `t6` 1024×2048 weight map, `t7` 128² select map, `t8` 16×1 index row) `[capture]`.

Terrain holes are stored in a global array `fox::gr::TerrainDraw::s_terrainHolePtrs`: `u32` count (`0x142B77060`), `u32` capacity (`0x142B77064`), and `BoundingBox**` array pointer (`0x142B77068`) `[decompile]`. `TerrainHoleBody::Activate` (`0x140473C20`) adds its world-space box (`body+0x80`: min then max) via `AddHole` (`0x1401F71C0`) and registers it with `VertexTextureManager` (`s_holeList` `0x142C6CF20`) `[decompile]`. `Terrain2EnumerateHolesJob::Do` (`0x1402D3590`) projects each box's `X`/`Z` extent (ignoring `Y`) into patch `[0, 1]` space, and `MakeMeshIndicesWithHole` (`0x140295E00`) builds a `33×33` vertex (`32×32` quad) patch, scaling hole rectangles by `32` with bias `1/64` and omitting every quad whose four corners are all marked `[decompile]`. (The hole list was empty at the three outdoor census locations because no tunnel was visited `[capture]`.)

## Local light lists and LOD fades

The scene's live light list uses type number `0x1429E6230` (50 lights in Afghanistan, 240 in Africa, 1,121 at Mother Base) `[decompile]`, `[capture]`. `LocalLightSource::GetDimmer` (`0x140261840`) expands a half-float at `light+0x9C` `[decompile]`. Shared parameter block `*(light + 0x40)` stores four LOD parameters (`+0x40..+0x4C`), flags (`+0x54`: bit `9` disables fade, bit `4` clear raises minimum level to `1`, bit `2` enables clipping box), radius level (`+0x5A`, `GetLODRadiusForLevel` `0x1402618D0` = `0.5 * 2^(level & 31)`), and fade type (`+0x5B`) `[decompile]`.

`LightSource::calcLODLevel` (`0x140262A50`) maps projected size squared against `+0x44`/`+0x48` plus `PluginLocalLight::GetLocalLightLodLevelBias()` and `g_AdditionalControl_LodBias` into levels `min..3` `[decompile]`. `calcLODFadeRate` (`0x140262A00`) returns `1.0` for level `-1` and `saturate(1 - (level - 2.0))` otherwise (`DAT_1420A9E50 = 2.0`, read from retail executable bytes, fading from `1.0` to `0.0` between levels 2 and 3), with siblings `calcLODShadowRate` (`0x140262BE0`) and `calcLODSpecularRate` (`0x140262C50`) `[decompile]`. In `BuildLightLocalLightSortJob::Do` (`0x1402CB160`), lights of types `1` and `2` pass their world position (`light+0x80`) and clamp view-depth to a tiny positive value so lights behind the camera never fade out `[decompile]`.

## Open questions

- Exact meanings of routing bits `0x40`, `0x200`, and `0x400`, and the shadow pass's `0x20` / `0x8020` words at packet `+0x124`/`+0x128` `[decompile]`.
- Exact mapping of `WindDir`, `WindOffset`, `WindAmplitude`, and `WindAnimTime` into `cVSMaterial` components in `fox3ddf_fast_wave2_clone_vs` (and the string behind `0x9DB2FF47`) `[decompile]`.
- World `X`/`Z` UV conversion constants for terrain `inWorldTexture` (`t9`), and whether it is bound on Mother Base and Africa `[capture]`.
- Runtime verification of the terrain hole list (`0x142B77060`) inside a map with active tunnels `[capture]`.
- Full contents of the `.fmdl` bone-group table, cloth vertex updates, `ModelArray` instance bit `0x02` / byte `+0x1E`, and gimmick light link sets (`0x14065E920`) `[decompile]`.
- Exact body of `BrushModelObjectInfo::Exchange` (`0x140654E90`) explaining why trees become real `Model`s up to 508 units away rather than 35 `[decompile]`, `[capture]`.
