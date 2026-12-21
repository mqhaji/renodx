# AGENTS: GTA VI mod

Scope: `src/games/gta6`. These rules override `src/games/AGENTS.md` where
they differ.

## Purpose

The mod is a reference for porting its HDR work to other builds of the
game. Keep the reconstruction readable and named after the game's
shaders, not tied to this build's hashes.

## Shader files

- Name shader files `{Name}.{TARGET}.hlsl`, with the game's name for the
  shader from its shader archive. [NAMES.md](NAMES.md) records how each
  was matched.
- `addon.cpp` maps each PC hash to its file in the `custom_shaders` table.
  A file without an entry there is not used.
- Variants of one shader share a header and set its options with defines,
  one small file per variant.

## Behavior

- Preset Off (`Vanilla` with default sliders) must match the game: gate
  tone-map and SDR-effect replacements on `RENODX_TONE_MAP_TYPE`, and guard
  the mode-independent grading, local-exposure, and effect sliders on
  `!= 1.f` so their defaults are no-ops. SDR matches the game's SDR output,
  apart from keeping the frame linear between passes.
- `prism.hlsl` is a copy of Prism with mod changes (the shoulder that
  stretches to the peak and its guard reference). `customtest35.hlsli` is
  a customized version of PsychoV's `test35.hlsl`, copied in as is. Note
  any mod change to either file in the README.

## Docs

- README.md: the frame flow, the tone mappers and their decisions, and
  the verification.
- SETTINGS.md: the values the game sets and the paths it never takes.
- CPU.md: executable addresses for resuming the reverse engineering.
- Update them in the same change as the code they describe.

## Checks

- Build the `gta6` target.
- Format changed C++ files with the repo's `.clang-format`, HLSL files with
  `slangd`, and run `git diff --check`.
- Keep each file's line endings: some files here are LF, most are CRLF.
