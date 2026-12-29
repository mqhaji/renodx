# Frame Loop, Command Lists, and Engine State

This note describes how unmodified *Metal Gear Solid V: The Phantom Pain* (retail build 1.0.15.4, image base `0x140000000`, `IMAGE_SIZE` `0xA01D000`, `IMAGE_TIMESTAMP` `0x6A4CB898`) structures its frame loop, command-list tree, render plugins, startup integrity check, presentation path, pause/loading/cut flags, and cross-run resource identity. Function and class names come from a 2015 development build matched onto retail addresses and are treated as leads unless backed by instructions or call sites. `[decompile]`

Provenance tags used across these notes: `[decompile]` for retail executable decompilation and verified instruction bytes in `src/games/mgsv/engine/build.hpp`, `[shader]` for DXBC assembly or embedded HLSL source, `[capture]` for RenderDoc exports or runtime draw inventories of the unmodified game, `[game files]` for retail data/assets/Lua constants, and `[inferred]` for deductions not directly observed in code or captures.

## Main-Thread Frame Stages and Presentation

One iteration of the main loop executes a single frame across three sequential boundaries that are cross-checked in `src/games/mgsv/engine/build.hpp`: `fox::GameFrame::EnterFrame` (`0x14007F840`, RVA `0x7F840`), `fox::gr::Render::BuildRenderingALL` (`0x1401BD390`, RVA `0x1BD390`), and `fox::gr::dg::DgDx11::Kick` (`0x14024A2C0`, RVA `0x24A2C0`). `[decompile]`

- `fox::GameFrame::EnterFrame` (`0x14007F840`) begins the frame on the main thread, reads input and clock state, and increments the global frame counter `fox::impl::g_kernel_frameIndex` at `0x142C6C7BC`. `[decompile]`
- Simulation jobs run after `EnterFrame`, including `CameraSelectorJob::Do` (`0x140438470`), `TppAtmosphereJob::Do` (`0x1406B0F20`), and `ModelSetupLauncher::Do` (`0x140229E20`) / `ModelSetup::Do` (`0x1402AF590`) before views are built. `[decompile]`
- `fox::gr::Render::BuildRenderingALL` (`0x1401BD390`) calls `fox::gr::Render::buildRendering` (`0x1401BEEC0`, RVA `0x1BEEC0`) to record the frame's command-list tree across three plugin lists (list 0, per-viewport, and list 1). `[decompile]`
- `fox::gr::dg::DgDx11::Kick` (`0x14024A2C0`) runs early in the *next* frame on the main/submit path, before that next frame's build; it traverses the previously built command-list tree via `0x1402483B0`, submits finished lists on the immediate context, and calls `PresentThread::Signal` (`0x14024C170`). A `Kick` and the `Present` that follows it therefore belong to the preceding built frame. `[decompile]`

Swap-chain creation and presentation run on the window thread rather than on the build or submit threads. `[decompile]`

- `RenderInfoDx11::CreateSwapChain` (`0x1402475E0`) posts a helper (`0x140245F80`) to the window thread that fills a `DXGI_SWAP_CHAIN_DESC` and calls `gn::dx11::swapchain::Create` (`0x1419F5830`), invoking `IDXGIFactory::CreateSwapChain` (vtable `+0x50`) and `MakeWindowAssociation` (vtable `+0x40`). `[decompile]`
- The swap-chain descriptor created by `0x140245F80` uses `DXGI_FORMAT_R8G8B8A8_UNORM_SRGB` (`0x1D`), sample count 1, `DXGI_USAGE_RENDER_TARGET_OUTPUT` (`0x20`), 3 buffers, windowed mode, `DXGI_SWAP_EFFECT_DISCARD` (`0`), flags `DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH` (`2`), and refresh numerator/denominator `1` and `60`. `[decompile]` `[capture]` (The field meanings follow from `DXGI_SWAP_CHAIN_DESC` layout offsets. `[inferred]`)
- `RenderInfoDx11` stores the `gn` swap-chain wrapper at `+0x20`, a render target wrapping the current back-buffer view at `+0x28`, its render buffer at `+0x30`, the window handle at `+0x40`, width and height at `+0x58` and `+0x5C`, and a windowed flag (zero for exclusive full screen) at `+0x64`. `[decompile]`
- The `gn` swap-chain wrapper stores the native `IDXGISwapChain*` at `+0x18`; `gn::swapchain::Present` (`0x1419F5990`, RVA `0x19F5990`) loads `+0x18`, zeroes flags, and jumps through vtable `+0x40` (`IDXGISwapChain::Present(interval, 0)`). `[decompile]`
- The present thread (`0x1402461E0`) wakes from `PresentThread::Signal`, posts `0x14024CEE0` to the window thread for each render info, waits for `gn::swapchain::Present` with the sync interval copied from present thread `+0xA0`, then runs `CommandListCluster::ExecReset` and delayed texture-storage creation before setting `+0x9C` and clearing pending flag `+0x98`. `DgDx11::Wait` (`0x14024CBE0`) waits for completion before the next kick. `[decompile]`
- Resize runs through `RenderInfoDx11::ResizeSwapChain` (`0x14024AD80`, RVA `0x24AD80`) and `RefleshSwapChain` (`0x14024AB30`). `[decompile]`
- The source of the sync interval at present thread `+0xA0` and the internal body of `ResizeSwapChain` remain unverified in the available notes. `[inferred]`

## Core Renderer, Backend, and Viewport Structures

Offsets below are verified against instructions in `src/games/mgsv/engine/build.hpp`. `[decompile]`

| Structure | Offset | Field / Meaning |
|---|---|---|
| `fox::gr::Render` | `+0x98` | Pointer to `RenderInfoDx11` |
| `fox::gr::Render` | `+0xA0` | First active `Viewport` in linked list |
| `fox::gr::Render` | `+0xD0` | Frame flags of the build in progress (bit `0x1`: motion vectors requested) |
| `fox::gr::dg::DgDx11` | `+0x188` | Requested render size (width, height) |
| `fox::gr::dg::DgDx11` | `+0x190` | Active render size (width, height) |
| `fox::gr::dg::DgDx11` | `+0x198` | Flags (bit `0x2`: resize requested; bit `0x4`: video settings waiting for `Start`) |
| `fox::gr::dg::RenderInfoDx11` | `+0x14` | Render size |
| `fox::gr::dg::RenderInfoDx11` | `+0x20` | `gn` swap-chain wrapper (`+0x18` holds `IDXGISwapChain*`) |
| `fox::gr::Viewport` | `+0x30` | Next `Viewport` in the renderer's active list |
| `fox::gr::Viewport` | `+0x280` | Current projection matrix (4×4 float) |
| `fox::gr::Viewport` | `+0x2C0` | Current view matrix (4×4 float) |
| `fox::gr::Viewport` | `+0x3C0` | Previous frame's view matrix |
| `fox::gr::Viewport` | `+0x400` | Previous frame's projection matrix |
| `fox::gr::Viewport` | `+0x570` | Pointer to `fox::gr::Camera` |
| `fox::gr::Viewport` | `+0x578` | Sky luminance derived from sky SH coefficient 0 times `SceneAtmosphereParameter+0x294` |
| `fox::gr::Viewport` | `+0x5D0` | Viewport rectangle `(x, y, width, height)` (`+0x5D8` width, `+0x5DC` height) |
| `fox::gr::Viewport` | `+0x608` / `+0x60C` / `+0x610` | Three LOD scales proportional to width |
| `fox::gr::Viewport` | `+0x6E2` | Flags (bit `0x1`: required by `buildRendering` before using viewport) |
| `fox::gr::Camera` | `+0x30` / `+0x70` / `+0xB0` | World matrix, current view matrix, previous view matrix |
| `fox::gr::Camera` | `+0x100` | Flags (bit `1`, value `0x2`: one-frame cutscene camera-cut flag) |
| `fox::gr::Camera` | `+0x118` | Camera center offset |
| `fox::gr::dg::ShaderManager` | `+0x680` | Active projection matrix (singleton RVA `0x2B73668`) |
| `fox::gr::dg::ShaderManager` | `+0x890` / `+0x894` | Dirty masks (projection commit sets `0x9` and `0x8`) |

`fox::gr::Render::UpdateViewportList` (`0x1401BEA90`, RVA `0x1BEA90`) applies queued viewport additions and removals to the singly linked list rooted at `Render+0xA0`. `tpp::ef::Utility::GetMainViewport` (`0x1406AD870`, RVA `0x6AD870`) returns the primary camera viewport pointer; secondary views such as rain depth capture share many of the same plugins. `[decompile]`

## Command-List Tree, Deferred Contexts, and Worker Pools

Each frame the engine records a tree of command-list nodes and submits them in pre-order traversal. `[decompile]`

- The build thread records inline plugin work directly into the current node. `[decompile]`
- A job obtains its own child or sibling node by calling `DgDx11` vtable `+0x560` (`DgDx11::CreateSubCommandContext` `0x1402C53C0` → `DgDx11::Branch` `0x1402C5220`, RVA `0x2C5220`). The first job spawned after inline recording becomes the current node's child; subsequent jobs become siblings. `[decompile]`
- A running worker can branch again through `CommandBuffer::CreateSubCommandContext` (`0x1402D7300`) → `CommandBuffer::Branch` (`0x1402D6F50`, RVA `0x2D6F50`). Both branch functions populate the same subcontext layout: command-list node pointer at `+0x10`, target at `+0x18`, and two 4×4 matrices at `+0x40`. `[decompile]`
- `fox::gr::dg::allocateCommandListNode` (`0x1402C8130`), `CommandListNode::BeginRecord` (`0x1402C7C30`), and `CommandListNode::EndRecord` (`0x1402C7D70`) manage node recording lifetime. `EndRecord` finishes the underlying deferred context and sets bit `0` at `node+0x18`. `[decompile]`
- `CommandBuffer` (`0x1402D6B80` / `0x1402D6E80`) holds its render context at `+0x08` (whose `+0x08` holds `ID3D11DeviceContext*`) and its CPU shadow constant registers (`ShadowConstantRegister`) at `+0x28`. `[decompile]`
- `ShadowConstantRegister` keeps banks of power-of-two stride (`1 << 5 = 32` bytes), CPU data pointer at bank `+0x08`, float4 vector count at bank `+0x18`, total bank count at `+0x108`, dirty mask at `+0x110`, and active mask at `+0x114`. Writes go through `SetVector` (`0x1402C5F30`) and upload via `Flush` (`0x1402C5A10`) / `FlushConstantRegister` (`0x1402D7390`). `[decompile]`

The D3D11 backend wrapper functions live in the `0x1419F4xxx–0x1419F7xxx` range and were verified against the x64 `d3d11.h` ABI (`CreateDeferredContext` vtable slot 27 / `0xD8`, `ExecuteCommandList` slot 58 / `0x1D0`, `FinishCommandList` slot 114 / `0x390`, `GetData` slot 29 / `0xE8`). `[decompile]`

| RVA | Function / Behavior |
|---|---|
| `0x19F4830` | Obtains the D3D11 device, calls `CreateDeferredContext` with flags `0`, and wraps it. `[decompile]` |
| `0x19F4880` → `0x19F6900` | Calls `FinishCommandList(FALSE)` (`RestoreDeferredContextState = FALSE`); stores the resulting `ID3D11CommandList*` at wrapper `+0x08` under atomic operations. `[decompile]` |
| `0x19F6970` | Acquires the finished command list under CPU synchronization and `AddRef`s it (synchronization field is CPU ownership, not GPU completion). `[decompile]` |
| `0x19F60A0` | Resolves a handle, retains the list, acquires immediate-context ownership, calls `ExecuteCommandList(..., FALSE)`, optionally inserts a query marker, and releases the list. `[decompile]` |
| `0x19F4E40` / `0x19F4DD0` | Acquires and releases immediate-context CPU ownership via a mutex, event, owner thread ID, and recursion count. `[decompile]` |
| `0x19F75E0` | Calls `End` on a D3D11 query and returns a packed generation/index token (low 10 bits select the record; issuing does not imply completion). `[decompile]` |
| `0x19F74F0` | Polls a token-associated query via `GetData` (4-byte result), with a fallback path on token mismatch. `[decompile]` |
| `0x2A84A0` | Generic worker loop that waits for a batch, picks a context/list slot, processes typed records, finishes the list, marks completion, and signals worker state. `[decompile]` |
| `0x2C7E70` / `0x2C7F20` | Reads the command-list root from a three-slot ring and resets slot `(current + 2) % 3`. Separate renderer code (`0x24C4A0`) rotates a four-slot collection; there is no single universal buffered-frame count. `[decompile]` |

Workers execute `fox::Job` instances via `fox::JobExecutor::Execute` (`0x140032BB0`) on `fox::WorkerThread<ThreadPool<JobExecutor*>>` (`0x14002C1F0`) or on any thread draining the pool during a wait. Multiple jobs can run concurrently across views or lists without global locks, so deferred-context recording order does not imply CPU wall-clock order or GPU overlap. `[decompile]` `[inferred]`

## RenderPlugin Hierarchy, Categories, and Exec Slots

`fox::gr::Render::buildRendering` (`0x1401BEEC0`) drives three plugin lists per frame: list 0 once before all viewports, the per-view list once for each active viewport, and list 1 once after all viewports. `[decompile]`

For each active plugin node, `RenderPlugin::_Exec` (`0x1401BED80`) invokes the following sequence: `[decompile]`

1. `DgDx11` vtable `+0x290` (`PerformanceEventBegin(pluginName)`). `[decompile]`
2. Plugin vtable `+0x38` (`PreExec`). `[decompile]`
3. Plugin vtable `+0x40` (`MainExec`). `[decompile]`
4. `ExecChildPlugin`, executing child plugins in ascending priority order. `[decompile]`
5. Plugin vtable `+0x50` (`PostExec`). `[decompile]`
6. Plugin vtable `+0x48` (`EndExec`). `[decompile]`
7. `DgDx11` vtable `+0x298` (`PerformanceEventEnd`). `[decompile]`

Vtable slot `+0x30` is `InitRender`, and `+0x58` is the skip path for disabled children. Folded tiny empty stubs in vtable dumps often carry unrelated identical-code-folded names (`tpp::sys::PlayRecordImpl::ProgressFunc` at `0x140645940`, `fox::sdx::ActionEvent::GetParamIntNumber`); treat them as empty stubs. `[decompile]`

Plugin instances, parent-child links, and priorities are mostly data-driven: `RenderPlugin::AddPlugin` (`0x1401BCE90`) inserts each instance under its parent by priority from settings data. Code adds Depth of Field (`DEPTH_OF_FIELD`, priority 200 under `POSTFILTER`) and Tonemap directly. Plugin initialization (`0x1401BC4E0`) reads `parentPluginName`, `priority`, `isActive`, and `execMode` (mapping seven hashed names to values `0–6` at plugin `+0x54`). `[decompile]`

A plugin typically delegates low-level rendering to a `fox::gr::dg::plugins::*` backend object via a pointer field; note that `tpp::ef::atmosphere::impl::DirectionalLightController` stores its light source pointer at `+0x80` (`DIRECTIONAL_LIGHT_SOURCE` in `build.hpp`), while `PluginSunlight` holds its backend pointer at `+0x88`. `[decompile]`

After `POSTFILTER` finishes in the per-view list, the retail order observed in captures and plugin data is: `[capture]` `[decompile]`

1. `FXAA` (`PluginFxaa::MainExec` `0x1402155A0`) — writes primary color after copying it. `[decompile]` `[capture]`
2. `OVERLAY_MODEL` (`PluginOverlayModel::PreExec` `0x140208D00`) — always spawns one job; draws `tpp3dfw_TargetMaker` 3D markers with depth-texture fade. `[decompile]` `[capture]`
3. `PRIMITIVES_UNFILTERED` — spawns two job nodes (empty in all six reference captures). `[capture]` `[inferred]`
4. `DRAW2D` (`Plugin2D::PreExec` `0x1401C0EB0`) — one job drawing `fox::gr::Draw2D` objects sorted ascending by priority at object `+0x28` (`SceneObjectList::AddObject` `0x1401B4C50`, `Draw2DRenderer::ExecuteDraw` `0x1402E7630`, `DrawObject` `0x1402E6BE0`). `[decompile]` `[capture]`
5. `PRIMITIVE_DEBUG` — two jobs if active (empty in reference captures). `[capture]` `[inferred]`
6. `DRAW2D_FRONTMOST` (`PreExec` `0x1401C0ED0`) — one job for watermark (`0xFF`), boot icon, and unnamed overlay (`0xFC`). `[decompile]` `[capture]`
7. `SCREEN_CAPTURE`, followed after `EndViewport` by `DgDx11::EndRender` (`0x140247AC0`), which runs `GammaControl` into the `R8G8B8A8_SRGB` back buffer and ends the frame. `[decompile]` `[capture]`

The `DRAW2D` list contains *both* HUD/UI objects and camera/screen filters (`noise`, `picture`, `interlace`, `radial blur`, `muddled`, `grenade shock`, `damage direction`, `eyelid`, `eyestrain`, `focus bokeh`, `high speed`, water/blood lens drops, FOB wormhole/encounter). `Draw2D::Create(out, priority, flags)` (`0x1401C0190`) routes bit 0 to `DRAW2D_FRONTMOST`, bit 1 to `DRAW2D_SHRINK` (a child of `POSTFILTER` used only by `DropletsFilter`), and all others to `DRAW2D`. Hard-coded priorities include muddled/focus bokeh `2`, water/blood drops `3`, grenade shock `4`, FOB wormhole `5`, damage direction `6`, picture/interlace `7`, FOB encounter `8`, eyelid `9`, video `0x91`, splash `200`, and load indicator `0xFF`; UI models read their priority byte from `+0x49` or `+0xF0` in `fox::ui::Model::CreatePacketBuffer` (`0x141DC15E0`) / `CreatePacketBufferForBackBuffer` (`0x141DC1800`). `[decompile]`

Midway through the `DRAW2D` list, the engine clears the scene depth-stencil buffer, draws a stencil-writing `Draw2D` quad with color writes disabled, and then draws stencil-tested UI elements. The scene depth-stencil buffer is therefore overwritten before `Present`. Normal 2D blends use `SrcAlpha/InvSrcAlpha` for RGB and `Zero/SrcAlpha` for alpha; additive 2D draws use `SrcAlpha/One` and `Zero/One`. Alpha remaining in the primary color buffer is thus a product of source alphas rather than HUD coverage. `[capture]` `[inferred]`

`src/games/mgsv/engine/build.hpp` registers and byte-verifies `FXAA_MAIN_EXEC` (`0x2155A0`), `DRAW_2D_RENDERER_DRAW_OBJECT` (`0x2E6BE0`), `FADE_IO_GET_INSTANCE` (`0x458570`), `FADE_IO_SINGLETON` (`0x2BA33A0`), `FADE_IO_DESTRUCTOR` (`0x457A00`), `GAME_FRAME_ENTER_FRAME` (`0x7F840`), `RENDER_BUILD_RENDERING_ALL` (`0x1BD390`), `DG_KICK` (`0x24A2C0`), `SWAP_CHAIN_PRESENT` (`0x19F5990`), and `RENDER_INFO_RESIZE_SWAP_CHAIN` (`0x24AD80`). `Plugin2D::PreExec`/`MainExec`/`PostExec` and `DgDx11::EndRender` are not currently listed in `build.hpp`. `[decompile]`

## Startup Module Integrity Check (`CheckModuleHook`)

Right after creating the D3D11 device, `DgDx11::Initialize` calls `fox::gr::dg::CheckModuleHook` (`0x1402B9BA0`, RVA `0x2B9BA0`, verified in `build.hpp` as `DG_CHECK_MODULE_HOOK`). `[decompile]`

- `CheckModuleHook` inspects 97 function pointers in the immediate `ID3D11DeviceContext` vtable and verifies that each target address lies inside `d3d11.dll`. `[decompile]`
- If the function returns `false`, `DgDx11::Initialize` fails and the unmodified executable exits immediately with exit code `0` and no window. `[decompile]`
- The conditional jump deciding failure sits at RVA `0x2B9CAB` (file offset `0x2B90AB`, opcode `75` → unconditional `EB` when patched on disk). Entering the function prologue directly and returning `true` satisfies the check without modifying executable bytes on disk. `[decompile]`

## Pause, Loading, Fade, Demo, and Camera-Cut Flags

The unmodified game exposes several distinct CPU-side state flags written on the game thread. Thread-safe reading from the render thread is unverified in the decompile, though all listed status fields are single bytes or 32-bit words. `[decompile]` `[inferred]`

### Camera-Cut Flag and Active Camera Identity

- `fox::gr::Camera` (`*(viewport+0x570)`) carries a single engine cut flag: bit `1` (mask `0x2`) at `Camera+0x100`. `[decompile]`
- `fox::gk::CameraSelector::Act` (`0x140437B60`, job `CameraSelectorJob::Do` `0x140438470`, main instance at `0x142BA1668`) walks registered cameras at `selector+0x90` (count at `+0x88`), selects the first with active byte `+0xE0` set, stores a handle at `selector+0x58` (`GetLatestActiveCamera` `0x1404389C0`, `GetLatestActiveCameraName` `0x140438A10`), and copies `cancelCameraBlur` (`gameCamera+0xE4`) into `fox::gr::Camera+0x100` bit `1`, clearing `+0xE4` in the same step so the flag lasts one frame. `[decompile]`
- `fox::gr::Viewport::ComputePerspectiveProjection` (`0x1401B9490`) first copies current view (`+0x2C0`) and projection (`+0x280`) to previous (`+0x3C0`, `+0x400`), computes new matrices, and if `Camera+0x100` bit `1` is set, overwrites the previous matrices with the new ones and clears the bit—zeroing camera velocity for that frame. `[decompile]`
- Exhaustive search of retail decompiles finds writes to `cancelCameraBlur` (`+0xE4`) only in cutscene code: `fox::demox::Camera::operator()` (`0x14042F020`), `Init` (`0x140430DC0`), `SetNodeObject` (`0x140431D10`), and the copy helper `fox::gk::Camera::CopyWithoutPriorityAndName` (`0x14044D5B0`). No gameplay code sets it for aiming, binoculars, FOV changes, teleports, or respawns (absence by search is not absolute proof). `[decompile]` `[inferred]`

### Pause, Status, Fade, Demo, and Sequence Globals

| State | Retail Address / Offset | Encoding & Observed Values |
|---|---|---|
| Pause bitmask | `0x142B65D48` (pause system `+0x08`, base `0x142B65D40`, rebuilt by `0x1400F1DF0`) | OR of active `TppPause` bits: `SYSTEM` `0x1`, `DEMO` `0x2`, `EFFECT` `0x4`, `PHYSICS` `0x8`, `CHARACTER` `0x10`, `UI` `0x20`, `SUBTITLES` `0x40`, `EVENT_TIMER` `0x80`, `GAME_SEQUENCE` `0x100`, `DEBUG_DRAW` `0x400`, `SOUND` `0x1000`, `RADIO` `0x2000`, `MISSION_SEQUENCE` `0x4000`, `VIDEO` `0x8000`. `[decompile]` Script presets: menu `0x7FFFFFFE`, system menu `0x7FFFFFFF`, loading `0x7FFFFA5E`, game over `0x7FFF9EBE`, mission prep `0x7FFFBA7E`. `[game files]` |
| Named game statuses | `0x142BD61E0` (stride `0x78` bytes, nonzero first byte = set; `GameStatus::Check` `0x14053EAD0`) | Enum `TppGameStatusFlag` (`GameStatus::Start` `0x14053F410`, 38 entries): `0x07` `S_DISABLE_FILTER_EFFECTS`, `0x0A` `S_DISABLE_HUD`, `0x15` `S_IS_TIME_CIGARETTE`, `0x17` `S_IS_CLAIRVOYANCE`, `0x18` `S_IS_BLACK_LOADING` (`0x142BD6D20`), `0x19` `S_IS_STAGE_LOAD_LATE`, `0x1B` `S_IS_SORTIE_PREPARATION`, `0x1C` `S_IS_RESULT`, `0x1D` `S_IS_TITLE_SCREEN` (`0x142BD6F78`), `0x1E` `S_IS_DEMO_CAMERA` (`0x142BD6FF0`), `0x1F` `S_IS_RUST_FOG`, `0x20` `S_STOP_FOR_DEMO`. `[decompile]` |
| Screen fade (`fox::gk::FadeIo`) | Singleton pointer `0x142BA33A0` (`GetInstance` `0x140458570`) | State byte at `+0xB8`: `0` none, `1` fading in, `2` fading out, `3` held faded out (black). Current color `+0x80..+0x8C`, target `+0x90`, remaining time `+0x48`, Draw2D object `+0x38`. `[decompile]` |
| Cutscene playback | `fox::demo::DemoDaemon::s_instance` `0x142C72908` | `IsDemoPlaying` (`0x141AE1170`): primary playback flags at `+0xF8` with bit `4` set and bit `0` clear. `IsDemoPaused` (`0x141AE10D0`). `[decompile]` |
| Sequence / weather vars (`tpp::gm::g_scriptVars`) | `0x142C16920` (`GetScriptVars` `0x1409AA930`) | Location code (`uint16_t`) `+0x10`, mission code (`uint16_t`) `+0x12`, `vars.clock` `+0x5C`, `clockTimeScale` `+0x60`, `weather` `+0x68`, `weatherNextTime` `+0x6C`. `[decompile]` `[game files]` |
| Weather manager (`WeatherManager::s_instance`) | `0x142BD3600` | `WeatherController` `+0x58`, active `WeatherDesc` `+0x80`. Inside `WeatherDesc`: current/next type `+0x10`/`+0x14`, blend `+0x1C`, tags `+0x30`/`+0x31`, tag blend `+0x34`, 149 sorted `0x18`-byte parameter entries starting at `+0x78` (queried by `GetCurrentValueFloat` `0x140550410`), pause byte `+0xEC8`, float clock seconds `+0xED0`, name `+0xEE0`. `[decompile]` |

Note that `WeatherClimateUpdator::Update` (`0x1406B96E0`) copies weather parameter IDs into renderer state every frame; ID `0x205` (cloudiness) writes `*(Atmosphere+0x198)+0x1E0` via `TppAtmosphereJob::SetCloudiness` (`0x1406B29B0`), serving as the single weather ratio that blends baked clear/cloudy sky SH, sun color, and light probes. `[decompile]`

## Engine Resource Handles and Cross-Run Texture Identity

Engine resource handles are 32-bit integers packing a 7-bit type code in the low bits (`handle & 0x7F`) and a pool entry index in the upper bits (`handle >> 17`). `[decompile]`

Known type codes: `1` texture, `3` model, `4` shader technique, `6` input layout, `7` material, `8` model transform, `9` render state, `0x0B` render target, `0x0D` shader object, `0x13` vertex buffer, `0x14` index buffer, `0x15` vertex stream. Entry arrays sit at `+0x08` of each manager singleton. `[decompile]`

A texture's asset path hash persists identically across runs and machines with identical game data, providing a stable identity even when D3D11 resource pointers change during mip streaming. `[decompile]`

- **Texture pool**: `fox::gr::dg::ResourceManagerBase<TextureResource>::m_instance` is at `0x142B73420`. Entry stride is `0x50` bytes (`GetHandleResource` `0x1401B7510`); 12-byte bookkeeping slots sit at `pool+0x20`, and the pool spin lock sits at `pool+0x650`. `[decompile]`
- **Texture row (`TextureResourceDx11`)**: vtable `0x142104710`; `+0x08` stores the path hash masked to 50 bits (`path & 0x3FFFFFFFFFFFF`); `+0x20` stores the full 64-bit `fox::Path` (including file-type bits); `+0x10` points to `TextureResourceDataDx11`. Populated by `FileResourceManager<TextureResource>::CreateResourceFromFilePath` (`0x1402036B0`) after `TextureResource::LoadFromFile` (`0x14023AA30`). `[decompile]`
- **Data wrapper (`TextureResourceDataDx11`)**: `+0x00` points to the `gn` texture wrapper (`ID3D11Resource*` at `+0x10`); `+0x10` points to the `gn` shader-view wrapper (`ID3D11ShaderResourceView*` at `+0x08`). To identify a bound `ID3D11ShaderResourceView*`, match `*(*(row+0x10)+0x10)+0x08` and read `row+0x20`. Because the streamer recreates D3D11 objects as mips stream, invalidate any reverse map entry when a row's view pointer changes. `[decompile]` `[inferred]`
- **Alternative streamer path**: `DgTextureStreamer::s_theTBM` (`0x142B79B18`) holds `0x78`-byte records with the texture row pointer at record `+0x40`. `[decompile]`
- **Material & technique identity**: `CommandBuffer::SetMaterial` (`0x1402D7920`) binds material handles from pool `0x142B743B0` (entry stride `0xD0`: StrCode64 name at `+0x08`, technique handle at `+0x20`, texture handle count in low 4 bits of `+0x25`, texture handles at `+0xB0`). Technique rows sit in pool `0x142B743A8` (stride `0x50`, StrCode64 name at `+0x08`). Model macro packets (`DrawModelMacroPacket` `0x1402D6310`) carry the material row index in bits `0–14` of word 0. `[decompile]`

## Forward Light Search, Sun Clamp, and Probes (Summary Mechanics)

- **Approximated forward lighting**: `fox::gr::dg::ApproximatedLight::SetLightSearchResult` (`0x1402DF000`) writes `0x94` bytes from `LightParams` (`createLightParams` `0x1402281E0`): `+0x00` `(up - down) * 0.5`, `+0x10` `(up + down) * 0.5`, `+0x20 + 0x20*i` up to three local lights (position/attenuation and `color / pi`), `+0x80` minimum distances, and `+0x90` count. Called only from `fox::gr::dg::LightSearchJob::Do` (`0x1402D2950`) on worker threads; uploads to `cb3` slots `0–7` (plus `cb5` slot `0xB` for models). Rivers (`PrimRiverModelInstance::UpdateLightSearchPosition` `0x1406E5420`) substitute the player's position plus `0.3` up unless instance byte `+0x14` is set. `[decompile]`
- **Two sun directions**: `Atmosphere::CalculateSunAndMoonDirection` (`0x14079DC30`) stores true ephemeris unit vectors pointing toward the ground at `Atmosphere+0x140` (sun) and `+0x160` (moon), with `w = +1` rising / `-1` setting. `DirectionalLightController::UpdateLightDirection` (`0x14079D330`) clamps surface light elevation using `limit` angles at `controller+0x88` (sun) and `+0x8C` (moon) and fixed horizon-crossing vectors at `controller+0x10..+0x40` (`fixed.y = -sin(limit)`), giving `atan(sin(limit) / cos(trueElevation))` (about `25.9–27.2°` for a `29°` authored limit). Deferred lighting, cascades, and forward shaders read the clamped light; the sky, fog, clouds, and oceans read the true direction via `GetLightDirection` (`0x1406B1D50`) / `GetSunDirection` (`0x1406B2490`). `[decompile]` `[capture]`
- **Sky SH & probe volumes**: `fox::gr::SphericalHarmonicsSkyLight::SetCoefficients` (`0x1401F4330`, only called from `Atmosphere::UpdateSkyLight` `0x14079ECC0` when dirty bit `0x20000` of `Atmosphere+0x3E0` is set) writes nine `float4` vectors to `*(light+0x48)+0x90` (RGB scaled, alpha preserved). `TppLightProbeSet` (`0x142BED420`) blends probe SH coefficients across time keys, weather ratio, and linked lamp rates (`TppLightProbeManager::SetLightRate` `0x1406C5380`). Probe shape indices (`0` box `DEFAULT`, `1` `TRIALGULAR_PRISM`, `2` `SEMI_CYLINDRICAL`, `3` `HALF_SQUARE`) select the hull mesh and `SSLighting2_SH_MultiBlend` / `SSLighting2_SH_Occlusion` pixel shader in `LocalDrawSphereMap` (`0x140307240`), whereas the CPU forward light search ignores shape and uses only the box and inner scales (`GetWeightAtLocation` `0x14026CE80`). `[decompile]`
