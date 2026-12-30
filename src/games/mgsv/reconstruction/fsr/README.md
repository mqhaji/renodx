# FSR

The mod loads AMD's FSR DLLs on the [D3D12 device and queue](../../docs/ARCHITECTURE.md#d3d12-bridge) that DLSS and TAA use. It contains AMD's public API headers and a small adapter, no FSR implementation or shaders.

## Installation

Place these two matching DLLs beside `mgsvtpp.exe` and restart the game:

- `amd_fidelityfx_loader_dx12.dll`
- `amd_fidelityfx_upscaler_dx12.dll`

Use the signed files from [`Kits/FidelityFX/signedbin` in AMD's FSR SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v2.4.0/Kits/FidelityFX/signedbin). Upscaling needs no other DLL; [frame generation](../../presentation/README.md#installation) adds one from the same release. The menu names missing files, and failures are in `ReShade.log`.

**The version is AMD's choice.** The SDK takes the newest provider the hardware supports, from the DLL or the driver, and the log names it. SDK 2.4.0 holds FSR 4.1.2, for compatible AMD hardware, and FSR 3.1.6. The mod does not force a version by GPU vendor or get around AMD's checks, and the menu says only **FSR**.

## How it works

- **Inputs** come from the shared preparation: linear HDR color, reverse-Z depth and unjittered motion from the current frame to the previous one in UV units. The adapter adds the pixel scale, camera range, field of view, frame time and jitter.
- **Settings** are AMD's defaults for accumulation and shading change, with the shared 1x1 exposure texture, automatic exposure off, a pre-exposure of 1, no sharpening and no masks.
- **Output** is private linear RGBA16F. The shared encoder writes the encoded scene and the current alpha in the same command list.
- **Contexts.** A size change, a discarded recording or a return from another method creates a new one. Its creation descriptors stay at the same addresses for its whole life.
- **DLLs.** The adapter loads the upscaler before the loader borrows it, and at device teardown destroys the context, unloads the loader, then releases the upscaler. It drops only its own references, so both stay loaded while frame generation uses them. Nothing is unloaded in static destruction, under Windows' loader lock. If the GPU work or the SDK's destruction fails, cleanup stops with the rest intact, the log asks for a restart, and reconstruction accepts no more work.

## Source and license

The seven headers in `sdk/` (four for the API and upscaler, three for frame generation) are unchanged from AMD's [FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0), with its MIT license and folder structure. AMD distributes the signed binaries; read the SDK's license before redistributing them. See AMD's [API guide](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/getting-started/ffx-api.md) for provider selection and loading, and its [FSR 4 guide](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/super-resolution-ml.md) for inputs and hardware.
