# Glass

The game's glass mirrors a cube map of the place, captured at a clear noon, and lights it as if it were paint. With Global Illumination and Sky on Enhanced it mirrors today's sky and light instead. Those two settings switch it; glass has no control of its own. Other views than the presented main one, and Vanilla, draw as the game does.

## Files

| File | Contents |
|---|---|
| `glass.hlsli` | The game's glass shader with the mod's edits, one source for ten shaders (twelve hashes with twin pairs) |
| `glass.hpp` | The shaders' hashes, the cube each reads, and what their draws get: the sky environment map, the clouds' shadow, where the cube shows sky, and the scene behind the glass |
| `fox3dfw_glass_*`, `tpp3dfw_MetalicBacteriaGlass_*` | A file per shader that sets its variant |

How a cube map takes today's sky and light is in [area_cube.hlsli](../reflections/area_cube.hlsli), which rivers use too, and the sky's light in [sky_light.hlsli](../../atmosphere/sky/sky_light.hlsli).

## How it works

- **Surroundings.** The sky environment map replaces the cube's sky, and today's light relights the rest, as on [rivers](../../water/README.md). How much sky there is comes from the engine's ambient light on the glass, which its light probes shade, over the map's light on open ground: all of it on a truck in the open, half under a camouflage net, 7% at a window under a porch. Cubes of rooms, which show little sky, are lit as in the game.
- **Glass.** The environment cube mirrors sharply while direct sun/moon and local-light specular respect the material's authored roughness (`m_materials[3].y`, or `m_materials[4].z` for metallic archaea glass) and hemisphere test (`dot(N, L) > 0`). Local lamps use normalized GGX with Karis sphere-area widening so invisible unshadowed fill lights (such as the ACC cabin lights) do not reflect as bright bare bulbs, and sun/moon discs widen by the glass roughness lobe. A pane reflects at both sides, at least what clear glass does. The light it lets through is added in linear light.

## Limits

- The surroundings are as sharp as the game's cube, 64 texels across a face in open places, and nothing near the glass shows in it.
- An object has one ambient light, so a window between a dark room and a bright yard mirrors the same on both sides: 1.8 times what it should seen from the room, and a tenth of it from the yard. Nothing in the engine tells the sides apart: the room's light probes also cover the yard, and the shadow maps show a dark room and a shaded yard alike. A screen trace would not help, because a window mostly mirrors what is behind the viewer. This waits for the traced methods.
- The shards of a shot window are drawn by the liquid shaders ([effects](../../effects/README.md#splashes-and-raindrops)).

## Checking a change

Compare the glass with a picture of what it should mirror, not with Vanilla: put the camera at a truck's windshield and render the scene in the directions the windshield mirrors. The windshield's light over that picture's was 1.15 at noon, 1.05 under clouds and 0.73 at night, against 0.84, 0.48 and 0.46 for the game's.
