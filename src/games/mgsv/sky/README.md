# Sky

The game draws its sky with one full-screen draw after deferred composition (`Sky_Draw_TppBaked` or `Sky_Draw_Tpp`). The shader reads a table of scattered light the engine bakes for the sun's position and the weather, pastes the sun or moon over it as a sprite, multiplies by the weather's sky color, lays the far fog over the result, and tone maps and encodes it like the rest of the scene. Surfaces never see that sky: their ambient light is a separately baked sky light, and reflections that leave the screen take the engine's environment light. The drawn sky, the baked sky light and the fog were authored apart and differ in level and hue.

With **Sky** set to Enhanced (the default), the main view's sky comes from a physical model of the air, the sun and moon are discs at their real brightness, the clouds are blended in linear light and cast shadows ([cloud guide](../atmosphere/clouds/README.md)), and the same sky, with its clouds and far fog, is kept in an environment map for every direction. Reflections that leave the screen read that map, and with Global Illumination on Enhanced the ambient light follows it. Vanilla draws the game's sky and clouds.

The goal is a sky that keeps the game's look in every weather and at every time of day, and that is one model the visible sky, the reflections and the ambient light share. It is not meant to be a physically exact sky. Where a value the artists set carries the game's look, it is kept and fed into the model. [Choices and trade-offs](#choices-and-trade-offs) lists what was kept, what was replaced and which more physical options were tried and dropped, each with its reason.

## Files

| File | Contents |
|---|---|
| `engine/sky_state.hpp` | The hooks that keep the engine's sun direction, sun and moon lux, cloudiness, sky level scale, camera height and the fog's exposure |
| `sky/runtime.hpp` | The Sky setting, the table passes on D3D12, the sky draw's bindings, the environment map's fill on D3D11 and what the reflections and the ambient light read |
| `sky/atmosphere.hlsli` | The air, the table layouts, the sky's light along a direction, and the game's lift, tint, far fog amount and beam rule |
| `sky/sky_tables.hlsli`, `sky_transmittance.cs_6_8.hlsl`, `sky_multiple_scattering.cs_6_8.hlsl`, `sky_view.cs_6_8.hlsl` | The three table passes |
| `sky/sky.hlsli` | The physical sky the two sky ports draw, with the discs and the debug view |
| `sky/sky_environment.cs_5_0.hlsl` | The environment map, its far fog, its ground and its light in the game's sky light form |
| `sky/native/` | The ports of the game's sky and cloud shaders |

## How it works

### The engine's state

Two hooks in `engine/sky_state.hpp` keep what the engine hands its sky draw: the direction toward the sun (the engine places the moon opposite it), the sun's and moon's lux, the weather's cloudiness (0 in sunny weather, 1 in every other) and the weather's sky color sun scale, the factor the engine puts on the sky's level. A third keeps the exposure the engine puts on the volumetric fog's light, for the fog's direct share and the environment map's light. The camera's height comes from the view matrix, rounded to 25 m. Nothing is fitted to captures.

### The tables

The model is Hillaire's 2020 sky ("A Scalable and Production Ready Sky and Atmosphere Rendering Technique") on the engine's planet, 6360 km in radius under 60 km of air:

- **Transmittance** (256 × 64): how much light gets through the air from a height toward a direction.
- **Multiple scattering** (32 × 32): the light scattered more than once, in the paper's closed form.
- **Sky view** (192 × 108): the sky around the camera, lit by the sun and by the moon opposite it. A second image keeps the sun's haze scattering without its phase function, so the sky draw applies the phase per pixel and the glow around the sun stays sharp at this table size.

The air's Rayleigh scattering is that of Bruneton's 2017 reference atmosphere, which is also what the game uses. The haze is the engine's: thin with a strong forward lobe in clear weather, dense and nearly even in every other weather, with the light halved under an overcast deck. Light is carried in the game's three sky channels (680, 550 and 440 nm) under a white sun.

The passes run on D3D12, and only when the engine's state changes: the transmittance and multiple scattering tables depend only on the air, so they are redone only when the weather changes. With Global Illumination on Enhanced they are recorded in the main D3D12 block; otherwise the sky draw cuts a submission of its own into the list ahead of it.

### The sky draw

The two sky ports draw the physical sky once the tables are bound (`PhysicalSky` in `sky.hlsli`). Each pixel lifts its view as the game does, reads the sky view tables, adds the weather's floor of sky light, applies the exposure, the game's sky color and its far fog, adds the discs, and tone maps and encodes as the game's shader does. `Sky_Draw_TppNoSky`, which the game uses in a sandstorm and which draws only fog, keeps its port.

### The sun and moon

Each body is a disc of the game's sprite size (0.52 degrees in radius for the sun, 0.93 for the moon) that casts the body's lux: its brightness is the lux over the disc's solid angle, through the air's transmittance along the view, so it reddens and dims toward the horizon without any authored color. The sun has limb darkening per channel. The moon shows the game's moon photo, normalized to its mean, always at full phase.

In clear weather the discs are far brighter than the display's peak. They are hidden as a direct beam would be: where the game's sprite fade, far fog and clouds let a share of the sky through, the disc keeps that share to the eighth power (`SkyBeam` in `atmosphere.hlsli`). The sky draw writes the discs' share of each pixel's light as a negative alpha in the scene target, and the cloud ports read it to dim the discs behind the clouds they draw.

### The environment map

`sky_environment.cs_5_0.hlsl` fills an octahedral map of the whole sphere (256 texels a side, half floats, with mips) in the scene's exposed light. It is filled on D3D11 in the main view's cloud draw list each time the list runs. Above the horizon a texel holds the same sky as the sky draw, lifted and tinted the same way, under the far fog and the generative clouds, without the discs. Below the horizon it holds the ground.

- **Far fog.** With Fog on Enhanced, the fog along each direction is computed from the fog's medium and constants (`FarFog`, with the medium shared through `atmosphere/fog/fog_medium.hlsli`) in sixteen stretches out to the fog volume's reach, each lit under the clouds' shadow at its middle. With Fog on Vanilla the map reads the fog volume's far slice, clamped to the screen's nearest edge for directions off the screen.
- **Ground.** The first thread group of the ambient compose (`lighting/indirect/compose/gtvbgi_add.cs_5_0.hlsl`) measures the mean albedo of the upward-facing pixels in view, blended over about 32 frames. The ground is that color lit by the map's own sky light and by the game's sun or moon light under the clouds' shadow at the camera. Until a color is measured it is 0.1.
- **Light.** The pass also sums the sky over the upper hemisphere into nine spherical-harmonic coefficients, adds the ground for the lower one, and writes the result in the form of the game's sky light, next to a texel that compares the game's sky light with the map's on an upward surface. The light takes the far fog before the engine's exposure offset. The engine exposes the fog apart from the scene (`tpp::ef::impl::GetExternalParameters`): the weather files hold it at 2^-14 by day while the scene's exposure is anywhere from 2^-14 to 2^-2, and between 2^-10 and 2^-8 at night. The map draws the fog that way, as the frame does, so its fog dims against surfaces when the view adapts to a dark place, and a light summed from it fell with it: at an overcast noon the light in a dark room was about half the light in the yard outside at the same moment. So the light sums the fog at the fog's exposure in place of the scene's, the same from every view.

### What reads the map

- **Reflections.** Rays that leave the screen take the sky from the map in place of the sky in the game's environment light, by an estimate of how open the sky is at the pixel ([reflection guide](../lighting/reflections/README.md)).
- **Ambient light.** With Global Illumination on Enhanced, the sky's share of the game's ambient light becomes the map's light, and the light probes' share is scaled by the change of the sky's light at the surface's facing and toward where the probes' light comes from ([lighting guide](../lighting/indirect/README.md)). Ambient occlusion and the bounce light follow.
- **Sky Debug View.** The sky draw shows the map along the view and the whole map in the corner.

## Choices and trade-offs

### Kept from the game

- **The sky's level.** The sky is lit at the game's level (π × the body's lux × the weather's sky color sun scale), not at the physical one, which is about 1.6 times lower at noon and 6 to 15 times lower at dusk. The game's exposure and far fog are authored for that level. With the physical level, noon was darker and dusk far darker than the exposure is set for.
- **The sky color.** The weather's tint (`SetSkyColor`) multiplies the sky, the discs and the map. A physical twilight is orange only within 5 to 10 degrees of the set sun and gray elsewhere, so the game's warm dawn and dusk comes from this tint. Without it the sky was physically right and looked worse than the game's side by side. Putting it on the map as well lets reflections and shade take the sky's warmth. The cost is that the sky's color is partly authored, and that the tint also colors the discs.
- **The horizon lift.** The game raises the view by an authored amount, which lowers the horizon in the ACC and the sortie and is about zero on the maps. Kept so those two views frame the sky as the game does. The lift moves the sky, with its sun, against the true directions, in the ACC by about 20 degrees, so the sun in the window does not line up with the cabin's shadows.
- **The far fog over the sky.** The game lays its fog over the sky by an authored amount that falls with height. Kept so the horizon meets the fogged terrain; the fog's colors are the ones that agree with the sky there.
- **The weather's floor of sky light.** The game adds a flat blue light whose level carries the dusk and night it authored. Removing it left twilight too dark for the game's exposure, and as a flat add it washed the twilight sky gray, so it is kept as a level: the physical sky is scaled up by the floor's mean brightness and keeps its own shape and color.
- **The engine's haze, two states.** Clear weather and one gray state for every other weather, as the engine has them. Measured hazes are denser and were tried (below).
- **The sprite's fade.** The game fades its sprite out in cloudy weather and between the sun's last light and the moon's first. The discs follow it, so they are gone when the game's are.
- **The sprites' sizes.** About twice and three and a half times the real sun and moon. The owner chose them over the true sizes after seeing both in game. Each disc still casts its lux, so a larger disc is dimmer per pixel.
- **The moon's lux.** The game's moon casts 50 lux, about 200 times a real full moon, and the same moon lights the scene, so its brightness against the ground it lights is right.
- **The horizon repeated below itself.** The game's sky has no ground; directions under the horizon repeat the horizon. Kept in the visible sky, where terrain or ocean covers it. The map holds the ground there instead.
- **The clouds.** Their shapes, amount, drift and light are the game's; only the blend and the shadow are new. A cloud layer with depth in the world was built first and shelved for its look ([cloud guide](../atmosphere/clouds/README.md)).
- **The dither.** The game's 8 × 8 pattern stays only without temporal reconstruction, which would take a fixed pattern for detail.
- **The tone map and encoding.** The scene target holds sRGB-encoded values from deferred composition on, so the sky encodes as the game's does.
- **The held light.** At a low sun the engine holds the light surfaces and shadows use at 26 to 29 degrees of elevation while the sky follows the true sun. Enhanced shadows lower the hold to 2 degrees, so surfaces are lit from the sun the sky shows ([shadow guide](../lighting/shadows/README.md#sun-movement)); with Vanilla shadows the hold stays.

### Replaced

- **The baked sky table, by the physical tables.** A model can be evaluated for any direction at any time, which the environment map needs, and it gives the sky around the sun a glow that follows the haze. The owner found the game's sky dim and accepted a change of look.
- **The sprite, by lit discs.** The game's sprite is clamped to the level of a white surface before the tone curve, tinted, flat, and it replaces the sky behind it, so at a low sun it is darker than the sky around it. A disc that casts the body's lux through the air is as bright as the sun is, dims and reddens at the horizon, and feeds bloom.
- **The sprite's blend, by the beam rule.** The game hides its sprite with the same share it blends the sky by, which is right for a sprite about as bright as the sky. A disc thousands of times brighter would shine through clouds that look solid. The share is raised to the eighth power: a cloud or fog that looks solid is far deeper to a direct beam than the blend shows.
- **The sky in off-screen reflections, by the map.** The game's environment light is integrated and has no direction, so a reflection that left the screen could not show where the sky is bright.
- **The baked sky light, by the map's, with Global Illumination on Enhanced.** Shade then takes the color and level of the sky that is drawn, including the tint, the clouds' shadow and the ground's bounce. The cost is that the look of shade changes where the bake and the drawn sky disagreed: at dusk on an Afghanistan hill shade is warm where the bake was blue, and under the African canopy the frame is a fifth darker at noon.
- **The fog volume's edge in the map, by fog computed per direction.** The volume covers the view only. Reading its edge for directions off the screen made the ambient light in rain swing by a fifth and more as the camera turned.
- **A fixed ground color, by the measured one.** The ground's bounce takes the color of the terrain in view.

### More physical options that were not used

- **True colors and ozone.** Carrying light at CIE wavelengths has about a third more red against green and blue. Under the game's warm tints that turned the sky lavender, and ozone turned dusk pink. The tints were authored on the game's three channels, so the model uses them.
- **A sky without the authored level, tint and floor.** Built and compared in game. Noon was a darker blue, dawn and dusk were gray away from the sun, and the far fog and exposure no longer fit the sky. It was right and looked worse than the game's sky.
- **Exact multiple scattering.** The closed form treats higher-order scattering as even in every direction. Against a path-traced reference (offline, 2026-12-10, with an earlier haze) it left the sky 5 to 15% dim near the horizon by day and 20 to 50% dim at twilight. Tables with every order computed were ruled out by the owner as too expensive. The shortfall is accepted.
- **Measured haze by region.** Presets from aerosol measurements for Afghanistan, central Africa and open ocean were built. Noon in Africa and at Mother Base turned pale and white, and in Afghanistan the low sun was lost in a white glow. One measured ocean haze everywhere whitened the sky around the sun well past the game's. The engine's haze is thinner than the measured ones and gives the sky the game has.
- **The true disc sizes.** See the sprites' sizes above.
- **A physical optical depth for clouds and fog over the discs.** The game's clouds and far fog have an authored blend share, not an optical depth, and its clouds have no thickness to measure. The beam rule's one exponent stands in for it.
- **A brightness cap on the discs.** Proposed to keep the discs from shining through clouds, and rejected by the owner: the tone mapper comes after, so a cap in the sky only makes the sun dim. The beam rule replaced it. One display-relative limit remains: the moon's mean is shown at half the display's peak, because exposed for the night it would be a white disc without its markings, which the adapted eye does see.
- **The moon's phase.** The engine places the moon opposite the sun on a date that never changes, a day before a full moon, so the game's moon is always full and the disc matches it. A lunar cycle of the mod's own would have to dim the moonlight with it, which changes play at night; the owner declined it.
- **Fitting the sky to the game's ambient light.** Scaling the sky and clouds until they matched the baked sky light was built and reverted by the owner: it moves the physical part toward the authored one, and night skies looked like twilight. The ambient light follows the sky instead.
- **Every shadow in the map's fog.** The map's fog takes the clouds' shadow but not the shadow maps', the terrain's, local lights, the fog's unevenness or the rain shelter. Those vary with the view or with distance from the camera, and the map must not change as the camera turns. Without the clouds' shadow the map was 15 to 37% darker than the visible fog in rain and cloudy weather, so that one is in.
- **Ground from the world.** The ground's color is the mean of the surfaces in view, not of the terrain around the camera, so it shifts a little with the view. Its effect on the frame is a few percent.
- **A haze volume from the sky model.** The engine's fog volume stands in for the air between the camera and the scene. Making the fog's medium and the sky's one is a later stage of the roadmap.
- **A disc drawn after reconstruction, and a sunstar pass.** Both were considered to keep the disc's edge sharp and to give it rays. The disc stays in the sky draw, before reconstruction, where depth of field, motion blur and the clouds treat it as part of the scene; rays belong to the bloom, which is to be replaced.

### Where it runs

- **Tables on D3D12, inside the main block.** The frame should have one D3D12 block when every Enhanced option is on, so the tables share the block the diffuse denoiser and the reflections use and add no round trip. Only when Global Illumination is not on Enhanced do they get a submission of their own.
- **Tables only on change.** Their inputs change about once in five frames while the game's clock runs, and the result for unchanged inputs is the same.
- **The map on D3D11, in the cloud draw's list.** The map needs the cloud draw's constants and noise textures, which are at hand there, and the game replays recorded lists, so work that must run every frame has to be a job in the list. The plan had put the map in the D3D12 block with the previous frame's cloud constants. The fill's cost was below what the measurement could resolve, so it stayed where its inputs are; the price is one copy into a texture D3D12 can read.
- **No discs in the map.** Surfaces take the sun's and moon's light and highlight from their own lighting terms. A disc in the map would add it twice and would need far more than 256 texels.

## Settings and fallbacks

**Sky**, under Atmosphere, selects Vanilla or Enhanced (the default). It needs Direct3D 12 with Shader Model 6.8 and the engine entries in `engine/sky_state.hpp`. Without them, and until the first tables exist, the ports draw the game's sky. The cloud ports need the 16-bit float scene target. Switching to Vanilla clears the tables' flag, so lists the game replays fall back at once.

**Sky Debug View**, under Atmosphere (Advanced), draws the sky from the environment map, which should look like the sky without the sun and moon, and shows the whole map in the top left corner. Every cloud draw covers it, so a comparison of the map with the sky needs the clouds hidden.

## Limits

- The painted cloud layers and the small cloud sprites are not in the map, so reflections and the ambient light do not see them. An overcast sky is mostly painted layers; its level in the map comes from the overcast air and the far fog.
- Forward-lit surfaces, particles and the oceans keep the game's ambient light and sky.
- With Global Illumination on Vanilla the ambient light is the game's bake, and nothing reads the map's light.
- The moon is always full, and the moon is always opposite the sun, as the engine places it.
- The map's ground is flat and one color. Under the horizon the visible sky repeats the horizon.
- The map takes its ground light from the fill before, one frame late.
- Other views draw the physical sky from the main view's tables, with the game's clouds. The map, and so the reflections' and the ambient light's sky, belongs to the main view.
- The map is filled with the generative clouds' draw. The ACC draws only the painted cloud layers, so there the map is not filled, and reflections and the ambient light keep the game's.
- The clouds' shadow moves the light in overcast weather too: in cloudy weather and rain the frame was measured between about a fifth darker and a third brighter than Vanilla's, depending on the clouds over the camera ([cloud guide](../atmosphere/clouds/README.md)).
- The closed-form multiple scattering leaves the sky a little dim near the horizon, most at twilight.
- To judge how open the sky is at a pixel, the reflections still scale the map to the game's baked sky light before comparing it with the game's environment light.
- The light counts the far fog before the engine's exposure offset, and the frame draws it after. Outdoors on an Afghanistan hill the drawn fog was 0.6 to 0.9 of that at noon, 0.3 at 07:00 and 0.2 to 0.3 at night, so at a low sun and at night the ambient light holds more fog light than the sky in view shows. The map the reflections read draws its sky and fog as the frame does; the ground under its horizon is lit by the light, as the frame's ground is with Global Illumination on Enhanced.
- With Vanilla shadows, at a low sun the sky follows the true sun while surfaces are lit from the engine's held direction.
- Stars are the game's forward models and are unchanged.

## Checked in game

Frames are the tone mapper's input after reconstruction, 2026-12-11, at 4K with DLSS.

- **The map against the sky.** At Mother Base with the cloud draws hidden, the map along the view (Sky Debug View) is within 1% of the sky at sunrise, within 2% in rain and within about 3% in cloudy weather. Turning and pitching the camera changes the map's upper half by under 0.3% and its lower half by under 0.7%. Before the map's fog took the clouds' shadow it was 15 to 37% darker than the sky's fog in rain and 8 to 30% in cloudy weather; with Fog Shadow Strength at 0 the two agreed within 1%, which named the cause.
- **Enhanced against Vanilla.** Frame medians at clear noon are within 4% at Mother Base and within 1% on an Afghanistan hill. In cloudy weather and rain the frame follows the clouds' shadow at the camera: at Mother Base 33% and 15% brighter in a gap in one run and 23% darker in rain under a shadow in another; on the hill about a fifth darker under a shadow.
- **The ambient light against the bake.** The median pixel is within 3% at clear noon at the Mother Base containers and on the hill, and within 6% on the hill at dusk and at night (read before the light summed the fog at the fog's exposure, which raises it at night; next point). Shade at dusk on the hill is warm (red over green 1.8, the bake's 1.1). Under the African canopy the frame is a fifth darker at noon.
- **The light and the view's exposure (2026-12-12).** On an Afghanistan hill with the world frozen, read from a dark room and from the yard outside. The fog's exposure was 2^-14 at 12:00 in clear, cloudy and rainy weather and at 07:00 in clear and cloudy weather, and 2^-8.2 to 2^-9.2 at 02:00 in all three, as the weather files' table gives for each view's exposure. The light on an upward surface agreed between the two views within 1.5% in all eight states; the drawn map's differed by 3 to 5% at clear noon, 1.8 to 2.2 times at a cloudy or rainy noon and 1.2 to 1.5 times at night. Against the game's sky light the light is 0.95 at a cloudy noon (the drawn map's was 0.85 in the yard and 0.4 in the room), 1.02 to 1.07 at a cloudy 07:00, 0.68 in rain at noon, and at 02:00 1.2 to 1.6 in clear weather, 2 in rain and 4.7 in cloudy weather. Frames against the build before: outdoors within 1% at noon in every weather (the exposure adapts) and 22% brighter at a cloudy 07:00; the room 37% brighter at a cloudy or rainy noon, and at 02:00, where its exposure sits at the limit, 2.4 times brighter in clear weather and 3.5 times in rain. At the Mother Base containers the frame was 9% brighter at a cloudy and a rainy noon. In fog weather the map was not filled and the frame did not change. With the fog's direct share at the fog's exposure as well (same day): at 06:10 and 18:10 in clear weather, where the weather files' table moves between its day and night rows (the fog's exposure was 2^-11.2 to 2^-11.9 at the two views), the light agreed between the views within 0.1% and was 2.8, 1.9 to 2.0 and 1.4 to 1.6 times the game's sky light in red, green and blue; at a cloudy noon it agreed within 0.6% in two runs and was 0.91 to 0.97 of the game's. In a sandstorm the map was not filled either.
- **The map's lower half.** With the ground in place of the repeated horizon, reflections at Mother Base changed by under 4% at the 1st and 99th percentiles, at sunrise and in rain.
- **The discs.** At Mother Base they are gone in cloudy weather and rain as the game's sprite is, fade through a weather change without a halo, and the moon shows its markings.
- **Fog on Vanilla.** Started with Fog on Vanilla, the map along the view is within 1% of the sky at clear noon, rain and sun draw without errors, and switching Fog while playing in rain recovers. With Fog switched to Vanilla during play at a cloudy noon (2026-12-12), the light agreed between a dark room and the yard outside within 5%, where the drawn map's differed 3.4 to 3.9 times; the far slice follows the view, so it is not the same from every view as with Fog on Enhanced.
- **The ACC.** The sky draws through the window, and the cabin matches Vanilla's (the map is not filled there).
- **Cost.** At Mother Base in rain and in sun, the map's fill against an empty shader in its place differed by about half a percent of the frame's GPU time, at the edge of what the measurement resolves.

Not checked: the light's fog exposure in Africa, the sortie menu, a sandstorm and fog weather with the final build, Africa in cloudy weather and rain, and how fast overcast light moves with the clouds in play.
