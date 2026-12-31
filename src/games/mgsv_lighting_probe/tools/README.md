# MGSV Analysis and Verification Tools

Reusable offline Python and PowerShell scripts supporting the reference notes in [../../mgsv/notes/README.md](../../mgsv/notes/README.md). They live in `mgsv_lighting_probe/tools/` alongside the probe's development scripts so they are removed together before an upstream pull request. Every script uses environment variables or CLI arguments rather than machine-specific paths; none launches the game or modifies game files.

## Environment variables

| Variable | Used by | Value |
|---|---|---|
| `MGSV_DECOMP_DB` | `exe/db.py`, `captures/export.py`, `captures/formats.py`, `captures/names.py`, `weather/fox2_dump.py` | Path to the community decompile SQLite database (`mgsv.db`, opened read-only) |
| `MGSV_DECOMP_DIR` | `exe/db.py` (`mcp` subcommand) | Optional folder holding external MCP helper script mgsv_mcp.py (defaults to the directory containing `MGSV_DECOMP_DB`) |
| `MGSV_GAME_DIR` | `exe/pe.py`, `shaders/embedded_source.py`, `shaders/fxc43.py`, `shaders/check_signatures.py` | Path to the `MGS_TPP` game directory containing `mgsvtpp.exe` |
| `MGSV_SHADER_DUMP` | `shaders/embedded_source.py`, `shaders/fxc43.py`, `shaders/check_signatures.py` | Shader dump directory (defaults to `<MGSV_GAME_DIR>/renodx-dev/dump`) |
| `RENODX_ROOT` | `shaders/preprocess.py`, `shaders/check_signatures.py`, `shaders/check_all.py`, `shaders/check_ports.py` | Repository root (defaults automatically relative to this folder) |
| `FXC_PATH` | `shaders/preprocess.py`, `shaders/check_signatures.py`, `shaders/check_all.py` | Path to `fxc.exe` (defaults to `<RENODX_ROOT>/bin/fxc.exe`) |
| `D3DCOMPILER_43_DLL` | `shaders/fxc43.py` | Path to `D3DCompiler_43.dll` (defaults to `D3DCompiler_43.dll` on the DLL search path) |
| `PT_PC_TOOLS` | `weather/fox2_dump.py`, `effects/graph.py` | Folder holding external fox2.py and vfx.py parsers |
| `GZSTOOL_DIR` | `weather/qar_extract.ps1` | Folder holding `GzsTool.Core.dll`, `CityHash.dll`, `Zlib.Portable.dll`, and `qar_dictionary.txt` |
| `MGSV_GAMEDATA_DIR` | `weather/values.py`, `atmosphere/atsh.py` | Root of unpacked game data (`Assets/tpp/...`) |
| `MGSV_RDC_DIR` | `atmosphere/fog_readers.py` | Folder holding RenderDoc outline.py and `exports/` |
| `MGSV_WATER_DATA` | `water/glow_reference.py`, `water/sea_sim.py` | Folder holding captured water `.npy` dumps (defaults to `.`) |
| `MGSV_ENGINE_LOG` | `scene/trees.py` | Path to a read-only process-reader helper (engine_log.py) |

## Scripts by folder

### `exe/`

- `db.py`: Read-only CLI queries over the community MGSV decompile database (`fn`, `callers`, `callees`, `vtable`, `strings`, `find`, and `mcp`). Requires `MGSV_DECOMP_DB`.
- `pe.py`: Reads static constants (`f`, `u`, `q`, `s`, `secs`) from `mgsvtpp.exe` on disk by virtual address. Requires `MGSV_GAME_DIR`.
- `strcode.py`: StrCode64 helper imported by `captures/formats.py` and `captures/names.py`.
- `ctor_defaults.py`: Resolves obfuscated constructor constants in `GenerativeCloudsManagerImpl` (`0x14644b5d0`) from `mgsvtpp.exe` on disk.

### `shaders/`

- `embedded_source.py`: Extracts preprocessed HLSL source from the DXBC `SDBG` debug chunk of dumped retail shaders (`all-lights` or explicit `0xHASH.stage`).
- `find_defines.py`: Searches preprocessor defines so embedded `SDBG` source compiles under `D3DCompiler_43` to the retail instruction stream.
- `fxc43.py`: Compiles HLSL with `D3DCompiler_43.dll` (compiler 9.29.952.3111) and diffs instructions against a retail dump.
- `preprocess.py`: Preprocesses embedded shader sources with `defines.json` and emits reference `fxc` instruction listings (`ref/<hash>.asm`).
- `port_check.py`: Compiles cleaned port wrappers with `fxc` and compares instructions against reference listings.
- `check_all.py`: Compiles all `fxc` shaders under `src/games/mgsv/` and compares against a `baseline/` directory (ignoring declaration and commutative operand order).
- `check_signatures.py`: Compares input and output signatures of compiled `.cso` ports against retail dumps of the same hash.
- `compare_cso.py`: Compares two folders of compiled shaders chunk by chunk (DXBC/DXIL).
- `dag_compare.py`: Hash-conses `ps_5_0` instruction listings to prove two shaders compute identical outputs.
- `fit_inputs.py`: Tightens material port input declarations to match compiled retail `.cso` signatures.
- `slots.py`: Lists texture slots actually sampled by each material shader beyond the shared slots.
- `check_ports.py`: Flags ports that sample a non-zero mip level through a sampler slot carrying the upscaling mip bias.

### `captures/`

- `extract.py`: Runs read-only extractions from a single RenderDoc capture driven by a task list.
- `export.py`: Exports decompiles of functions calling `RenderTargetManager::CreateResource`.
- `formats.py`: Writes the engine render-target format-code map and resident target names (`formats.json`).
- `names.py`: Verifies engine `StringId` target names via StrCode64 (`target-names.json`).
- `join.py`: Joins probe draw-inventory captures into `formats-by-shader.json`.
- `srgb_check.py`: Flags lost hardware sRGB views on FP16 clones, recursively following local `#include` files under `src/games/mgsv/` for `FIX_UNORM_SRGB`.
- `target_uses.py`: Lists every engine render target bound through a view in one capture.

### `weather/`

- `qar_extract.ps1`: Read-only PowerShell listing, search, and extraction for game QAR archives and `.fpk`/`.fpkd` packs via `GzsTool.Core` (`GZSTOOL_DIR`).
- `fox2_dump.py`: Dumps entities from a `.fox2` file using external fox2.py (`PT_PC_TOOLS`) and string names from `MGSV_DECOMP_DB`.
- `twpf.py`: Parses `.twpf` climate parameter files (`tpp::weather::ParametersFile`).
- `twpf_table.py`: Prints parameter values at chosen times of day for `afgh`, `mafr`, or `mtbs`.
- `values.py`: Prints a compact per-weather summary of every parameter in the three shipped `.twpf` files (`MGSV_GAMEDATA_DIR`).
- `game_sky.py`: Evaluates the unmodified game's drawn sky offline from `resident_common_sky.pcsp`.

### `atmosphere/`

- `atsh.py`: Decodes `resident_common_sky.atsh` (19 time keys, clear and cloudy sets, 9 SH coefficients plus directional light color) from `MGSV_GAMEDATA_DIR`.
- `deck_model.py`: Offline NumPy port of the sky-view march and overcast cloud deck for level prediction.
- `engine_medium.py`: Evaluates the engine's authored clear and cloudy media offline against `atsh.py` and `deck_model.py`.
- `fog_constants.py`: Prints `VolFog_TppVolFog` (`0x99BEE81F`) material constants per capture with shader field names.
- `fog_readers.py`: Lists all readers of the fog atlas and sky/cloud/atmosphere draws in exported RenderDoc captures (`MGSV_RDC_DIR`).
- `fog_reference.py`: Path-traced offline reference for sun shadows inside volumetric fog.

### `effects/`

- `graph.py`: Parses retail `.vfx` files as node graphs using external vfx.py (`PT_PC_TOOLS`).
- `fire_uses.py`: Scans `.vfx` files for every material node drawing fire, explosion, or smoke textures.
- `ember_uses.py`: Scans `.vfx` files for self-lit warm-tinted ember, spark, and hot-fragment materials.
- `classify.py`: Classifies `fire_uses.json` entries against the lists in `src/games/mgsv/engine/particle_materials.hpp`.

### `water/`

- `sea_sim.py`: Offline flat-sea evaluation helpers loading captured `.npy` dumps from `MGSV_WATER_DATA`.
- `sea_reference.py`: Ray-traced Gaussian sea reference comparing `ocean.hlsli` against multi-bounce sky and sun reflections.
- `glow_reference.py`: Single-scattered sunlight subsurface glow reference traced through a captured wave patch (`MGSV_WATER_DATA`).
- `caustic_ref.py`: Compares caustic estimators against a photon reference using a ripple normal map.
- `water_color.py`: Computes deep open-ocean (Case 1) linear sRGB water color by chlorophyll concentration.

### `scene/`

- `bones.py`: Inspects skinned bone ring records and draw alignment.
- `trees.py`: Read-only census comparing brush tree placements against live scene models (`MGSV_ENGINE_LOG`).
- `leavers.py`: Tracks models entering and leaving scene lists across snapshots.
