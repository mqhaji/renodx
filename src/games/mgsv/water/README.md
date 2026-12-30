# Water

The game draws rivers, ponds, puddles and a helicopter's downwash on water with one shader family, and the sea around Mother Base and the ACC with another. The mod replaces both with ports. With **Water** on Enhanced they take the light that surfaces get, and reflect and refract as water does.

## Constraints

- **On Vanilla the ports equal the game's shaders**, apart from the ocean's fog volume read and tone curve. Everything Enhanced goes behind `CUSTOM_MGSV_ENHANCED_WATER`.
- **The sea blends macro-plane screen reflections strictly over the sky environment map**, never darkening to black on misses or off-screen exits, and uses a camera-invariant world-space XZ deck height map for under-deck sky occlusion.
- **A steady image counts for more than detail.** Nothing is guessed past the screen's edge, since a guess there changes as the camera turns. Judge changes [in motion](#checking-a-change).
- **The far sea's waves match the near ones.** They are copies of the game's wave patch at about its size and strength (`OCEAN_WAVE_COPIES`), so that waves near a deck look about as large as Vanilla's.
- **Caustics stay a cheap approximation**, from four taps of the normal map ([why](#decisions)).
- **The panorama, and the stand-ins for rays that run behind something, belong to the raster method.** Turn them off while a ray-traced method is on.

## Files

| File | Contents |
|---|---|
| `settings.hpp` | The Water controls |
| `state.hpp` | What the water draws share: the inputs the mod adds, the images kept between draws, and each command list's record |
| `river.hpp` | The river ports' hashes, their inputs, the depth pyramid, the river frame and the surface record's image |
| `ocean.hpp` | The ocean ports' hashes, their inputs, the prefiltered HDR reflection pyramid, the world-space deck height map, and the platforms' shadow on the sea |
| `ocean_reflection_mips.cs_5_0.hlsl` | Half-res confidence-weighted prefiltered HDR reflection pyramid for the sea, unfogged and rejecting sky and near-camera railings |
| `ocean_deck_map.cs_5_0.hlsl` | World-space `512x512` XZ overhead deck height map (`2 m/texel`) for camera-invariant under-deck sky occlusion |
| `panorama.hpp`, `panorama.hlsli`, `panorama.cs_5_0.hlsl` | The panorama: its images and update (unfogging stored geometry radiance, 10 reprojection steps), and its layout, lookup and march |
| `panorama_shadow.cs_5_0.hlsl` | The platforms' shadow on the sea past the game's shadow maps |
| `river.hlsli` | The river family's shader, with everything Enhanced |
| `river_native.hlsli` | The game's river math, one function per node |
| `river_mirror.hlsli` | What a river's mirror ray meets, on screen and in the panorama |
| `river_depth_mips.cs_5_0.hlsl` | A level of the depth pyramid the mirror trace reads |
| `river_ripple_loss.cs_5_0.hlsl` | How much of a normal map's ripples each level loses, once per map ([texture_maps.hpp](../rendering/texture_maps.hpp)) |
| `ocean.hlsli` | The Fourier ocean's shader |
| `ocean_24h.hlsli` | The shader of the game's second sea, TwentyFourHourOcean |
| `water_common.hlsli` | What the rivers and the sea share |
| `native/` | A file per port that sets its variant |

Shared with other features: [the surface record](../rendering/surface_record.hpp), which reconstruction reads; [area_cube.hlsli](../lighting/reflections/area_cube.hlsli), how a cube map takes today's sky and light; [sky_light.hlsli](../atmosphere/sky/sky_light.hlsli), the sky's light; and [cascade_shadow.hlsli](../lighting/shadows/cascade_shadow.hlsli), the game's sun shadow.

## Where the game draws water

Water draws in two passes around the engine's second scene copy of the frame. Before that copy come the Fourier ocean (Mother Base, ACC), which writes depth, and the marsh. After it come the rivers, which refract the copy and write no depth. All of them draw before or among the sorted particles, so each water shader has to output its final color itself.

TwentyFourHourOcean and a base ocean have places in these passes too, but a flag set at startup keeps them from drawing in the PC game. TwentyFourHourOcean's two ports equal the game's shaders apart from the fog and tone curve, on Enhanced too.

The marsh keeps the game's shader on purpose: in play it is a few puddles. There is no view from under water, because the player cannot dive.

## Rivers, ponds and puddles

### How the draws work

The ports replace the game's shaders in the presented main view only. On Enhanced the first tracing draw of a command list makes what the others read: the depth pyramid, the panorama's update, the river frame (the engine's latest scroll steps, the rain, and the place of the rain cover map) and, while a temporal method runs, the surface record. A list that the game executes again makes them again. What a cube or normal map needs is made once, at the next Present, and stays with the texture.

The model and two-layer ports force the depth test before the shader (`[earlydepthstencil]`), because on Enhanced they write the surface record through an unordered-access view. They write no depth and discard nothing, so Vanilla's image is the same.

### Reflection

A mirror ray off the ripple normal looks first for what it meets on screen, then in the panorama, and otherwise takes the sky or the game's cube. No noise is added, so no denoiser is needed.

- **The screen.** A hierarchical trace in the shader, through a depth pyramid of the frame, over the scene copy that the rivers refract. Over the last tenth of the screen's height, a hit counts less the nearer it is to the edge.
- **Rays that go out of sight.** A ray that runs behind something nearer, such as the player standing in the water, marches again in sixteen coarse steps. A surface it got behind while out of sight stands in where it first shows, if it is no nearer than the ray was when last in front of a surface. A ray whose far end stays covered takes the nearest pixel that shows the scene behind the cover, counted less the farther away that pixel is.
- **The panorama.** An image of every direction around the camera, in the sky environment map's layout at 1024 texels a side, that keeps what the screen has shown there: how far away it was, and its light over the light on an upward surface at the time. The first water draw of a command list updates it. What has left the screen is carried along as the camera moves, and a move of more than 5 m between two updates starts it again. A ray is marched through its distances and meets a surface where it gets behind it between two directions that hold the same surface. That hit replaces the stand-ins and fills what the screen's fade leaves.
- **Moving things stay out of the panorama**, since they would stay where they were last seen. The mask is the engine's object motion image, which exists only while temporal reconstruction is on. Without it, nothing on screen nearer than 7 m is added, which keeps the player out.
- **Misses** take the sky environment map where the cube shows sky, from a mask made once per cube, and elsewhere the cube relit: scaled by the light on an upward surface now over that light at clear noon, when the cubes were captured. A ray that ends hidden takes the same, since no light at all leaves dark patches around whatever stands in the water. Without Sky on Enhanced, or with a cube that shows no sky, rivers keep the cube with the game's rule, the only case where the sun's shadow scales the reflection.

### Ripples, sun and moon

- **Ripples too small for a pixel.** The normal map's levels average ripples away with distance, which left far water a mirror. The slopes' variance that each level has lost, the rain's share and the normal's turn across the pixel give the width of the reflection. It blurs what the screen, the panorama and the sky show, into a streak toward the viewer at a low angle, and spreads the sun's highlight by the same amount.
- **Fresnel.** Water's real reflectance at the mean slope in view. At a low angle the ripples hide their far sides, so what shows leans toward the eye, reflects less than a flat sheet and mirrors a little higher up. The view through the water takes the rest.
- **The highlight** is the light off the share of the ripples' slopes that turns it to the eye (Cox and Munk 1954), where other ripples hide it from neither the eye nor the light; the sea uses the same function. The game's was a fixed power of 512 on ripples made four times steeper, with a reflectance of 0.3 to 1, where water's is 0.02 for a high sun.
- **The discs are not reflected from the screen**, since a disc that showed only while on screen would come and go as the camera tilts; the highlight is their reflection. Sky on screen within 4 degrees of the light, and less so up to 8, gives way to the sky environment map, which has no disc, where it is more than four times as bright as the map. The test is by brightness because the sky draws the discs 1.5 to 1.8 degrees above the light's direction. Without that map the screen's disc still shows beside the highlight.

### Under and on the surface

- **The water body.** Refraction follows Snell's law at the ripple normal, checked against depth. The bed's share falls with the path through the water, with coefficients fitted per material so that the authored transparency holds where the game's ramp to it ends. The bed is darkened by the light the surface sends back down. The column reflects the light that enters it, with the authored color taken as deep water's, at most 0.2. Deferred composition fogs the bed before the scene copy is taken, so the port fogs only the surface terms.
- **Foam.** The two-layer river's second layer, and the overlay that draws foam and falling water over a river, are diffuse coats lit by the sun and the ambient light. The first hides the water and its reflection where it covers them. The game gave the overlay a mirror reflection and a highlight, which foam does not have.
- **Light and shadow.** The sun's or moon's light is the share surfaces get, under the clouds' shadow, the cascades and, with Shadows on Enhanced, the terrain's shadow past them or from about 100 units on. The game fades the sun's shadow on rivers out between 30 and 70 units, and some materials turn it off; neither is kept. The ambient light is the game's ambient pair, which follows the physical sky as on surfaces when Global Illumination is Enhanced.
- **Rain.** Drops leave rings on level water where a pixel resolves them, as many as the engine's rain strength says, and roughen the reflection at every distance. Neither reaches water under the game's rain shelters, which the rivers read from the top-down map that also keeps the ground dry (`atmosphere/rain_cover.hlsli`; about 33 units around the camera). The game's few rings and splashes near the camera, drawn as effects, stay.
- **Caustics.** How much the footprint of the sun's refracted light shrinks or grows between the surface and the bed (the area ratio of Wallace's WebGL water), from four taps of the ripples' slope around the point where a level surface would let the bed point's light in. The taps lie the ripples' reach over 2.5 apart, at least a texel and a pixel, and read the normal map at the level of that spacing, so the pattern widens with depth and fades where a pixel covers it. The light is capped at about 3.5 times where the footprint folds to nothing, and divided by its mean, so the bed is no brighter on average. It scales only the sun's share of the bed's light, so shade and an overcast sky show none.

### Motion

The river textures scroll, 0.2 tiles a second at the Afghan canyon river, under motion vectors that say the surface is still. Temporal reconstruction then blends frames that do not match and moving water looks blotchy, in Vanilla too. On Enhanced, while a temporal method runs, the rivers that trace write their depth and flow into the surface record as they draw, so no mesh is drawn twice. A hook on the engine's scroll update keeps its latest steps, the shader finds the step that left its material's offsets and carries that change to the screen through the texture coordinates' derivatives, and reconstruction adds it to the camera's motion at the water's depth.

One vector per pixel follows the mean of the two normal taps, or the foam where foam covers. This is what keeps flowing water sharp: a test pattern that rides the scroll comes out of DLSS as sharp as with the game paused. The bed and the reflected scene seen through the ripples do not move with them, so flowing water stays softer than still water.

## The sea

### How the draws work

The three Fourier ocean ports share one shader and replace the game's in every view. On Enhanced, each ocean draw in the presented main view gets the sky environment map, its level texels, the clouds' shadow and the platforms' shadow from the panorama. In other views, and with Sky on Vanilla, which leaves no map, the sea stays the game's.

### Color and light

The game colors the sea with two fixed blues, scaled between 0.35 and 1 by the exposure and tinted by the sun's color, and what it reflects of the sky is another fixed blue; none of it follows the weather or the sky. Enhanced lights the sea instead.

- **The light on the water** is the sun's or moon's as surfaces get it, under the cascade and cloud shadows, plus the sky's from the environment map's level texels, since the game gives the sea no ambient input.
- **The water's color** is one color over the light on a level surface, so the hour and the weather change the sea through their light alone. It is open sea with 0.3 mg of chlorophyll per cubic meter, chosen for tropical water and not measured there, by the reflectance model of Morel and Maritorena (2001). Clear water shows little of its own light, so the platforms' shadows show less on it than in the game.
- **Sunlight in the waves.** Each wave's face takes in the sunlight that falls on it, less what other waves shade, and some light comes through the waves toward the eye, mostly toward the sun and more at the crests. Both follow a short formula within about a quarter of sunlight traced through the patch's waves. It replaces the game's fixed green on the crests, which was several times too bright toward a low sun and more than ten times away from it.
- **Foam keeps the game's places, amount and changes**, not its look. The game's simulation marks where the waves fold the surface, and an authored amount, which rain raises, sets how much of that turns to foam: 1 to 3% of the sea in clear weather and 4% in rain, about what whitecaps cover at the winds the waves stand for, 11 and 15 m/s (Monahan and O'Muircheartaigh 1980). The game draws it as a haze that is hardly solid anywhere, is stronger looking along the wind, has a fixed light besides the sun's and fades out with distance. Enhanced draws a diffuse coat with the reflectance of dense fresh foam, 0.55 (Koepke 1984), which wears from a dense cover to lace by the game's photo of foam at two real sizes. Where a pixel holds many whitecaps, their mean cover stands in. Bubbles turn the water around it turquoise: the same water where it scatters 0.01 per meter back, as measured in bubble clouds (Terrill, Melville and Stramski 2001).

### Waves

The waves' heights, direction and speed, and how the weather changes them, are the game's. So is the way they flatten to about a third looking along the wind, which no sea does: at full strength in every direction the sea looked much rougher from the decks than the game's.

The game fades its wave patch out between 50 and 270 units to hide that it repeats, which on a sea that mirrors the sky leaves a smooth bright sheet. A copy of the patch that does not repeat takes over the part of the slopes' variance that the fade removes, and what a pixel cannot resolve blurs the reflection. Each corner of a grid of triangles reads the patch at a random offset, and the three around a point mix at an even strength (Heitz and Neyret 2018). Two small copies, made the same way, add the ripples that break up long crests. The game's detail normal map is left out of the reflection, where its tiling showed as a weave.

### Reflections of the sky, structures, sun and moon

- **The sky.** The mean of four facets that stand for the slopes a pixel does not resolve, each by Fresnel's equations for water; those slopes choose the map's level using the exact `2x` mirror lobe width clamped to `[0, 8]`. At a low angle the waves hide their far sides, so the slopes in view lean toward the eye, and the far sea reflects the sky about 15 degrees above the horizon. Where one wave hides what another would reflect (Smith's masking function), it shows 0.3 of that light.
- **Mother Base structures (macro-plane Hi-Z SSR).** On `HQ` and `LQ`, a single spatially coherent ray off the macro wave plane (`0.06x` slope) traces the shared min/max reverse-Z depth pyramid (`BuildDepthPyramid`) with `80` steps and `0.45` thickness so thin diagonal struts do not break into ribbons. Rays fade smoothly when tilting back toward the camera (`dir_clip.w` in `[-0.05, 0.35]`), and both the pyramid and hit validation smoothly feather out near-camera railings (`view_z` in `8..15 m`, height above sea in `2..4.5 m`) and depth-order boundaries (`view_z - 1.0` to `view_z + 1.5`). Accepted hits perturb in texture space by the wave slope and sample 4 rotated anisotropic taps from `ocean_reflection_mips` (a 6-mip half-res confidence-weighted HDR pyramid that unfogs geometry and excludes sky so edges never contaminate). Conservative 4-sided screen-edge fades (`0.24` top, `0.10` bottom, `0.12` sides) tested on both hit and post-perturbation coordinates, smoothed silhouette alpha, and fog-extinction blending guarantee reflections blend strictly over the sky environment map with zero hard shards, zero flickering, and zero dark blobs.
- **The sun and moon** reflect off the unbiased resolved slopes (`GLITTER_SHARE = 0.92` split across the two ripple copies, keeping `lean_bias` solely on the sky reflection facets) with Tokuyoshi-Kaplanyan `ddx/ddy` pixel-footprint slope variance so near-field ripples sparkle crisply without far-field aliasing or off-axis drift at grazing angles. The game's fade while the sun is under the horizon stays; its quarter of the moon's light does not.

### Waves and weather response

- Wave amplitude is camera-invariant (`OCEAN_BASE_WAVE_STRENGTH = 0.72`) so rotating horizontally relative to the wind no longer swells or flattens the sea.
- Slope variance scales dynamically with the engine's CPU FFT displacement amplitude (`m_materials[2].x / 0.0181`, clamped `[0.75, 1.85]`) plus rain micro-ripple variance when rain is active.
- The hex-tiling loop is branch-guarded per copy so distant far-sea pixels and near-field pixels skip zero-weight anisotropic fetches.
- Both `ocean.hlsli` and `river.hlsli` gate the Vanilla shading path cleanly behind `!follows_sky` / `!CUSTOM_MGSV_ENHANCED_WATER` so Enhanced pixels no longer compute and discard Vanilla lighting.

### Contact foam and the platforms' shadow

- **Near-pillar contact foam (`HQ`).** Computed from true waterline depth (`scene_z_here - view_z`, plus a 2 px upward check for vertical pillar faces) at all distances, including `< 50 m`.
- **Under-deck sky occlusion.** A world-snapped `512x512` XZ overhead deck height map (`2 m/texel`, `ocean_deck_map.cs_5_0.hlsl`) accumulates static overhead geometry (`y > sea_y + 2.5 m`) and smoothly reduces `sky_share` under decks independently of camera orbit and sun shadow direction.
- **Past the cascades**, which fade out between about 175 and 210 units, farther with a longer Shadow Distance, a shadow map made from the panorama takes over: every surface the panorama holds is moved along the sun's light into a map across it.

### River fog, panorama, and waterfall motion

- `river.hlsli` unfogs screen hits (`hit_fog`) and submerged beds (`bed_fog`) at their own depth and applies consistent reflection-path fog extinction to geometry hits so screen hits, panorama hits, and sky/cube misses share identical fog space before `VolumeFog(..., fog)` applies camera-to-water fog once.
- `panorama.cs_5_0.hlsl` uses `10` reprojection steps (`PANORAMA_KEEP_STEPS = 10u`) and unfogs stored geometry radiance using the frame's volumetric fog texture (`t6`).
- `RIVER_OVERLAY` (`Prim_TppPrimRiverOlHnm`) writes scrolling motion vectors into `surface_record` when temporal reconstruction is enabled.

Looking down from a platform at noon the sea measured about a third darker than the game's, whose water and fixed sky color are both brighter there than the real ones, and it is lighter toward the horizon.

## Waterfalls

Waterfalls are river shaders for the falling water, which the river ports cover, plus a cloud of liquid spray, which is the [effects guide's](../effects/README.md#splashes-and-raindrops).

## Decisions

What was built and dropped on the sea:

- **A screen trace of the scene.** One ray a pixel off each wave facet gave hard-edged shards of the platforms that flickered. A reflection that exists only while its source is on screen came and went as the camera tilted. A ray calm enough to hold still drew a flat mirror image on a sea with waves.
- **A soft reflection of the platforms**, marched through a blurred copy of the panorama, with a third ray straight up that shaded the water under them. It held still under a free camera but not in play. The player's camera swings around the player as it turns and the panorama keeps one surface per direction, so a railing or a deck's edge near the camera hides the leg behind it, and a leg or a deck's underside is unknown until it has been on screen. Dark patches appeared under the platforms, grew and broke up as the camera panned.
- **The diffuse trace's results.** They hold nothing for the sea, which draws after them and is not in the G-buffer.
- **The game's darkening where something stands behind the surface**, which added nothing visible.
- **The game's two blues, scaled to its brightness at noon.** They looked violet in the shade, because they gave back three to four times as much green and blue as real water, and far more red.
- **Copies of the wave patch turned a little against each other.** From a high deck their repeats still lined up as rows in the sun's glitter.
- **A ray toward the sun through the panorama** for the far shadows. It has to guess how thick things are, and thin bridges left ribs between its steps.

And on rivers:

- **Stretching the pixels at the screen's edge past it.** Something that only touches the top of the screen then draws a tall false reflection that shrinks as the camera looks up.
- **Caustics as a sum over 49 surface samples** (Yuksel and Keyser 2009). It matched a photon count better, at about twelve times the reads.
- **Removing the duplicate sun and moon disc by brightness near the light.** The river shader's light direction sits 1.45 to 1.8 degrees lower than the atmosphere's drawn disc, so geometric angle tests against the light direction either missed the disc or leaked it past foreground trees. Replacing sky taps within 4 to 8 degrees of the light that exceed four times the sky environment map's brightness removes the duplicate disc consistently, dropping peak water brightness from hundreds of scene units to match off-screen levels.
- **A separate D3D11 depth pyramid (`river_depth_mips.cs_5_0.hlsl`).** Rivers draw after forward opaque, glass, emissive and ocean passes whose depth Block 1's pre-forward reflection pyramid does not hold, and must still run when Global Illumination is Vanilla, so they keep their own packed min/max pyramid on D3D11.

## Settings

| Control | Key | Values | Default |
|---|---|---|---|
| Water | `WaterMode` | Vanilla, Enhanced | Enhanced |
| Caustics | `WaterCaustics` | 0 to 100% | 100% |
| Water Debug View | `WaterDebugView` | Off, Reflections, Panorama, Caustics | Off |

Caustics and the debug view are under Water (Advanced), shown with Water on Enhanced. The debug view colors what rivers reflect, or shows what the panorama holds or the caustics' focusing alone.

Enhanced needs the RenoDX tone mapper, because under the Vanilla tone mapper the scene copy that water reads already holds the game's tone curve. Without it Water is off, its controls are disabled, and a red note above them says why.

## Checking a change

- Compare the ports with the game's shaders on Vanilla after every edit.
- Judge Enhanced in video of the player's camera panning, which also moves the camera around the player, and of walking, near the platforms' legs as well as over open sea. Still frames and a free camera hide what comes and goes.
- Check changes to the sea's reflections of the sky and the sun, which use one slope variance and one masking function, against rays traced over a random sea, so that it reflects no more light than it gets.
