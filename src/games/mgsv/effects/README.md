# Effects

The game draws its particles, splashes and raindrops after the deferred lighting, so the mod's lighting passes do not reach them: each shader works out its finished color. This guide covers what the mod changes there: the light of fire, what splashes and raindrops mirror, and the daylight and shadows on smoke and dust. Other unlit particles, screen-space effects and the HUD keep the game's look.

## Constraints

- **What burns is one list**, in `engine/particle_materials.hpp`. Add a missed flame or an exception there, not as a condition in a shader.
- **A flame's light is a real fire's.** It follows from the sources cited in `fire.hlsli` and the flames' authored sizes. Do not tune it to one scene, and do not take it from the brightness the game gives a flame, which is a brightness on the screen. Photographs are no reference for it either, since they show a fire after exposure and film.
- **Particles take the light that the ground around them gets**: the ambient light and the sun as the mod's sky changes them, under the fog's sun visibility. Each exception is named [below](#smoke-and-dust) with its reason.

## Settings

| Control | Key | Values | Default |
|---|---|---|---|
| Fire | `FxFireMode` | Vanilla, Enhanced | Enhanced |

Fire is under Effects and needs the RenoDX tone mapper; without it the control is disabled and the tooltip says why. The rest has no control of its own: daylight and what liquids mirror follow Global Illumination and Sky, and the shadows on smoke and dust follow Fog.

## Files

| File | Contents |
|---|---|
| `fire.hlsli` | The light of flames, embers and char with the source of each number, and the limit on the blue of warm particles |
| `fire.hpp` | Gives the self-lit particles the copy of the scene they blend with |
| `liquids.hpp` | The liquid shaders' hashes, and what their draws get |
| `particles/emissive_particle.hlsli` | Particles that give off light, one source for nine shaders |
| `particles/lit_particle.hlsli` | Smoke, dust, spray and lit trails |
| `particles/liquid.hlsli` | Splashes, spray, blood and shards of glass |
| `particles/Primitive_TppFxRain_Boost_*` | Streaks of raindrops near the camera |
| `particles/Primitive_TppFxSmoke_Sandstorm_*`, `Primitive_TppSandWind_*` | A sandstorm's sheets of dust, and blown sand |
| `particles/particle.hlsli` | What the lit and self-lit particles share |
| `TppFireLights_*` | Scorch marks and glowing char around a fire |
| `wormhole.hlsli` | Surfaces that vanish into a wormhole, ported only to leave the game's tone curve out |

The copy of the scene and the blend over it, which clouds and glass use too, are in `rendering/scene_copy.hpp` and `rendering/linear_light_blend.hlsli`.

## Fire

Every flame, fireball, ember and scorch mark gives off the light of real fire, in cd/m² times the scene's exposure.

- **Light.** Flames are soot at up to 1650 K; embers, glowing debris and scorch marks are wood embers at up to 1070 °C.
- **Opacity.** Fire drawn over the scene keeps its authored opacity, and its dark parts are cooler. Flames added to the scene have none: their textures are pictures of light, and soot gives off as much as it hides, so the brightest texels hide as much as soot of the flame's authored depth, and darker ones less in proportion.
- **Blending.** The scene is copied before the view's first self-lit particle, and each sprite computes the color and alpha that give the right mix over it in linear light. The game's blend of encoded values would pass 3% of the light behind a flame that should pass 45%.
- **What burns.** The list comes from all 1,202 of the game's effects: everything drawn with one of 28 textures, and three more for embers, one of which also draws hot metal that its tint tells apart. The exceptions are named in it: muzzle flashes, bullet hits, sparks and spent explosion smoke. Smoke that only glows faintly, flames that are not a fire's color, cigarettes and the skin of the Man on Fire keep the game's light.
- **Around a fire**, the game draws newborn smoke, halos, a flash and dust. They keep their brightness, but light from a fire cannot have more blue than a black body with the same green to red, so no warm self-lit particle does. That removes a pink tint that the game's clipping hid.

## Smoke and dust

- **Daylight.** With Sky and Global Illumination on Enhanced the ambient pair and the sun change as they do on the ground, where the engine hands them to its draws ([sky](../atmosphere/sky/README.md#what-reads-the-map)). Every effect follows without a port.
- **Shadows.** With Fog on Enhanced, lit particles take the fog's sun visibility instead of the game's shadow maps ([fog](../atmosphere/fog/README.md#lamps-particles-and-painted-shafts), which also names the exceptions).

## Splashes and raindrops

The game adds one gray cube map to them, the same in every place and weather, so they glow at night. With Global Illumination and Sky on Enhanced they take today's light:

- **Splashes, spray and blood** mirror the sky environment map by water's reflectance, 2% head on, on their backs as on their fronts, and by how open the sky is there, as [glass](../lighting/forward/README.md) does. The sun, under the clouds' shadow, and the lamps are mirrored the same way, and what is mirrored no longer passes through.
- **Shards of glass** are drawn by the same shaders and told apart by two textures (`engine/particle_materials.hpp`). They mirror what both sides of a pane do, about 8% head on. The light probe at a window belongs to the dark room behind it, so the sky a shard mirrors is as open as the probe says, or as the share of three points 3, 6 and 12 m along the mirrored ray that the sun's or moon's shadow map leaves lit, whichever is more.
- **Raindrops near the camera** are streaks, a drop smeared over a frame. A drop lets light through from the half of the world behind it, so a streak shows wide-angle sky and overhead skylight (Garg and Nayar, 2006) plus the scene's local lamps, for the roughly 2% of a 60th of a second that a 2 mm drop covers a point (Gunn and Kinzer, 1949). How a drop spreads a lamp's light is fitted to rays traced through a sphere of water. On Enhanced, raindrops drop the game's constant diffuse floor and duplicate lamp specular so night rain is not lit flatly and lamps are not counted twice, keeping only the camera's electric spark on the base sprite. When temporal reconstruction (DLSS, FSR, XeSS, or Analytical TAA) is active, the streaks render exposed sRGB-encoded additive rain matching `DrawParticle` into a direct-shared `RGBA16F` overlay (`rendering/rain_layer.hpp`) with hardware depth testing and native shelter occlusion (`inInterruptTexture`), read the fog's binned local lights and copied spot-shadow atlas/records when Fog is Enhanced (falling back to the gathered light list or the draw's three point lights), and composite after `srgb::Encode` (and decoded into `scene_pyramid` so bright backlit streaks participate in FFT bloom) while temporal history stays rain-free.

## Decisions

- **Physical light, not a gain on the game's.** The game sets a flame's brightness on the screen, which at night is tens of times too dim and says nothing about the fire: in the dark, the same flame has 1 on a torch and 60 on a drum. It only helps to tell what is burning.
- **How the temperatures hold up.** Two measurements that were not used to choose them come out close: the game's fireball radiates 330 kW/m², against 340 to 370 for real ones, and a candle's 16,000 cd/m² and 1850 K follow from soot at 1740 K.
- **A limit at EV 9**, which photographers use for burning buildings, because the game's exposure does not react to flames. Without it the burning hospital turns white.
- **Fire on burning characters is included.** Its colors relied on SDR clipping and looked dim and pink next to the new flames.
- **Embers only add light.** A real one reflects daylight too, which these shaders do not know, and an ember that covers turned dark by day.
- **A flame's texture is not its amount of soot.** Read that way, a fading fireball stayed solid until it was gone.
- **No separate layer for flames.** Overlapping sprites still mix on encoded values, which only matters in thick flames far above white. The game draws flames and smoke in turns, so a layer would have to be merged at each.
- **The daylight on particles needs no factor.** Half of the 619 lit materials take all of the ambient light and a quarter of the sun, which is what a white particle that scatters evenly gives back.
- **No sun and lamps seen through a splash.** Its sprites are sheets of water, not drops, and turned into white cutouts.
- **Rain composites in a post-reconstruction exposed sRGB-encoded overlay instead of a DLSS bias hint.** `kBufferTypeBiasCurrentColorHint` (`R8_UNORM`) was tested on DLSS Preset M and dropped because even bright vanilla streaks retained only ~26–46% of peak excess and smeared diagonally. Rendering `Primitive_TppFxRain_Boost` directly into a shared `RGBA16F` layer and adding `GammaCorrection(L_exposed) * (a * fade)` after `srgb::Encode` matches MGSV's `DrawParticle` additive blend so upscaling ON and OFF have identical rain opacity, while multiplying by `CUSTOM_POST_SCENE_EXPOSURE_SCALE` before `GammaCorrection` avoids crushing night rain into the `1/256` sRGB linear toe.

## Limits

- **Flare-bomb discs.** A dark disc stays under each character while a flare bomb burns (`TppHumanEffectObject2::UpdateFootShadow`), until the flare's light gets a real shadow.
- Candles, and story fires after the prologue, have not been seen in the game yet.

## Checking a change

- **Fire:** look at a torch by day, where the game's flame and ours give off about as much light, and at fires of other colors, which keep the game's look. After a change to the list, count what it matches in the game's effects, and paint the matched draws one color in the game.
- **Smoke and splashes:** compare with the ground beside them, at noon, under clouds and at night, with the world paused.
