# Water

The game draws rivers, ponds, puddles and a helicopter's downwash on water with one shader family, and the sea around Mother Base and the ACC with another. The mod replaces both with ports that equal the game's shaders on Vanilla. With **Water** set to Enhanced they take the light that surfaces get and reflect and refract as water does. The reasons for each choice, and what was tried and dropped, are in the [design](../docs/DESIGN.md#6-water).

## Files

| File | Contents |
|---|---|
| `settings.hpp` | The Water controls |
| `state.hpp` | What the water draws share: the inputs the mod adds to them, the images kept between them, and each command list's record |
| `river.hpp` | The river ports' hashes, their inputs, the depth pyramid, the river frame and the surface record's image |
| `ocean.hpp` | The ocean ports' hashes, their inputs, and the platforms' shadow on the sea |
| `panorama.hpp`, `panorama.hlsli`, `panorama.cs_5_0.hlsl` | The panorama: its images and update, and its layout, lookup and march |
| `panorama_shadow.cs_5_0.hlsl` | The platforms' shadow on the sea past the game's shadow maps, made from the panorama |
| `river.hlsli` | The river family's shader, with everything Enhanced |
| `river_native.hlsli` | The game's river math, one function per node |
| `river_mirror.hlsli` | What a river's mirror ray meets, on screen and in the panorama |
| `river_depth_mips.cs_5_0.hlsl` | A level of the depth pyramid the mirror trace reads |
| `river_ripple_loss.cs_5_0.hlsl` | How much of a normal map's ripples each level loses, once per map ([texture_maps.hpp](../rendering/texture_maps.hpp)) |
| `ocean.hlsli` | The Fourier ocean's shader |
| `ocean_24h.hlsli` | The shader of another sea in the game's code, TwentyFourHourOcean |
| `water_common.hlsli` | What the rivers and the sea have in common |
| `native/` | A file per port that sets its variant |

[The surface record](../rendering/surface_record.hpp) is in `rendering/`, because reconstruction reads it. What rivers share with glass is in the folders of its subject: how a cube map takes today's sky and light in [area_cube.hlsli](../lighting/reflections/area_cube.hlsli), the sky's light in [sky_light.hlsli](../atmosphere/sky/sky_light.hlsli) and the game's sun shadow in [cascade_shadow.hlsli](../lighting/shadows/cascade_shadow.hlsli).

## Rivers, ponds and puddles

The ports replace the game's shaders in the presented main view only. On Enhanced the first tracing draw of a command list makes what the others read: the depth pyramid, the panorama's update, the river frame (the engine's latest scroll steps, the rain and the place of the rain cover map) and, while a temporal method runs, the surface record, in which the draws leave the water's depth and flow. A list the game executes again makes them again. The maps of a cube or normal map are made at the next Present and stay with the texture.

Rays that miss the screen take the panorama, then the sky environment map where the game's cube shows sky with Sky on Enhanced, and else the cube. With Shadows on Enhanced the terrain shades rivers past the game's shadow maps, and inside them too from about 100 units on, and with Global Illumination on Enhanced the ambient light on water follows the physical sky as it does on surfaces.

The model and two-layer ports force the depth test before the shader (`[earlydepthstencil]`), because on Enhanced they write the surface record through an unordered-access view. They write no depth and discard nothing, so the image on Vanilla is the same.

The marsh keeps the game's shader, by the owner's choice: in play it is a few puddles. There is no view from under water, because the game has none and the player cannot dive.

## The sea

The three Fourier ocean ports share one shader and replace the game's in every view, apart from the fog volume's read and the tone curve equal to it. On Enhanced each ocean draw in the presented main view gets the sky environment map, its level texels, the clouds' shadow and the platforms' shadow from the panorama. The sea then takes the sun's and the sky's light and reflects the map; without the map (Sky on Vanilla) and in other views it stays the game's. It reflects only the sky, the sun and the moon.

The game's code holds a second sea, TwentyFourHourOcean, whose waves come from a table and which lies on a level board. No capture has shown it. Its two ports equal the game's shaders apart from the same two edits, and Enhanced does not change them.

The platforms darken the sea only through the sun's shadow, which takes a quarter of the sky's light too, as the game's does. Past the cascades that shadow comes from the panorama, which on the sea leaves out what is near the camera.

## Settings

| Control | Key | Values | Default |
|---|---|---|---|
| Water | `WaterMode` | Vanilla, Enhanced | Enhanced |
| Caustics | `WaterCaustics` | 0 to 100% | 100% |
| Water Debug View | `WaterDebugView` | Off, Reflections, Panorama, Caustics | Off |

Caustics and the debug view are under Water (Advanced), shown with Water on Enhanced. Enhanced needs the RenoDX tone mapper, because under the Vanilla tone mapper the scene copy that water reads already holds the game's tone curve. Water is then off, its controls are disabled, and a red note above them says why.

## Checking changes

- Compare the ports with the game's shaders on Vanilla after every edit.
- Judge Enhanced in video of the player's camera panning, which also moves the camera around the player, and of walking, near the platforms' legs as well as over open sea. Still frames and a free camera alone hide what comes and goes.
- Check changes to the sea's reflections of the sky and the sun, which use one slope variance and one masking function, against rays traced over a random sea, so that it reflects no more light than it gets.
- Water Debug View colors what rivers reflect, or shows what the panorama alone holds or the caustics' focusing alone.
