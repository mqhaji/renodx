# Diffuse indirect lighting

Global Illumination on Enhanced replaces the game's ambient occlusion and adds light bounced from the surfaces on screen. A screen-space search (GT-VBGI) finds, for each pixel, which directions geometry blocks and what light comes from it. The blocked directions close the game's ambient light, and the found light is added. The same switch controls the [reflections](../reflections/README.md), which are traced separately but denoised in the same submission.

## Constraints

- **One mode for diffuse light and reflections.** Neither half gets its own. Every pass asks the one check in `../indirect_lighting_mode.hpp`, which admits only the presented main view; other views keep the game's lighting.
- **Before the first skin scatter.** The chain runs there, and both scatter passes run once each. It updates the game's diffuse light and the scatter's copy, and keeps their different alpha meanings.
- **AO only on ambient light.** Direct light, which our shadows already changed, is left alone, and bounce light is added once, without another AO factor.
- **Missing inputs never stop the game's work.** Without the ambient inputs AO is skipped; without the trace's inputs the whole effect is.
- **State is restored around the whole chain**, including empty and displaced graphics bindings.
- **Fallback inputs and outputs are separate images**, because unused slots still cause read/write conflicts.
- **Scatter inputs belong to their callback.** Keeping a view keeps the object, not its pixels.

## Settings

| Control | Key | Default |
|---|---|---|
| Global Illumination | `IndirectLightingMode`: Vanilla, Enhanced | Enhanced |
| Diffuse Resolution | `IndirectLightingDiffuseResolution`: Full, 1/4, 1/16, 1/64 of the pixels | 1/4 |
| Ambient Occlusion Strength, Bounce Light Strength | `IndirectLightingAmbientOcclusionStrength`, `IndirectLightingDiffuseBounceStrength` | 100% |
| Reflection Strength, Specular Occlusion Strength | [Reflections](../reflections/README.md#settings-and-debug-views) | 100% |
| Diffuse Search Directions | `IndirectLightingDiffuseSearchDirections`, 1 to 8 | 2 |
| Diffuse Samples per Side | `IndirectLightingDiffuseSamplesPerSide`, 1 to 64 | 48 |
| Multiple Bounces | `IndirectLightingDiffuseMultipleBounces` | On |

Everything but the first two is under Indirect Lighting (Advanced). A strength of zero changes the image, not the work done. The resolution does not affect reflections, which trace at render resolution.

Enhanced needs all of these, and a red note names the missing one:

- the RenoDX tone mapper, because the game's runs its curve inside deferred composition, before linear light can be exchanged;
- NRD.dll 4.18 in the game folder ([how to get it](../reflections/README.md#the-nrd-library));
- D3D12 Shader Model 6.8, which the mod's D3D12 shaders target;
- temporal reconstruction, whose camera records the histories use.

**Debug views:** the bounce light, the shares of the hemisphere that geometry blocks (Occluded Share) and that sent light (Gathered Share), result validity, the bounce source, the applied AO, the game's ambient and direct light rebuilt from its buffers, Final Diffuse, Ambient Input Validity, and Ambient Visibility, the share of the ambient light each color keeps. The share, validity, source and AO views show this frame's trace before averaging. The rest show [reflections](../reflections/README.md#settings-and-debug-views).

## Files

| File | Responsibility |
|---|---|
| [runtime.hpp](runtime.hpp) | Input checks and scheduling. Start at `ScheduleChain`, then `RunChain` in chain.hpp |
| [chain.hpp](chain.hpp) | One frame's chain: hand-off, trace, D3D12 submission, application, state |
| [passes.hpp](passes.hpp) | The D3D11 passes, their layout and images |
| [ambient_diffuse.hpp](ambient_diffuse.hpp) | Copies of the game's ambient inputs, and the light probes' direction target |
| [source_preparation.hpp](source_preparation.hpp), [CopyBuffer_0xD71E843E.ps_5_0.hlsl](CopyBuffer_0xD71E843E.ps_5_0.hlsl) | The light each surface sends out, written beside the game's diffuse copy |
| [trace/gtvbgi_source.cs_5_0.hlsl](trace/gtvbgi_source.cs_5_0.hlsl) | Adds the previous frame's bounce light to the source, and hands depth, geometry constants, and reflection inputs to D3D12 (shareable engine normals and object motion are imported directly) |
| [trace/gtvbgi.cs_5_0.hlsl](trace/gtvbgi.cs_5_0.hlsl) | The search |
| [trace/gtvbgi_temporal.cs_6_8.hlsl](trace/gtvbgi_temporal.cs_6_8.hlsl) | The average over frames, fused with NRD's diffuse input packing |
| [trace/gtvbgi_nrd_output.cs_6_8.hlsl](trace/gtvbgi_nrd_output.cs_6_8.hlsl) | NRD's result packed as the trace's |
| [compose/gtvbgi_add.cs_5_0.hlsl](compose/gtvbgi_add.cs_5_0.hlsl) | Applies AO and bounce light, exports per-pixel bent normal and AO (`bent_ao`), and measures macro sky openness over each surface for reflections |
| [reprojection.hlsli](reprojection.hlsli), [signal_exposure.hlsli](signal_exposure.hlsli), [indirect_diffuse.hlsli](indirect_diffuse.hlsli) | Where a surface was in the previous frame, the exposure then and now, and the packing of the result |

Shader callbacks are registered in [shaders.hpp](../../shaders.hpp), [materials/capture.hpp](../../materials/capture.hpp) records the materials that bake a cube map into albedo, and [producer_records.hpp](../../rendering/producer_records.hpp) publishes camera, motion, source and material tables in submission order.

### The game's inputs

| Game draw | What is used |
|---|---|
| SH_SphereMap (0x0E691525), tile 0 | The sky's light: PsWork (b7) rows 0 to 11, one 4x4 quadratic form per color of its unexposed irradiance over pi; cPSScene (b2) rows 8 to 10, view to world space, and row 23, the exposure |
| Light probe volumes (0x4C4D58DA, 0x265CB788, 0x0C682C5B, 0x2C2DD73B) | Ported. Target 0 is the game's sum of its probes. Added target 1 holds the linear part of their luminance over the normal, blended the same way |
| Sky ambient, SSLighting2_SH_SkyLight_Encode (0x4FBDBB39) | Tells ambient light from direct; pixel t4 is the probe sum, whose alpha is the sky's weight against the probes |
| BilateralUpscale2x2 (0x844CE327) | Half-resolution ambient (t0), depth (t2), phase weights (t3), the sampler and b5 |
| CopyBuffer (0xD71E843E) | Original diffuse (t0) and material (t1). Target 0 stays the skin copy; added target 1 stores the source |
| First skin scatter (0x6DAF0C4A) | Copied diffuse, depth, normals and the geometry constants. The chain runs just before it |

The probe sum is read in place, since no capture shows a write to it between the ambient draw and the scatter; the game's clears invalidate it in GPU order. The probes' direction target is stored on it and cleared by the first probe volume a command list draws, because one job draws all volumes of a view.

## How it works

1. **Source.** Beside the game's diffuse copy, material color without any baked cube, times diffuse light, goes into a float target, linear and pre-exposed. Alpha is 0 where a cube material was changed after its draw and the game's albedo had to stand in. The receiver's albedo comes later, in deferred composition.
2. **Multiple Bounces.** The application records how much it changed each pixel's diffuse light. The next frame's source pass finds that change through the camera's or object's motion, rescales it to the new exposure and adds it, so each frame adds a bounce and occluded corners send back less. Where depth does not match, or without a record, a surface bounces once.
3. **Search**, [below](#the-search).
4. **Average and NRD inputs.** Each pixel averages the result with its receiver's history over up to 32 frames, held within the range of the 3x3 pixels around it and restarted where depth does not match. When NRD is active, the same dispatch packs NRD's motion, normal/roughness, view depth, signal, and spherical harmonics, skips redundant temporal accumulation of the direction fit, and leaves the `direction` ping-pong history at `1x1` (it allocates at lighting resolution only when falling back to the temporal average).
5. **Denoise.** NVIDIA's REBLUR filters the trace result across neighbors and frames, with its default settings and its final stabilization pass on. It gets the light without exposure, as NRD's guide asks, so the result does not lag while the view adapts; ambient visibility as its hit distance; and the light's change with facing as its spherical harmonics. Where REBLUR has no result, the average from step 4 is used.
6. **Apply**, [below](#applying-it).

The chain runs on every replay of the game's cached lists, because a replay draws the diffuse light again. A replay of the same scene reuses the average and the denoiser's last output without adding to them. A submission that cannot run leaves the last result for one frame; after a second in a row the chain pauses until one runs again.

### The search

Each pixel searches along a few random screen directions, both ways, at step distances that grow with the square of the step out to a full render width. A 32-bit mask holds which angles are blocked. Newly blocked angles gather the light of the surface that blocks them.

- **Thickness.** A depth buffer shows only front faces, so how deep each occluder goes is guessed (after bjornornorn's [thickness heuristic](https://www.shadertoy.com/view/3clGWB)): as deep as it is long along the search, up to 4 game units. An occluder starts at the receiver, and a new one starts where the search crosses background or steps mostly toward or away from the camera, unless stored depth keeps its slope, as on ground seen at a shallow angle. Its length includes half the gap before its first sample. Large objects then block like solids, while stems and fences stay thin. Thickness is scaled by a random 2^(-1..1) that the averages even out.
- **One occluder blocks the angles between its samples**, so a surface joined to the receiver blocks down to the horizon. Only a sample's own slab sends its light: the hidden part of an occluder is not the surface the sample saw.
- **Back faces send no light.** Facing comes from the depth around the sample, not from the G-buffer normal, which follows normal maps. Foliage is exempt.
- **Black, rejected or non-finite light still blocks.**
- **Foliage** (material 43: grass, bushes, tree leaves) passes half of the ambient light, and a quarter where two or more separate leafy occluders cover an angle. It sends its light for the share it blocks.
- **Positions** are rebuilt at the center of the pixel whose depth was read, and the receiver moves off its surface by only four parts in 2^23 of its view depth, which covers float rounding.

Two more results are stored for the application, because a lighting pixel covers several screen pixels:

- **How the light changes with facing**: the first moment of the gathered light, half of which is the slope of a linear fit over normals, exact at the receiver's. The cosine it divides by has a floor of 0.25.
- **Which way the blocked share faces**: the first moment of the blocked part of the hemisphere, less what even blocking would give.

### Applying it

**Bounce light** is interpolated from the four nearest lighting pixels by depth, and its brightness is resolved for each pixel's normal with the stored slope, between 0 and 4 times its value.

**Ambient light from the sky** keeps, for each color, the share that comes from the open directions. This uses the sky's quadratic form with the open share and the open directions' first moment; a pixel with nothing blocked keeps all of it.

**Ambient light from the game's light probes** gets the same with less detail: AO's share of the luminance's constant part, and the open directions' share of its linear part, as one factor for all colors. The linear part is shortened until no direction would be negative. The probe sum's sky weight blends between the two; it is 1 everywhere at Mother Base, which has no probes, and near 0 in shelters.

**With Sky on Enhanced** the ambient light is rebuilt from our sky:

- The sky's part takes the light of the [sky environment map](../../atmosphere/sky/sky_environment.cs_5_0.hlsl) in the same quadratic form. Below the horizon that map holds level ground of the scene's average color, measured from the upward-facing pixels and lit by the sky and the sun or moon.
- The probes' part is scaled by how much the sky's light changed. A room's light comes in through its openings, so the change is taken toward where the probes' light comes from as far as that light is directional, within a quarter and four times the change overhead.
- The game's occlusion stays.

Vanilla composition is untouched. In an Enhanced view the six supported compositions skip the game's AO; its producers still run, because the environment light that unresolved reflection rays fall back to is scaled by them.

## Decisions

Measured against a converged reference, a search with a step at every pixel out to 1.5 render widths, in seven captured scenes unless noted:

- **Two directions, 48 square-spaced steps, a full render width.** Misses 2 points of the blocked share and 5% of the bounce light, where three directions with 32 cube-spaced steps over half a width missed 6 points and 14%, and up to a third under the Mother Base bridge. More steps or reach gained little. Constant-factor spacing spent half its steps within 64 pixels, and fourth-power spacing was less accurate. Directions change only the noise.
- **Joined surfaces and the back-face test are built in**, not settings, because both are closer to the reference. Without joining, a container wall at Mother Base found an eighth of its hemisphere blocked, where a ray-marched reference found close to half.
- **The 4-unit cap and own-slab light.** Without them, a chain of surfaces ending on a sunlit face could light a whole shaded pixel with that face's color, and red specks flashed on a Mother Base pillar.
- **Half-open foliage.** Opaque foliage turned bushes into dark blobs, and thinner slabs hardly helped, because the leaves around a leaf cover most of its hemisphere at any depth.
- **The G-buffer normal is not used for the back-face test.** It removed over half of a bridge wall's bounce light.
- **The slope and direction moments pay for half resolution.** Against one trace per pixel, the slope cut the bounce light's error under the bridge from 8.5% to 6.1% and at the containers from 3.0% to 2.3%. The direction cut the error of the sky's occlusion by about 40%.
- **NRD spherical harmonics mode (`REBLUR_DIFFUSE_SH`).** Filtering the luminance slope inside NRD instead of scaling our temporal direction by NRD's luminance ratio lowered both frame-to-frame noise and error against a converged full-resolution reference: bridge day noise 6.33% to 5.18% (error 6.34% to 5.35%, worst tenth 15.0% to 10.8%), bridge night noise 4.90% to 4.49% (error 8.07% to 6.88%, worst tenth 16.3% to 12.8%), and cloudy interior noise 8.56% to 7.46% (error 9.32% to 8.87%, worst tenth 21.5% to 15.2%), while also reducing noise in the full-resolution reference itself.
- **Rejected refinements:** a hallucinated quadratic term (ZH3) helped at the containers and hurt under the bridge; a cosine floor of 0.1 flickered more and was further off; treating the open directions as a cone was worse.
- **NRD is the only spatial filter.** A tent of up to three lighting pixels before it looked the same after DLSS and was removed.
- **32 frames** left less noise than 16, without trails while turning the camera.
- **No depth pyramid for the far steps.** It missed far more occlusion than fewer full-resolution steps would, and weakened the joining of samples.
- **The search runs on D3D11**, where the same shader is faster than on D3D12.
- **AO follows the open directions, not one factor**, so a wall under a bridge keeps the light from the horizon and loses the light from above.

## Limits

- It sees only what is on screen: light from hidden or off-screen surfaces is missing, and thickness is a guess. Characters and open ground gather about half of the reference's bounce light. The [traced methods](../../docs/DESIGN.md#ray-traced-method) are the answer, not more screen-space work.
- Between tightly spaced features, half resolution loses detail that the slope cannot restore.

## Build and gameplay checks

Follow the [build notes](../../README.md#build-and-deploy). Check skin, foliage, wet materials, decals, loading, a moving camera, exposure changes, and native and upscaled reconstruction. AO must darken only ambient light, bounce light must be added once, and both scatter passes must run. Measure Enhanced / Vanilla / Enhanced at a fixed camera, with the probe's recording, profiling and reload off.

## Credits and license

The GT-VBGI core is adapted from [Mirko Salm (TinyTexel)'s reference](https://www.shadertoy.com/view/lfdBWn), using its MIT license option. The occluder thickness heuristic is adapted from [bjornornorn's GT-VBAO thickness heuristic](https://www.shadertoy.com/view/3clGWB), also under its MIT license option. The files in this directory use the MIT license below. Source headers refer here, and the compiled addon includes this notice in its Third-Party Licenses pane.

The visibility-bitmask method is described by Therrien, Levesque, and Gilet in [Screen Space Indirect Lighting with Visibility Bitmask](https://arxiv.org/abs/2301.11376).

MIT License

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
