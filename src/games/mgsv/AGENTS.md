# AGENTS: MGSV contributions

Scope: `src/games/mgsv/**`. These rules add to the [root guidance](../../../AGENTS.md) and the [game-mod guidance](../AGENTS.md), which cover C++ style, helper design, dependencies and change scope.

| Page | What it holds |
|---|---|
| [Mod page](README.md) | What users see and install, the list of guides, how to build |
| The `README.md` in a feature's folder | Everything about that feature |
| [Architecture](docs/ARCHITECTURE.md) | Which file owns what, folder order, frame order, contracts that features share |
| [Roadmap](ROADMAP.md) | What comes next, and what each stage must show |
| [Design](docs/DESIGN.md) | How the parts that are not built yet are meant to work |

## Approach

- Solve problems with data instead of stacked rules. When a change should cover every case of a kind (every flame, every light, every UI draw), list the cases first, from the game's files, a shader dump or captures, and find the properties that separate them. Then use one rule or one short explicit list, and treat every match the same way.
- When a case is missed, do not add another condition for it. Go back to the full list and correct what separates the cases.
- Name the real exceptions and say why each one is an exception.
- Prove the coverage. Count the matched and unmatched cases, and check them in the game, for example by painting matched draws one color and the rest another.
- Read the prior work before designing or upgrading a graphical feature, and again when a result looks wrong: papers, talks, API and vendor documentation, engine blogs, Shadertoy. Treat its claims as leads to verify in MGSV.

## Documentation

- Read a feature's guide before changing the feature. Its Constraints section binds as this file does, and its Decisions section says what was already tried: do not reopen a decision without new evidence.
- Each feature has one guide, listed on the [mod page](README.md#guides). It says what the feature does, its constraints, how it works, the decisions with their reasons and what was rejected, its settings and limits, and how to check a change. Depth of field and motion blur are in the [reconstruction guide](reconstruction/README.md).
- Write a rule, reason or limit that concerns one feature in that feature's guide, in the same change as the code. This file holds only what applies across features.
- When something is tried and dropped, write down what it was and what ruled it out, in a sentence or two.
- Say each thing in one place and link to it from others. Guides describe the present state: no change history, test logs or frame times.
- Use plain American English in comments, documentation, UI, logs and commit messages. Preserve external names, saved keys, quotations and attribution.
- Keep each Markdown paragraph and list item on one source line.

## Code organization

- Follow the [folder rules](docs/ARCHITECTURE.md#folders): one folder per feature, everything that knows the executable in `engine/`, and includes in one direction only. Do not create catch-all or empty folders, and do not put a feature's controls, resources and passes back into one file.
- Place a port of a game shader by what the shader does. Many scene shaders apply a tone curve early; that does not make them tone mapping passes.
- Write a port after the source embedded in the game's shader (its debug data), with that source's names, not from a decompile, and give shaders built from one source one file with a variant per hash. Prove it: with the mod's edits taken out, the port compiles to the instructions that source does, with the game shader's input and output signatures (tools in [../mgsv_lighting_probe/tools/shaders/](../mgsv_lighting_probe/tools/shaders/), workflow in [notes/shaders-and-embedded-source.md](notes/shaders-and-embedded-source.md)). Rebuild a port that is still decompiled this way before its next change.
- Register every port under each hash its shader has. The game's shader set holds some shaders twice, with the same instructions under two hashes, and runs one of each pair (see [notes/shaders-and-embedded-source.md](notes/shaders-and-embedded-source.md)). The local shader catalog (`build/analysis/mgsv/mgsv-render-map/all-shader-catalog.json`) lists the hashes by source name, and `shaders.hpp` maps the twins. An explicit registration wins over a generated one.
- Feature headers must not depend on `addon.cpp`'s anonymous namespace or its hidden globals. Preserve contributor copyright and research attribution when combining files.
- Keep MGSV work inside the game folder and local development tools. Do not change shared RenoDX code, global build files, `.gitmodules` or submodule registrations. Configure NRD through its public API, and keep bundled third-party files unchanged.
- Keep scene and lighting data reusable across graphics APIs, and native API objects in backend code. Use RenoDX's `utils::gpu_fence` and the [D3D12 bridge](docs/ARCHITECTURE.md#d3d12-bridge) for work on D3D12.
- Target Shader Model 6.8 (`*.cs_6_8.hlsl`) for D3D12 compute passes and take advantage of its features directly; do not maintain pre-SM 6.8 fallbacks for D3D12 passes.
- Keep logs to useful changes, failures and recovery: no per-frame success messages or repeated warnings.

## Settings and defaults

- Each feature has one mode control with Vanilla = 0 and Enhanced = 1, default Enhanced. Ray-traced and path-traced methods are opt-in. Keep the established grading defaults.
- Preset Off selects Vanilla for all features. It and Reset All leave Temporal Anti-Aliasing and Frame Generation as they are. Vanilla tone mapping alone is not Preset Off. Do not add writes that convert presets automatically.
- A feature must not depend on another setting, a file or the GPU without saying so. Where what it needs is missing, turn it off, disable its controls and give the reason in a red note above them, or for a single control in its tooltip.
- Preserve saved keys, UI order, bindings and reset behavior unless the change is about them. A renamed key starts from its default, without migration code.
- Prefix lighting keys with DirectLighting or IndirectLighting and name the contribution, such as shadows, diffuse light or reflections; IndirectLightingMode alone names the combined indirect mode. Keep mode and strength keys independent of the method (raster, ray traced, path traced) and the denoiser. Fx is for controls in Effects; other categories get their own prefix.
- `ShaderInjectData` in `shared.h` is the only settings layout. Effects that need scale, history flags or filter steps work on a copy; never overwrite the user's settings temporarily, and do not add a second settings buffer. Shaders read settings through the defines in `shared.h`; add a define where one is missing.
- Bind a feature's controls to storage passed in to it. The addon files assemble the menu, and `settings.hpp` handles presets and resets. Do not add another global registry.

## Rendering

Color and light:

- Find out a pass's input and output encoding before changing its math: trace who writes the buffer, the views it is read through, and who reads the result. MGSV encodes scene color early, so neither a pass before the tonemap nor a float texture proves linear light. Never apply a guessed `pow(2.2)`, and do not hide an encoding change in a cleanup.
- Add light, average radiance, compute luminance and moments, and attenuate in linear light. Decode encoded color first and encode it back only where the next game pass needs it. Visibility, depth, normals and motion are not color. Watch for decoding twice through sRGB views.
- Enhanced code converts with `renodx::color::srgb`; a port's Vanilla path keeps the game's version.
- The scene stays sRGB-encoded and untonemapped until the game's last pass, which alone tone maps it ([tone mapping](tonemap/README.md)).
- Before changing how a material is read or a BRDF, follow the [material contracts](materials/README.md) from the asset to every consumer. Do not infer a field's meaning from one channel, one shader, a debug label or a screenshot. Check conversion and energy before tuning the look.

Geometry and history:

- Rebuild positions from depth with the camera center or inverse projection that the pass's constants really hold; a declared field does not prove it is used. Load depth at its original pixels, and do not confuse the render rectangle with the texture's size.
- Verify denoiser camera conventions against captured records: projection signs, matrix storage, normal rotation, positive view depth. Test reprojection while the camera moves, not only while it turns; a static test can share the integration's mistake. Correct wrong guides before shortening history or tuning filters to hide them.
- Keep changes to history separate from cleanups, and support them with evidence.

Engine state:

- Raise precision in the engine only (`engine/render_targets.hpp`), for every output mode; do not clone game textures or redirect bindings. Change a target's format in place only when all its writers, readers and copies are known from captures, and change both ends of an engine copy together. Where other passes need the target as 8-bit, give the plugin that needs float a private image.
- Read the reach of the shadow cascades from the game's constants in every shader; Shadow Distance changes it.
- Direct3D applies a sampler's mip bias even to `SampleLevel`. A port that reads a chosen level above 0 must use a sampler slot the game's shader does not use, or the [upscaling bias](reconstruction/README.md#texture-detail) shifts it.
- `on_inject = false` disables settings injection, not the replacement shader. A texture resize must not rebuild lighting pipelines that did not change.

## Local workflow

Investigating:

- Trace the engine's producers, shader inputs, buffer ranges, blend writes and consumers before choosing where to insert work. Use existing captures and dumps first, captures of the unmodified game for its passes, and the probe for ours. Before asking for another capture, say what proof is missing. Verify inferred executable names against code and installed bytes before hooking.
- Keep investigation scripts, notes and measurements under the ignored `build/analysis/` folders, and move only lasting facts into the documentation.

Optimizing:

- Prefer structural changes that remove redundant work. Keep a micro-optimization only when its measured gain justifies the added complexity.
- Measure at a fixed camera, On / Off / On in one process, with frame time and GPU time apart from CPU recording time. The GPU may still run cached lists while recording is quiet.
- Fewer samples, lights or effects are a quality tradeoff, not an optimization. If a smaller budget barely helps, measure setup, bindings, dispatches and empty indirect calls first.

Screenshots and captures:

- Never take screenshots from the final presented swapchain (desktop capture, ReShade F12, or the post-`ui_compose` back buffer), because active ReShade FX shaders (such as HDR Analysis), game UI, and ReShade's ImGui overlay contaminate it.
- Capture visual verification frames from the final game output shader (`GammaControl`, `0x1FF96E86`) before ReShade FX, UI composition, and ReShade's overlay using `src/games/mgsv_lighting_probe/control.ps1 -Action Screenshot -Label <name>`. Check the reported capture `source` (`pre_effects`, or `scene_without_ui` when ReShade FX is off) and inspect the PNG to confirm no ReShade FX or overlay elements leaked in.
- Capture linear HDR scene radiance before bloom, color LUT, and final tone mapping with `-PreTonemap` (reads `t0` into `Tonemap_0xE04D1471` / `Tonemap_1DLUT_0xC0C26E46` and saves `.npy`).
- Use `-Action D3D12Capture` for D3D12 compute intermediates, and reserve `-Layers` strictly for UI separation and Frame Generation debugging (never for scene comparison sheets).
- When adding or changing a visual feature, generate a three-column comparison sheet with `src/games/mgsv_lighting_probe/make_comparison_sheet.py` comparing `Off` (Vanilla everything), `Enhanced before` (Enhanced everything on `HEAD`), and `Enhanced now` (Enhanced everything current), labeling every tile with its scene, weather, and time of day, and present it with the results. Reuse existing `HEAD` captures when available; if capturing `HEAD` would require a separate game reload, use the latest prior Enhanced captures (or a two-column `Off` / `Enhanced` sheet) instead.

Building and testing:

- Build and deploy `Release` by default; use `Debug` only when a task specifically needs Debug features (such as stepping in a debugger, symbols, or assertions), since `Release` includes all probe capabilities and gives accurate performance timings.
- Builds may run while `mgsvtpp.exe` runs; never deploy then. Check the process, not only the window, since MGSV can stay alive after Alt-F4.
- Run builds and `clang-tidy` one after the other: file mappings from the analysis can block writes to generated headers. Before deploying, check that the embedded shader bytes match the current `.cso` files, because a successful compile can leave stale headers.
- For launching the game, loading a save, or switching maps (`30010`, `30020`, `30050`), use the local toolkit `build/analysis/mgsv/tools/mgsv.ps1` (`Start-Game`, `Enter-SaveFromTitle`, `Set-Map`, `Set-Spot`), which sets offline start and wraps `TppMission.Load` / `TppMission.RequestLoad` with `options.showLoadingTips = false; options.waitOnLoadingTipsEnd = false` to skip online notices, title presses, and Space-to-resume tip screens (see `build/analysis/mgsv/tools/README.md`).
- For a test with the probe, deploy the add-on and the current probe together, compare each installed SHA256 with its build, and check the versions in the new log.
- Keep captures, profiling and shader reloads off until they are needed, and verify that the selected shader really ran. Capture copies can stay in cached command lists, so restart before clean measurements.
- Check several inputs and outputs in one visit to the game instead of one run per small edit.
- Tests are local only: never commit `test/mgsv_rendering`, its registration or test artifacts, and verify that the addon builds without them.

Before handing off:

- Run `clang-format` on the changed C++ files and `clang-tidy` on the translation units they affect, headers included. Fix what the change introduced, keep the fixes inside the change, and do not weaken checks or add suppressions. Report tools that were unavailable.
- For a structural change, compare compiled shaders, registrations, settings and shared layouts with the build before it. Report test results apart from what was seen in the game.

## Reviews

A request to review a change means all of the following, without being asked for each part. Fix what the review finds; ask only when a fix would change behavior the user chose or reach outside the change.

- Check every factual statement in the changed comments, documentation, log text and commit message against its source: the code, the installed executable or its decompile, a capture, or the game log. Reword or remove what cannot be shown. A statement about the unmodified game needs evidence that does not come from a run with the mod active.
- List the assumptions the change depends on and test each one. Name the ones that stay untested.
- Walk each changed path through its event sequences: startup before a hook is selected, a settings or resolution change, a mode or quality switch, a failure and its recovery, device or swapchain teardown, and two threads arriving in either order. Compare each with the behavior before the change; a difference the change did not intend is a defect.
- Look for what the change left behind: dead state and branches, checks that can no longer fail, unused includes and engine table fields, stale comments, names that no longer fit, and documentation or local tooling that still describes the old behavior.
- Judge clarity and organization: a comment says what the code cannot, a file holds what its name says, facts about the executable are verified fields of the engine table, and nothing is more complicated than the behavior needs.
- Read the text itself: plain American English, no filler such as an emphatic "own" after a possessive.
- For anything larger than a few lines, also get an independent review that is given the diff and its intent but not the conclusions. Check each of its findings against the code before acting on it.
- Finish with the checks in Local workflow (build, `clang-format`, `clang-tidy`, embedded shader bytes, `git diff --check`), and say what was run in the game and what was not. When the changed behavior can be reached from the title screen, run it there before reporting, including one configuration that differs from the user's.
- Report mistakes first, then what was fixed, what was left and why, and what is still untested. Say how each conclusion is known: read, measured, observed in game, or inferred.
