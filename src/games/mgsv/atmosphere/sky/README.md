# Sky

With **Atmosphere** (`AtmosphereMode`) on Enhanced (the default), the sky comes from a physical model of the air, the sun and moon are discs at their real brightness, and the [clouds](../clouds/README.md) are blended in linear light and cast shadows. The same sky, with its clouds and far fog, is kept in an environment map. With Global Illumination on Enhanced that map lights the ground, and reflections, water, glass and particles read it. Vanilla draws the game's sky; the cloud ports keep the game's light and sRGB-encoded blend.

The goal is one sky that lights everything the player sees, as light really behaves, and that still looks like the game's in every weather and at every hour.

## The problem

The game describes its sky three times: the sky it draws, the baked sky light on surfaces, and the fog. Each was authored apart. The baked light is about 1.9 times the drawn sky's at a clear noon and 3.5 times in rain, and the clouds are lit to fit the drawn sky. So no part can be replaced alone: under a new sky, ground lit by the bake and clouds lit for the old sky no longer fit the picture.

## Constraints

In this order. Where two conflict, the earlier one wins.

1. **The sky that is drawn lights everything.** The ground, shade, reflections, clouds, water, glass and particles take their sky light from it. Light that looks wrong on the ground is an error in the sky, its clouds or its fog, and is corrected there. The ground's light is never capped, scaled or fitted, and the game's ground light is not a target, since it comes from the bake.
2. **Clouds and fog make no light.** They pass on the sun's, the moon's and the sky's, or take it away. A closed sky lets no beam through, so it casts no shadows.
3. **It is still the game's sky.** The brightness of each weather against the others, most of the color of dawn, dusk and night, and the clouds' shapes are the game's. They go into the model; its results are not matched to the game's frame. A difference from the game is a fault only when it is wrong in itself.
4. **One rule for every weather, hour and region.** What tells them apart is read from the engine, so the sky needs no list of colors or levels.
5. **Nothing jumps.** The light moves evenly through a weather change, and stays the same when the camera turns or the view adapts to a dark place.

### What the engine sets

These are given, and much of the design works around them.

| Given | What follows from it |
|---|---|
| The exposure and the far fog are authored for the level of the game's sky | The sky is lit at that level, not at the physical one |
| The weather's sky colors were authored on air of three wavelengths without ozone | The tables are solved for that air too, to know what a color was meant to do before it is put on real air |
| The fog has an exposure apart from the scene's, and at night its files make it far brighter than anything that lights it | The light takes the fog at the fog's exposure, and at most the light the fog takes from the sky and the sun or moon |
| The files light clouds with ten times as much sky light on a cloudy night as at noon | Under a closed sky that light is at most the sky's behind them |
| The moon casts about 200 times a real one's light, and lamps and fires are the game's | Nights are bright by design, but a little too much sky light washes out lamps and dark rooms, so they show an error first |
| The weather's cloudiness and its sky color change side by side | A light that belongs to one must stay out of the other, or it shows halfway through a change |
| Without ray tracing nothing can look from a surface to the sky | How much sky a place sees comes from the game's light probes and the ambient occlusion |
| The game replays recorded command lists, and the frame should hold one D3D12 block | The tables run in that block, and the environment map in the cloud draw's list |

## Files

| File | Contents |
|---|---|
| `engine/sky_state.hpp` | The hooks that read the engine's sun, moon, weather and fog exposure, and change the light it hands out |
| `runtime.hpp`, `environment.hpp`, `state.hpp` | The table passes and the sky draw's bindings, the environment map's fill and its readers, and what both share |
| `game_light.hpp` | The game's sky light, kept from its draw |
| `atmosphere.hlsli` | The air, the tables' layout, and the game's lift, tint, far fog amount and beam rule |
| `sky_transmittance`, `sky_multiple_scattering`, `sky_view` (SM 6.8 compute shaders) | The three tables |
| `sky.hlsli`, `native/` | What the two sky ports draw, and the ports |
| `sky_change.cs_5_0.hlsl`, `sky_environment.cs_5_0.hlsl`, `sky_environment_prefilter.cs_5_0.hlsl` | The two maps and the environment map's GGX prefilter |
| `../settings.hpp` | The Sky and Fog controls |

## How it works

### The air

The model is Hillaire's 2020 sky ("A Scalable and Production Ready Sky and Atmosphere Rendering Technique") on the engine's planet, 6360 km in radius under 60 km of air. Its tables hold transmittance (256 x 64), multiple scattering (32 x 32, in closed form) and the sky around the camera (192 x 108), lit by the sun and by the moon opposite it. The haze's scattering is kept without its phase function, so the glow around the sun stays sharp at that size.

Two airs are solved:

- **Real air** is what is drawn: the Rayleigh scattering of Bruneton's 2017 reference, which the game uses too, 300 DU of ozone between 10 and 40 km up, and the engine's thin clear-weather haze in every weather, as in the game's sky. A weather's haze is its fog, which lies over the sky. Light is carried at 630, 560, 490 and 430 nm and turned into BT.709 by a matrix fitted to the same sky at 69 wavelengths.
- **The game's air** is the one its colors were authored on: 680, 550 and 440 nm taken as red, green and blue, without ozone. It gives the sky's color, the overcast deck's level and the discs' light.

The passes run on D3D12, and only when the engine's state changes. With Global Illumination on Enhanced they join the main block; otherwise the sky draw cuts a submission of its own.

### The sky's color

The weather multiplies its sky by a color (`SetSkyColor`), warm at a low sun and blue at night. The drawn sky takes three quarters of what that makes of the game's sky (`SkyTint`). Per channel, the sky is multiplied by the ratio of two means, the game's air under that color and real air, to the power 0.75, and then scaled to the brightness of the game's. The sky as a whole keeps the game's brightness and most of its color, while the differences across it, from the zenith to the sun, are real air's.

### The overcast deck

By the weather's cloudiness (0 in sunny weather, 1 in every other) the sky blends into the underside of a cloud layer 2 km up:

- **Level.** The game's rule for a cloudy sky, applied to the model with the game's air: every channel of the deck's light on level ground is the length of the clear sky's light color, at the sky level the weather sets. The game's own cloudy sky follows that rule within 7% at every sun height.
- **Spread.** The CIE overcast sky, `(1 + 2 * sine of the elevation) / 3` of the zenith's, which is within 5% of the light leaving a thick scattering layer (Chandrasekhar).
- **No beam passes.** The sun's and moon's light on surfaces falls with the cloudiness, down to 1/256 of the game's, and with it their shadows and the glow around the sun.
- **It passes that light on.** The deck gains what the sun or moon would have put on level ground, in the light's color but outside the weather's sky color. So the ground keeps most of the light the game gives each weather and loses the shadows.
- **In fog and sandstorms** the far fog covers the deck, and the ground is lit by the fog.

The engine's stored light stays whole. Its hooks (`SetCloudiness`, `SetSkyLightSunScale`, and the three functions of `DirectionalLightSource` that fill the shader parameters) hand the deferred pass and the forward draws a copy with the share. What needs the whole sun divides the share out again: the clouds, the rivers' authored cube maps, and a sandstorm's dust and blown sand. The share moves by at most a sixteenth per call, so switching a setting does not snap the light, and it stops at 1/256 because it moves by a factor.

### The sun and moon

Each is a disc that casts the body's lux through the game's air: the sun uses `0.286` degrees in radius (`0.0050 rad`, close to its true angular size) so its lux concentrates into a blinding solar core, while the moon keeps the game's sprite size (`0.93` degrees). The sun darkens toward its edge and uses a hue-preserving proportional FP16 clamp so low sunset reds do not clip faster than green; near-rim optical glare around the sun and other bright sources is produced in Block 2 by the shared [scene pyramid and bloom](../../postprocess/bloom/README.md) rather than painted in the sky shader. For the drawn sky, `SkyMieAureolePhase` uses a strictly energy-conserving two-lobe aerosol phase (`0.82 * HG(0.67) + 0.18 * HG(0.89)`), while the environment map and sky change map keep single-lobe `g = 0.67` so 128-ray SH ambient and cloud lighting remain alias-free. The moon shows the game's photo, always full, held to a fixed scene-referred level (`SKY_MOON_SCENE_LEVEL = 1.5`) independent of display peak brightness so `GammaControl` alone tone maps it to the display. Clouds keep the eighth-power beam rule (`SkyBeamShare(sprite.a)`) so closed overcast hides the sun; clear horizon fog uses Beer-Lambert transmission with a smooth cutoff below `0.25` (`passed * smoothstep(0.0, 0.25, passed)`) so low suns preserve true physical HDR contrast while dense fog still extinguishes them. The sky draw writes the discs' share of a pixel as a negative alpha, by which the cloud ports dim them.

### The environment map

`sky_environment.cs_5_0.hlsl` fills an octahedral map of the whole sphere (256 texels a side) in the scene's exposed light, and `sky_environment_prefilter.cs_5_0.hlsl` spherically GGX-prefilters mips `1..8` (with mip `8` integrated over the full sphere) instead of box-filtering across octahedral seams, each time the main view's cloud draw list runs, in the fog-only sky draw's list in fog and sandstorms, or in the painted cloud layers' list (`tpp3dfw_constant_sky`) when no generative cloud fill has run recently (such as the ACC).

- **Above the horizon** it holds the drawn sky with its lift, tint, far fog and generative clouds, without the discs, because surfaces take the sun and moon from their own light draws.
- **Far fog** is computed per direction from the unified physical medium (`AtmospherePhysicalFogSource` in `atmosphere/medium.hlsli`) in sixteen stretches, under the clouds' shadow, in the scene's exposed linear units with no separate fog exposure offset or `fog_volume` screen-edge fallback.
- **Below the horizon** is level ground of the mean color of the upward-facing surfaces in view, averaged over about 32 frames, lit by the map's sky and the game's sun or moon.
- **At Mother Base the light from below is the sea's**: 6% of the sky's light, and of the sun's 3% at noon to a quarter at 8 degrees up, shaded by the platforms above (half of the sky's light and 0.4 to all of the sun's gets under them). It applies below height 0, where the main decks lie, at once for surfaces facing down and over 4 units on walls.

**The light.** The same pass sums the map into nine spherical-harmonic coefficients, in the form of the game's sky light, using the physical far fog at full weight.

### The sky change map

The game lights its clouds for the sky it draws. A small map (32 texels a side, `sky_change.cs_5_0.hlsl`) holds, per direction and color, the drawn sky's light over the light of the sky the game would draw, between a quarter and four, before the far fog. The clouds' light is multiplied by it. Its alpha limits the clouds' flat ambient light under a closed sky to the brightness of the sky behind them. The sky draw fills it in its own list, before the clouds. A list that draws the game's sky leaves it empty, which leaves the clouds as in the game.

### What reads the map

| Reader | How |
|---|---|
| Ambient light, bounce light | The sky's part becomes the map's light, and the light probes' part is scaled by the change ([diffuse lighting](../../lighting/indirect/README.md#applying-it)) |
| Reflections | Rays that leave the screen read it as far as the sky is open over the surface ([reflections](../../lighting/reflections/README.md#the-environment)) |
| Particles, liquids, glass, rivers | The two ambient colors the game gives each object, from above and below, are multiplied by the change on a level surface facing that way (`ApproximatedLight::SetLightSearchResult`). The factors are read back and arrive a few frames late |
| [Glass](../../lighting/forward/README.md), [water](../../water/README.md), [liquids](../../effects/README.md#splashes-and-raindrops) | They mirror it (`sky_light.hlsli`) |

## Decisions

Each was compared in the game, most of them side by side with Vanilla. The [constraints](#constraints) they answer to are above.

### Kept from the game

- **The sky's level** (π x the body's lux x the weather's scale). The physical level is about 1.6 times lower at noon and 6 to 15 times lower at dusk, too dark for the exposure and the fog.
- **Three quarters of the weather's color.** A real twilight is orange only near the set sun and gray elsewhere, so without the color dawn and dusk looked worse than the game's. With all of it, over the game's air without ozone, the sky and the ground turned teal just after sunset. None, half, three quarters and all were compared.
- **The horizon lift.** An authored amount frames the sky in the ACC and the sortie and is about zero on the maps. It moves the sun too, in the ACC by about 20 degrees, so the sun in the window does not line up with the cabin's shadows.
- **The far fog over the sky**, so that the horizon meets the fogged terrain.
- **The weather's floor of blue sky light.** Without it twilight was too dark for the exposure. Scaling the sky by its brightness instead lost the blue.
- **The engine's haze.** Denser, measured hazes were tried (below).
- **The moon's sprite size and fade.** The moon keeps the game's sprite size (`0.93` degrees, about three and a half times the real moon), while the sun uses `0.286` degrees (close to its real angular radius) so its lux concentrates into a blinding solar core. Each disc casts its lux, so a larger one is dimmer per pixel.
- **The clouds' shapes, amount and drift.** A cloud layer with depth in the world was built and shelved for its look.
- **The amount of light in each weather**, which a closed sky now sends as sky light instead of a gray sun with shadows.

### Replaced

- **The baked sky table by the physical one**, because an environment map needs every direction.
- **The sprite by lit discs.** The game clamps its sprite to the level of a white surface, so at a low sun it is darker than the sky around it.
- **The sprite's blend by the beam rule.** With the game's share, a disc thousands of times brighter shines through clouds that look solid.
- **The baked sky light by the map's.** Shade takes the color and level of the sky that is drawn. The price is another look where the two disagreed: warm shade at dusk where the bake was blue, and a frame a fifth darker under the African canopy at noon.
- **The game's cloudy sky by a deck.** The game takes the color out of its clear sky, which leaves the horizon brightest. A real overcast is brightest overhead. Drawn as an open physical sky, cloudy weather came out bluer and darker than the game's.
- **The deck's light under Mother Base by the sea's.** The game lights the undersides warm orange, over dark water. The physical light is darker and bluer; it was preferred, since the game's look has no purpose there.

### Tried and dropped

- **Everything physical**, without the authored level, color and floor: gray at dawn and dusk, white around noon in Africa and at Mother Base, and out of step with the exposure and the fog.
- **The weather's color straight over real air.** Real air has about a third more red against the other two than the game's three channels, so the sky turned lavender and dusk pink.
- **Measured haze by region.** Noon in Africa and at Mother Base turned pale, and in Afghanistan the low sun drowned in a white glow. Measured dust at a low sun alone gave the sea its orange band at sunset, but turned the sky yellow over the sun and gray away from it.
- **Fitting the sky to the game's ambient light.** Night skies looked like twilight.
- **Limiting the ground's light in cloudy weather.** Turned down by the first constraint; half a clear sky's light also left dusk too dark. The cloudy nights that were too bright came from three errors in the sky, which were corrected there: the clouds' ambient light, the fog's light, and passed-on moonlight that took the clear sky's color during a change.
- **A deck that passes half of the light on its top.** Three times the game's light at noon and two thirds of it at a low sun, because the game sets a weather's sky apart from its sun.
- **A darker, more realistic overcast.** A real one puts a tenth to a quarter of a clear day's light on the ground, where ours has nearly half. That is the game's level; another would be ours.
- **The engine's cloudy haze** as the air under the deck brightened the sky by two fifths. A bright patch around the hidden sun would line up with nothing.
- **Leaving the passed-on light out of the clouds' change**, because the game lights its clouds with the moon already. It would take a fifth of the ground's light at a cloudy noon, where the level is right.
- **Scaling the engine's stored light** under a closed sky. It darkened a sandstorm's dust.
- **Reading the fog volume's edge** for directions off the screen. The ambient light in rain swung by a fifth as the camera turned.
- **Every shadow in the map's fog.** Only the clouds' is in; without it the map was 15 to 37% darker than the fog in view. The others change with the view.
- **Exact multiple scattering.** The closed form is 5 to 15% dim near the horizon by day and 20 to 50% at twilight. Tables of every order cost too much.
- **Real air for the discs.** Below about 2 degrees its sunlight has no blue left in BT.709, and the disc clipped to yellow-green.
- **A brightness cap on the discs.** The tone mapper comes later, so a cap only dims the sun. The moon alone is held to a fixed scene-referred level (`SKY_MOON_SCENE_LEVEL = 1.5`, independent of display peak brightness), or it would be a white disc without markings.
- **Moon phases.** The engine's moon is always opposite the sun, on a fixed date. A cycle would have to dim the moonlight, which changes how nights play.
- **A disc after reconstruction, and sun rays.** Depth of field, motion blur and clouds should treat the disc as scene. Rays belong to the bloom.
- **The environment map in the D3D12 block.** Its inputs are at hand in the cloud draw's list, and its cost was below what could be measured.

Most problems came from a part of the picture that still followed another sky, or a value authored for one. When the light looks wrong, find that part before changing any strength.

## Settings and fallbacks

**Atmosphere** (`AtmosphereMode`) unifies Sky, Clouds, and Fog; it needs D3D12 with Shader Model 6.8 and the engine entries of `engine/sky_state.hpp`. Without them, and until the first tables exist, the ports draw the game's sky. Switching to Vanilla clears the tables' flag, so lists the game replays fall back at once.

**Atmosphere Debug View** (`AtmosphereDebugView`), under Atmosphere (Advanced), uses mode `5` (`Sky Environment Map`) to draw the sky from the environment map, with the whole map in the corner. It should look like the sky without the discs; the clouds cover it. Modes `1`–`4` inspect fog and near-field volumetric shafts ([fog guide](../fog/README.md#settings)).

## Limits

**Where the light follows the sky**

- Only with Global Illumination on Enhanced. On Vanilla the ambient light is the bake, and the gray sun with its shadows stays under a closed sky.
- The map belongs to the main view and is filled with the generative clouds' draw, the fog-only sky's draw, or (when no generative cloud fill has run recently, such as the ACC) the painted cloud layers' draw.
- The painted cloud layers and the small cloud sprites are not in the map. An overcast sky is mostly those; its level comes from the deck and the fog.
- The sky change map knows the game's baked sky shader (`Sky_Draw_TppBaked`), the only one seen drawing the main view with clouds.

**How the light differs from the game's or from nature**

- Under a closed sky the deck is brighter overhead and darker toward the horizon than the game's at every sun height. Clouds stand out about twice as much overhead and a quarter to a third less at the horizon.
- Less light arrives than the deck takes off, since the clouds and the fog are in front of it: a cloudy noon's ground has 0.45 of a sunny one's (the game 0.56), and in fog and sandstorms about 0.7 of the game's.
- A cloudy night's ground gets about a clear night's light, moonlight included, where the game's gets 0.7 of it; rain, fog and sandstorms about a third.
- With Shadows on Vanilla the engine holds its light high at a low sun ([shadows](../../lighting/shadows/README.md#sun-movement)), so surfaces are lit from another height than the sky shows, and a closed sky passes on less.
- The deck is even, without patches; the game's clouds give the structure and move the light as they drift ([clouds](../clouds/README.md#the-shadow)).

**The map**

- Its ground is flat and of one color, a frame late, and shifts a little with the view. The visible sky repeats the horizon below itself, as the game's does.
- The sea's light goes by height alone, so undersides above the main decks that hang over water take the deck's light, and reflections under the horizon do too.
- The light counts the fog before the engine's exposure offset, and the frame draws it after, so at a low sun it holds more fog light than the sky in view shows.
- Stars are the game's models. Its 8 x 8 dither stays only without reconstruction, which would take a fixed pattern for detail.

## Checking a change

Compare two builds, or Vanilla and Enhanced, only at a frozen moment: a cloudy sky's light moves by up to a third with where its clouds are. Look at an Afghanistan hill, Mother Base, the African canopy, a dark room and the ACC, in every weather, at noon, a low sun, just after sunset and at night. What a healthy build shows:

- **The map** along the view is within about 3% of the sky with the clouds hidden, and turning the camera changes it by under 1%.
- **The light** is the same seen from a dark room and from the yard outside, within 2%.
- **A clear noon** is within 4% of Vanilla in the frame and in the ambient light.
- **A weather change**, forced over 30 to 120 seconds, moves sky and ground evenly, without a hump halfway.
- **Nights.** Lamps light the decks at Mother Base on a cloudy night, and trees stand dark against night fog. Dark rooms show an error first.

Not looked at so far: the sky change map in Africa, blown sand and the marsh under a closed sky, and a cutscene with a directional light of its own.
