# Direct lighting

**Shadows** on Enhanced changes how the sun, the moon and the lamps are shadowed, inside the game's light draws and before any indirect light:

- soft filtering of the game's shadow maps (PCSS), tight at contact and wider with distance;
- contact shadows traced through the scene's depth, for detail the maps are too coarse for (Bend's method);
- shadows from the terrain, past the shadow maps' reach;
- a sun and moon that light from where they stand, without steps.

Shadow Distance, which works with either mode, is in the [draw distance guide](../../draw_distance/README.md). Measurements of the game's lighting are in the [native lighting notes](NATIVE_LIGHTING.md).

## Constraints

- **Direct light only.** Shadows change direct diffuse and specular light. The ambient sky draw (`SSLighting2_SH_SkyLight_Encode_ps`, `0x4FBDBB39`), the environment's reflection, material masks, distance fades and output alpha keep their roles, and ambient light is not darkened again.
- **The two shadows of one caster count once.** A light with a shadow map takes the darker of its map and its contact shadow. Casters the contact trace cannot reach (terrain, the world mask, clouds) multiply.
- **Missing inputs fall back.** Without contact inputs the map's shadow stays; with an unsupported binding the game's shader does. If the engine's hooks cannot be verified, Enhanced keeps the game's light shaders.
- **A light's record comes from its draw**, not from the light list: spot groups draw several times for different materials.

## Settings

| Control | Key | Default | Effect |
|---|---|---:|---|
| Shadows | `DirectLightingShadowsMode` | Enhanced | The game's shadows, or all of the above |
| Sun / Moon Movement | `DirectLightingSunMoonMovement` | Continuous | Continuous, or in the game's steps; only with Enhanced |
| Shadow Softness | `DirectLightingShadowSoftness` | 100% | Scales the sizes of the light sources. 0% keeps the game's map filter and sharp contacts |
| Contact Shadow Length | `DirectLightingContactShadowLength` | 0.20 | How far each contact trace reaches toward the light, 0.05 to 2 game units |
| Contact Shadow Spotlight Limit | `DirectLightingContactShadowSpotlightLimit` | 64 | How many spotlights get contact shadows per lighting pass; 0 removes the count. It also sizes the mask atlas (13 screens at 0) |

All but the first two are in Direct Lighting (Advanced). The length is a world distance, so it holds as the camera moves; it is limited to 16 to 704 render pixels, and costs more close to the camera.

## Files

| Location | Contents |
|---|---|
| [lighting/native/](../native/) | Ports of the light shaders: [local_light.hlsli](../native/local_light.hlsli) for the 16 spot and 8 point variants, [sun_light.hlsli](../native/sun_light.hlsli) for the sun and moon |
| [pcss.hlsli](pcss.hlsli) | The shadow-map filter |
| [contact/](contact/) | Compute shaders of the contact shadows: setup, depth ranges, classify, clear, trace |
| [screen_space_shadows.hlsli](screen_space_shadows.hlsli), [screen_space_shadows.hpp](screen_space_shadows.hpp) | Applying the contact mask, and the passes' resources and recording |
| [batch.hpp](batch.hpp), [local_lights.hpp](../../engine/local_lights.hpp) | One shared run for all local lights, and the engine hooks that feed it |
| [terrain_shadows.hpp](terrain_shadows.hpp), [terrain_sweep.cs_5_0.hlsl](terrain_sweep.cs_5_0.hlsl), [terrain_shadows.hlsli](terrain_shadows.hlsli) | The terrain's shadow |
| [sun_steps.hpp](../../engine/sun_steps.hpp) | The sun's and moon's direction |
| [cascade_shadow.hlsli](cascade_shadow.hlsli) | The game's sun shadow on water, glass and liquids, step for step |

The [shader registry](../../shaders.hpp) covers every direct-light variant in the shader dump: projected masks, diffuse-only light, both falloff families, and lights with and without maps. Lights without a map get contact shadows alone.

A local light's shader exits early where the light adds nothing: on surfaces facing away (whole 2x2 quads only, because the compiler moves derivatives past the exit) and where the contact shadow is complete. The sun shaders cannot, since four of them also add the sky's reflection.

## Sun movement

**Height.** At a low sun the engine holds the light at 29 degrees of elevation (`dirLightSunLimitAngle`, `dirLightMoonLimitAngle`) while the disc and the sky follow the true sun. Enhanced lowers that hold to 2 degrees during each update, by changing the controller's two hold angles and the four held heights it computed from them. Shadows then grow long and fall away from the disc. Below 2 degrees, where the engine keeps the sun lit until about 8 degrees under the horizon, the light stays 2 degrees up, so it never comes from under the ground. Level ground takes little light from so low a sun: dawn and dusk are darker on the ground and brighter on walls facing the sun than in the game.

**Steps.** Some weathers turn the light only once the clock has moved far enough: at Mother Base about 0.06 degrees every 1.35 seconds, so shadows visibly hop. Continuous clears the controller's steps bit for each update (`DirectionalLightController::UpdateLightDirection`), and the light follows the clock in updates about 50 ms apart. The engine would then stop snapping the cascades to whole texels, so the hook asks for snapping on every update.

The engine updates the direction only when the clock moves, so a change of the setting shows at the next change of a stopped clock.

## Shadow-map filtering

[PCSS](pcss.hlsli) searches the shadow map for blockers, takes their distance from the surface, and filters over an edge of that width. The light sources are 0.27 degrees for the sun and moon and 0.05 game units for lamps. These are chosen values; the game's own light sizes are [zero or a highlight setting](NATIVE_LIGHTING.md#light-sizes).

- **Sun and moon** follow the game's four cascades, take a coarser one when the search would leave the tile, and stay inside it. Where two cascades meet, the game picks one per pixel by a fixed pattern; Enhanced picks by noise that changes each frame, which reconstruction blends.
- **Spotlights** rebuild the blocker's distance from the full perspective matrix. **Point lights** keep the game's dual paraboloid, and each sample picks its hemisphere.
- **Self-shadowing.** Each texel is compared with the receiver's plane at that texel. The sun filter rejects a slope correction that could erase a blocker it found.
- **Samples.** Eight blocker gathers for the sun and four for lamps, each plus one at the pixel, then four filter samples, on golden-angle disks turned by the shared FAST noise. A search that finds only blockers skips the filter. Radii end at 0.25 game units.
- **When the game's four taps stay:** no blocker found, a radius under one texel, a rejected slope or an unusable projection. Those taps sit about 0.73 texel out, so below one texel they are the softer filter, and an edge never gets sharper as its radius grows.
- **The square.** The game squares its map visibility, which would put the middle of a soft edge at a quarter of the light. PCSS returns the square root, so an edge gets the share of the source it sees.
- **The floors.** The game lets part of the sun's highlight and of the sky's reflection through shadows. Enhanced drops both: the shadow blocks the highlight in full, since a caster blocks it as it blocks diffuse light, and leaves the sky's reflection to the [reflections](../reflections/README.md).

There is no shadow history or denoiser; reconstruction averages the noise, which advances with Present, also with reconstruction off.

Under a closed sky the sun's light can be too dim for any of this to show. Below 0.001 after exposure the soft filter and the contact trace are skipped, and return by 0.004 (`SunShadowDetail`).

## Contact shadows

[Bend's method](https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/) marches from each pixel toward the light through the scene's depth, sharing depth reads between neighboring pixels. Compute passes write a mask, and each light draw reads its part.

### The trace

Each group of 64 threads keeps 320 depths along its ray: the first 128 are every pixel, the next 64 every second and the rest every fourth, which reaches 704 pixels. A kept depth that stands for several pixels feeds as many of the four interleaved minima, so casters darken alike at every distance.

- Contrast is 4, the contact ramp's thickness 0.5% of the relative depth, and the bilinear depth threshold 2%. There are four hard samples, four soft minima and eight fade samples.
- Sample counts are tuned in output pixels: below about 71% render scale two hard samples, two minima and four fade samples, and below 35% one and one. The bias scales with render scale. Without this, thin casters lost most of their shadow when upscaling.
- **Thickness.** Depth shows only a caster's front. It is taken to be as thick as it is wide along the ray, up to 0.3 game units and at least the ramp's thickness.
- **A lamp's fixture.** A trace toward a local light stops 0.25 units short of it, since its center sits inside the lamp. The engine's shadow maps leave the fixture out too.

### Many lights at once

All local lights of a lighting pass share one run ([batch.hpp](batch.hpp)):

1. The hook runs when the engine's local-light plugin begins, before it branches its jobs, and reserves the dispatches there. The engine executes that point before every light's draw but after all of them are recorded.
2. Each light draw adds the constants its worker just uploaded, its type, shadow projection and clipping box. The batch uploads them when its dispatches execute.
3. Setup ranks the lights by the light they put on the surfaces in view: falloff and cone at an 8x8 grid over the light's bounds, times color and area. It admits them in that order until the spotlight limit or the atlas is full. A light that does not fit keeps its map's shadow.
4. [Classify](contact/bend_classify.cs_5_0.hlsl) tests the tiles against each light's range and cone, using the depth ranges of 8x8 blocks, and lists the ones worth tracing. The mask is cleared first, because the trace skips rays that miss the light.

The sun records a batch of one beside its first draw, as does any light the shared batch cannot take. The atlas stays under 256 MiB. A replayed list computes its masks again from that execution's depth.

### Soft edges

The first solid caster gives an edge width, with the light sizes PCSS uses. The mask holds visibility and that radius, and the light shader filters it: a 3x3 depth-aware Gaussian up to two render pixels, and beyond that, up to 12, eight noisy taps over a disk, on shadowed pixels only, so the edge lies inside the shadow. The two change over gradually.

## Terrain shadows

The game's shadows end with the cascades, and past them the far side of a hill is lit. Enhanced lets the terrain shade those surfaces: the shadowed sun shaders (`0xFB8F891F`, `0x5AFD2E17`) fade to the terrain's visibility, and the ones for far surfaces (`0x712F7222`, `0xB067B01D`) scale their light by it. Because even Cascade 0 can miss a hill far toward a low sun, the terrain also joins the cascades whenever the casting terrain is more than 20 to 45 units away (`TerrainShadowShare`), as well as from 90 to 110 units from the camera, where a point takes the darker of the two. `SSLighting2_Sun_LargestCascade` keeps the game's world shadow mask instead.

- **The sweep.** At the first sun draw of a pass, two dispatches ([terrain_sweep.cs_5_0.hlsl](terrain_sweep.cs_5_0.hlsl)) walk lines along the light's horizontal direction. A texel holds the height of the shadow's top and the distance to the ground that casts it. The first level covers the map at 512 texels a side, the second 2048 units around the camera at 2 units.
- **The lookup** reads the near level, hands over to the far one across its last 32 texels, and is lit past both. The edge's width follows the light's disk (0.54 degrees, scaled by Shadow Softness) and the caster's distance, at least one texel's climb.
- **Which map.** Heights are kept from the game's terrain draws ([terrain.hpp](../../rendering/terrain.hpp)). Those draws also write the view build's number, which the sweep compares with its own, so a place without terrain (Mother Base, interiors) gets no shadow from the last map.

## Decisions

- **The light's hold is lowered, not removed**, because the engine keeps the sun lit below the horizon.
- **Four filter samples.** Up to 12 smooth the edge before reconstruction, but after DLSS nobody could tell them apart, at rest or in fast turns.
- **Caster width as thickness.** Bend's 0.5% of the distance is about 0.01 units in a close-up, where a chest stopped shadowing an arm just behind it. A fixed 0.1 units made each lock of hair cast a slab on the face. Width keeps the arm's shadow and removes the slabs.
- **704 pixels of reach instead of 256.** In a 4K close-up 256 pixels are about 10 cm, and the same shadow ended along a curve.
- **Rank by effect, not draw order**, so a lamp on a face comes before lamps far away.
- **The size of the light sources is ours.** The game stores zero for every local light seen, and its 2.5 degrees for the sun is a highlight size; as a radius it would give edges nine times as wide.
- **No receiver plane from the nearer neighbor.** The plane test fails mostly across whole steep surfaces such as tree trunks, where that would not help.
- **Off by choice in Bend's method:** edge discard, precision offset, ray-aligned sampling and the depth-bound exit.
- **No virtual shadow maps.** They need page allocation, caster rendering and invalidation, not another sampling shader.
- **Lamp shadow strength (`m_lightParams[8].z`) and sun shadow offset (`m_lightParams[6].w`) stay as the game sets them.** Across Mother Base and Afghanistan, the sun offset was zero everywhere. A local light's shadow strength fades toward zero with camera distance as far lamps drop their shadow maps, not as an art fill; forcing it to 1 changed almost no pixels (under 0.25% above 2%) while risking shadow pop-in when a map drops out.
- **Shadow map and contact shadow combine as the darker of the two (`min`), not a product.** Tested across night lamps, the Mother Base bridge and sunlit hills, taking the minimum matched the product within PCSS noise (mean ratio 1.0000 to 1.0037) while counting a single caster's soft edge once instead of darkening it twice.

## Limits

- Contact shadows see only what is on screen. Casters thinner than a render pixel appear in some jittered frames only, and stay lighter than at native resolution. A shadow narrower than its soft edge is lost. A wide, thin sheet hanging clear of a surface counts as thick.
- In the ranking, a light whose lit patch falls between the grid's points scores nothing, one large light can take the atlas space of several small ones, and a light at the edge of the limit can gain or lose its contact shadows as the picture changes.
- Only the terrain casts past the cascades, not buildings, rocks or trees. Far away its edges are as coarse as the map level (22.6 units on the 8 km maps).
- The sources' sizes in meters are not known, since the game's unit has not been measured against one.

## Diagnostics and verification

Debug Light selects Sun / Moon, Spot or Point for the first two views. Magenta marks unavailable inputs.

- **Shadow Map Debug View.** Blocker Distance (`distance / (1 + distance)`), Filter Radius, Map Visibility (before the game's square), Cascade / Hemisphere, and Native Fallback, which shows how PCSS ended: green filtered, dark green umbra; where the game's taps stay, black no blocker and lit, orange no blocker though the taps found shadow, blue a radius under one texel, red a rejected plane, yellow no usable sample.
- **Contact Shadow Debug View.** Visibility, Depth Edges, Ray Layout, Traced Pixels, Toward Light (arrows point to the light) and Without Contact Shadows, which keeps the work running for comparisons.
- **Terrain Shadow Debug View.** White lit, black shaded, magenta without valid levels, as at Mother Base and indoors. The view is far brighter than the sun, so the exposure darkens the rest.

After a change, follow the [build notes](../../README.md#build-and-deploy) and turn diagnostics off for comparisons:

1. Compare Vanilla and Enhanced at a fixed camera, then in motion: contact edges, broad shadows, foliage, fences, slopes, cascade seams, spotlight rims and point-light seams.
2. Compare softness at 0%, 50% and 100%, at several reconstruction resolutions and the game's shadow qualities.
3. At Mother Base at night, compare spotlight limits 13 and 0: lights left out keep their map shadows. Check moonlight and daylight separately.
4. In Afghanistan or Africa with a low light, find a hill's shadow with the terrain view, then compare modes there in clear weather and rain, by day and night.

## References and licenses

PCSS follows NVIDIA's [2008 integration guide](https://developer.download.nvidia.com/assets/gamedev/docs/PCSS_Integration.pdf). [BEND_LICENSE.md](BEND_LICENSE.md) holds Sony's full notice, which the addon also shows. The [FAST noise](../../assets/noise/README.md) keeps its notice.
