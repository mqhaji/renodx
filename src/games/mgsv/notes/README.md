# MGSV Engine and Game Notes

Technical reference for how unmodified *Metal Gear Solid V: The Phantom Pain* (retail build 1.0.15.4, image base `0x140000000`, PE timestamp `0x6A4CB898`, image size `0xA01D000`) renders a frame, stores scene data, handles lighting and weather, and compiles shaders. Reusable analysis and verification scripts live in the separate `mgsv_lighting_probe` development add-on under [../../mgsv_lighting_probe/tools/README.md](../../mgsv_lighting_probe/tools/README.md).

## How to read these notes

- **Scope:** Every note describes the unmodified retail game. Feature guides under `src/games/mgsv/` own what RenoDX changes; [docs/render-map.html](../docs/render-map.html) traces captured frames stage by stage; [docs/render-engine.html](../docs/render-engine.html) maps engine render plugins read from the executable.
- **Addresses and names:** Virtual addresses assume image base `0x140000000` (`RVA = VA - 0x140000000`). Function and class names come from a 2015 development build matched onto retail addresses and are treated as leads unless confirmed by instructions or call sites.
- **Provenance tags:** `` `[decompile]` `` marks retail executable decompilation or instruction bytes (cross-checked against `engine/build.hpp` where hooked); `` `[shader]` `` marks DXBC disassembly, reflection, or embedded `SDBG` HLSL source; `` `[capture]` `` marks RenderDoc exports or runtime draw/memory reads of the unmodified game; `` `[game files]` `` marks retail archives, `.twpf`, `.fox2`, `.atsh`, `.pcsp`, `.vfx`, `.ftex`, or vanilla Lua scripts; `` `[inferred]` `` marks deductions not directly observed in code or captures.

## Notes index

| Note | Covers |
|---|---|
| [frame-and-engine.md](frame-and-engine.md) | Frame loop, swap chain and present thread, command-list tree, worker pools, `RenderPlugin` slots, `CheckModuleHook`, pause/loading/fade/cut flags, and cross-run texture identity |
| [render-targets-and-color.md](render-targets-and-color.md) | `RenderTargetParameter` layout, format codes, `_SRGB` aliases, resource manager table, key target hashes, and color-domain transitions across every stage |
| [shaders-and-embedded-source.md](shaders-and-embedded-source.md) | Shader catalog structure, duplicate twin hashes, DXBC `SDBG` embedded HLSL source, family build defines, bytecode/signature equivalence checks, and naming tokens |
| [materials-and-gbuffer.md](materials-and-gbuffer.md) | G-buffer channel packing, `g_lut1`/`g_lut2`/`g_MaterialTexture` math, CPU material table and `b4` packing, 59 cube-baking shaders, special material markers, native SSR, and rain wetness |
| [direct-lights-and-shadows.md](direct-lights-and-shadows.md) | Directional cascade atlas, shadow filtering, front-face culling and texel snapping, foliage alpha tests, sun/moon controller and stepping, local lights, clipping boxes, and LOD/draw-distance globals |
| [light-probes-and-ambient.md](light-probes-and-ambient.md) | Sky SH tables, probe storage and blending across time/weather/lamps, `SH_SphereMap` atlas, probe hull shapes, occlusion-only volumes, and forward `LightSearchService`/`ApproximatedLight` |
| [exposure-and-adaptation.md](exposure-and-adaptation.md) | `cPSScene.m_exposure` packing, `Tonemap_Lum_Lacc` metering and adaptation math, authored `TWPF` exposure tables, separate volumetric fog exposure, and pre-exposed shaders |
| [volumetric-fog.md](volumetric-fog.md) | `512x256` 128-slice fog atlas, `VolFog_TppVolFog` vs `Fog_DrawVolume`, weather-to-material plumbing, three-term scattering, distance warp, Mother Base weather sweep, and painted canopy light shafts |
| [weather-and-clock.md](weather-and-clock.md) | Weather state machine, priority slots, transition topology, time-of-day clock, random scheduler, `.twpf` tags, `.atsh` baked lighting, complete parameter ID reference, and cutscene overrides |
| [sky-and-clouds.md](sky-and-clouds.md) | `SkyDrawer` and `SkyDrawContext`, `.pcsp` in-scatter table, sky dome shader math, horizon lift, painted cloud layers, generative ray-marched clouds, artist cloud parameters, and disabled cloud shadows |
| [water-and-oceans.md](water-and-oceans.md) | Water shader twin hashes, Fourier ocean, inactive 24-hour/base oceans, river/pond/puddle/downwash variants, contact-driven ripples, reflection cubes, marsh, and waterfalls |
| [forward-models-and-glass.md](forward-models-and-glass.md) | `ALPHA_MODEL` and `OVERLAY_MODEL`, mesh and primitive routing flags, `cb3`/`cb5` lighting setters, emissive `fox3dfw_constant_*` shaders, `fox3dfw_glass_*`, reflection cubes, and forward sun/shadow coverage |
| [particles-and-effects.md](particles-and-effects.md) | `fox::fx` and `tpp::ef` shader pools, suffix meanings, material node selection, fire/ember/smoke inventories across 1,202 effects, liquids/splashes/raindrops/glass shards, and screen-space effects |
| [postprocessing-and-ui.md](postprocessing-and-ui.md) | `StartPostFilter`, motion-vector encoding, bloom and lens flares, four depth-of-field paths, motion-blur tiles, LUT blending, late `Tonemap` vs `ColorCorrection`, `Draw2D` routing, UI shader table, `DamageDirection2`, and `GammaControl` |
| [scene-memory-and-models.md](scene-memory-and-models.md) | Scene semaphore and frame-build lock point, resource manager singletons, `.fmdl` buffers and vertex layouts, skinned bone ring, material packing, instanced clones, off-screen tree block hiding, terrain height/holes, and local-light LOD fades |

## Scripts

See [../../mgsv_lighting_probe/tools/README.md](../../mgsv_lighting_probe/tools/README.md) (in the separate `mgsv_lighting_probe` development add-on) for the reusable Python and PowerShell scripts behind these notes and the environment variables they accept.
