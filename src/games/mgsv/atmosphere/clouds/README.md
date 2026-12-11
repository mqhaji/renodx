# Clouds

The game draws its clouds with one forward draw after the sky and the painted cloud layers (`tpp3dfw_generativeClouds`): a dome around the camera whose pixel shader takes eight samples of two noise textures along the view ray, lights them with the sun or moon through a fixed phase function plus a flat ambient term, and blends the result over the sky in sRGB-encoded values. The clouds cast no shadow. The sun shaders and the fog do have a cloud shadow term, but the texture it reads was a 1 × 1 placeholder in every scene inspected.

Just before it the game draws its painted cloud layers (`tpp3dfw_constant_sky`): four texture layers on a larger dome that follows the camera horizontally, most of what an overcast sky shows. They are blended the same way.

With **Sky** set to Enhanced (the setting also selects the physical sky), the main view's clouds, both draws, are blended in linear light, and the generative clouds shade the world. The clouds themselves are the game's: the same shapes, amount, drift and light. Vanilla, and every view other than the presented main view, keeps the game's shaders.

## The ports

`sky/native/tpp3dfw_generativeClouds_0x22DC672A.ps_5_0.hlsl` is a port of the generative clouds' shader. The march (`cloud_march.hlsli`), the phase function, the light and the far fog are the game's, read from its decompiled shader. `sky/native/tpp3dfw_constant_sky_0x5333C257.ps_5_0.hlsl` is the painted layers' decompiled shader with only its output changed. In both, two things differ from the game:

- **The blend.** The scene target holds sRGB-encoded values, and the game blends the clouds into it as they are, which thins bright cloud edges over a darker sky and thickens dark ones. The host copies the target just before each draw (`runtime.hpp`), and the ports blend cloud and scene in linear light and output what the draws' blend (one, inverse source alpha) turns into that result (`cloud_blend.hlsli`). The output can be negative, so the ports run only on the 16-bit float target the mod gives the scene; on another format the game's shaders stay and the log says so once. Over the sun or moon the scene's alpha holds the disc's share of the pixel's light, which the sky port writes as a negative value; the ports pass that share as a direct beam (`SkyBeam` in `sky/atmosphere.hlsli`: what the cloud lets through of the sky, to the eighth power) and write the alpha that leaves the new share for the next draw.
- **The dither.** The game adds a fixed 8 × 8 screen pattern to the color and the alpha. The float target has no steps for it to hide, and it showed as a grid in the clouds at raised contrast, so the ports leave it out.

## The shadow

The game's clouds have no place in the world: the shader marches from a point on a dome centered on the camera, and reads its noise at that point's world position. The shadow follows from that: the light that reaches a place is taken through the clouds the camera would see toward the sun or moon if it stood where that light passed the camera's height. So the ground around the camera is in shadow when a cloud is in front of the sun, the shadows stay on the ground as the camera moves level, and they shift when it climbs, as the clouds in the sky do.

`cloud_shadow.cs_5_0.hlsl` fills a 512 × 512 map each frame, in the cloud draw's command list, with the transmittance of the same march along the direction of the light that shades the ground (the sun draw's). The game's noise lookups all repeat within 40 km over the material's noise scale (9 in the game's data, so about 4.4 km), and the map covers one repeat, so it tiles over the world and needs no origin or fade. The pass writes no shadow when the light is not above the horizon, when the cover is 0, or for another noise scale.

A texel holds the share of the direct light that gets through: 1 through clear sky, down to 0.35 under thick cloud (`SCATTERED_SHARE`, set by eye: a thick cloud still passes scattered light). Readers divide by the map's mean (`cloud_shadow.hlsli`). The artists' light color for a weather is the light under that weather's clouds, so the clouds move it between their shadows and their gaps and keep its average. The shadows show most in sunny weather, whose cover wanders between none and nearly full. Under a full overcast (cover 1, as in cloudy, rainy, sandstorm and foggy weather) the map is more even but not flat: in rain at Mother Base the light near the camera was measured up to about 1.6 times the map's mean in a gap, and whole frames in cloudy weather and rain between about a fifth darker and a third brighter than Vanilla's as the clouds drifted (2026-12-11).

Readers:

- The five sun light ports (`SunLight_DL_CS`, `SunLight_DL_CS_ES`, `SSLighting2_Sun_LargestCascade`, and `SunLight_DL` and `SunLight_DL_ES`, which light what lies past the cascades) multiply their shadow term by it. The host binds the map at t24 for every sun draw of the main view and selects the port for that draw whatever Shadows is set to.
- The fog's visibility pass (`atmosphere/fog/fog_visibility.cs_5_0.hlsl`) multiplies the sun's visibility in each cell by it. The fog stores that visibility in half floats, so the gaps brighten the fog as they brighten surfaces.
- The sky environment map's pass (`sky/sky_environment.cs_5_0.hlsl`) takes it along its far fog as the fog does, and at the camera for the sun or moon light on the ground under the horizon.

Readers take the map's second mip: the pass samples the game's noise more coarsely than its texels, and the average steadies the shadow as the clouds drift. The map stays in use for five seconds after its pass last ran, which outlasts a hitch; without it the readers see no cloud shadow.

## Limits

- The painted cloud layers cast no shadow: their pattern is tied to the camera, not the world, so the most it could give is an even dimming of the sun.
- Forward-lit surfaces (particles, water, glass) take no cloud shadow.
- A sun draw's list takes the shadow map when it is recorded, and the game replays recorded lists. Switching Clouds on, the shadows appear when the sun draw is next recorded. Switching it off, the next run of the shadow pass's job fills the map with 1, so the shadows go at once.
- In the fog the cloud shadow applies together with the shadow maps' shadows, so it fades out with them around dawn and dusk, when the maps belong to another body than the one the game lights the fog from ([fog guide](../fog/README.md)).
- The shadow pass and the sky environment map's fill run with the generative clouds' draw. The ACC draws only the painted layers, so it has neither.
- The shadow pass runs with the cloud draw. Whether the game ever leaves the dome out of a frame (looking straight down, for example) was not checked; if it does, the shadows stay as they were for five seconds, go, and return with the dome.
- The game holds its shadow-casting light at 26 to 27 degrees of elevation when the sun or moon is low, and the cloud shadows follow that light, like every other shadow.
- Reflections and other views show the game's clouds.

## Checked in game

In Afghanistan on 2026-12-10, after reconstruction: Enhanced against Vanilla at a cloudy noon shows the same cloud shapes with the blend as the only difference; a sunny morning, rain, a clear night, the cover's zero point at 06:14 and a cloudy afternoon draw without artifacts. With a test pattern in the shadow map, the pattern covered the ground from the camera to the horizon and repeated without seams, which is how the two sun ports without shadow maps were found missing. With the real map on a sunny morning, soft cloud-sized patches of shade lay across the terrain seen from above.

Later the same day, with the painted layers' port: Enhanced against Vanilla in Afghanistan at a cloudy noon, rain at 13:00 and at dawn, a sandstorm, fog, a cloudy dusk, a clear night with the moon and a sunny morning, at Mother Base on a cloudy afternoon, in Africa on a sunny morning and in the ACC (painted layers only) look the same in kind. From above on a sunny morning the Fog Debug View showed the fog darker under clouds and brighter in the gaps than with Vanilla. After switching Clouds off, frames 3 and 12 seconds later matched, so the shade was gone within 3 seconds.

Not checked: the sortie menu; the look in play, in motion; that a patch of shade lines up with a cloud in front of the sun (it follows from the construction and was not measured); moonlit nights with part cover.
