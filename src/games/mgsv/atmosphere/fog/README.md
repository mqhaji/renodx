# Fog

The game keeps its fog in one image, the fog volume: 128 depth slices as a 32 x 4 grid of tiles, with the light scattered toward the camera in RGB and the transmittance in alpha. One draw fills it at the start of each view, and about 170 shaders read it. Its fog glows the same in shade and in sun.

With **Fog** on Enhanced the volume has finer cells and the main view's is filled again: the sun's and moon's light reaches the fog only where nothing shades it, lamps light it, it thins with height, and thick fog drifts unevenly. Lit particles take the same shadows. Vanilla keeps the game's fill.

## Constraints

- **The fog's parameters stay the game's, except where its model is not physically accurate.**
  - *Kept:* its amount per weather and time, its curve over distance, its colors for the Vanilla-sky fallback, and its lobe sharpness.
  - *Corrected:* shadows, lamps, height falloff, unevenness, the clamp on stored light, and—while Sky is Enhanced with published tables—the unified physical medium lit by the physical sky tables and direct sun/moon beam (`atmosphere/medium.hlsli`).
  - *Left although not physical,* because it preserves each weather's authored visibility range: optical depth that grows as a power of distance below 1.
- **Without the added parts it equals the game's fog.** With Fog Height Falloff, Fog Unevenness and Local Lights in Fog at 0 it is the game's wherever the sun reaches every cell, apart from the light the game's clamp cuts. Keep that equality.
- **A shadow takes the sun's direct share only**, not all of the fog's sun light ([why](#the-suns-direct-share)).
- **Only visibility and lamp light are carried over time.** The rest is computed fresh, so a change of weather does not trail.

## Settings

| Control | Key | Default | Effect |
|---|---|---|---|
| Fog | `AtmosphereFogMode` | Enhanced | The cells' size follows the setting at startup; a red note asks for a restart after a change |
| Fog Shadow Strength | `AtmosphereFogShadowStrength` | 100% | How much of the sun's direct share a shadow takes |
| Fog Height Falloff | `AtmosphereFogHeightFalloff` | 100% | 0% is the game's even fog |
| Fog Unevenness | `AtmosphereFogUnevenness` | 100% | 0% is the game's even fog |
| Local Lights in Fog | `AtmosphereFogLocalLights` | 100% | Needs Shadows on Enhanced, which gathers the lights |
| Fog Terrain Shadows | `AtmosphereFogTerrainShadows` | On | The terrain's shadow in the fog |
| Fog Debug View | `AtmosphereFogDebugView` | Off | Sun visibility, local lamps' light, or sky visibility |

All but the first are under Atmosphere (Advanced). Switching takes effect when the game next records its lists.

## The volume

- **Size.** `engine/render_targets.hpp` creates it at 7680 x 540 (240 x 135 cells a slice) instead of 512 x 256 (16 x 64). Shaders address tiles by fractions, so none needs a change; the fill's viewport is widened for the draw.
- **Slices.** Slice s lies at view depth `2^(s / 128 / k)`, with k in `m_fogParam[1].x`. RGB is stored divided by `m_fogParam[1].y`.
- **Reading.** One bilinear lookup shows the grid as fog moves across the screen. The mod's ports of readers use `FogVolumeSample` (`fog_read.hlsli`), a cubic B-spline over 4 x 4 cells in four lookups, and fall back to the game's lookup at the game's size. Shaders without a port keep the bilinear one.

## The fill

The passes run on D3D11 just before the first skin scatter (`0x6DAF0C4A`), when the sun's shadow maps are drawn and nothing has read the volume yet. Constants are copied on the GPU inside the game's draws, so a replayed list uses that frame's values.

| Input | Source |
|---|---|
| Fog constants, rain cover map | The fog draw (`VolFog_TppVolFog`, `0x99BEE81F`). A view filled by `Fog_DrawVolume` (`0xD76ECA29`), which has no fog material, keeps the game's fog |
| Shadow maps, cloud shadow, world shadow mask, cascades | The shadowed sun or moon draw |
| Terrain heights | A terrain draw of any view ([terrain.hpp](../../rendering/terrain.hpp)). A view build counts as having terrain only if it draws some |

1. **Terrain heights** (`fog_terrain_heights`): the ground at 256 x 256 points across the map, 32 units apart on the 8 km maps, kept for horizon sky visibility.
2. **Terrain shadow** (shared sweep in [terrain_shadows.hpp](../../lighting/shadows/terrain_shadows.hpp)): reuses the sweep Direct Shadows already recorded for the scene, or runs only its whole-map level when Shadows is Vanilla.
3. **Visibility** (`fog_visibility`): four points in each cell, moved every frame along low-discrepancy sequences, writing sun visibility (`x`), slab thickness (`y`), and sky visibility (`z`).
   - *Shadow maps* as the sun shaders read them, times the clouds' shadow. Around dawn and dusk the maps can belong to another body than the one the game lights the fog from, so they count in full only while the two directions are within 30 degrees, and not at all beyond 45.
   - *Terrain,* from the shared sweep's shadow top and distance to the casting ground (near level blended into the whole-map level when Shadows is Enhanced). A point above the shadow's top is lit; below, the shadow fades in over 8 units plus the sun's width at that distance.
   - *Sky visibility,* combining the rain cover shelter map (overhead plus a tight cone offset) and terrain horizon occlusion (`cos^2` of the maximum terrain elevation angle along each tap's jittered azimuth).
4. **History** (`fog_history`): one twentieth of each cell is new for sun visibility, sky visibility, and local lights. The old values are held within the range of this frame's estimates in the 27 cells around it, so a moving shadow does not trail.
5. **Integration** (`fog_volume`): from the camera outward, each slab adds its light, exactly for the game's curve of optical depth. While Sky is Enhanced and its tables and material are published, it evaluates the unified physical medium (`AtmospherePhysicalFogSource` in `atmosphere/medium.hlsli`): normalized Mie + Rayleigh + isotropic phase on the direct beam (`vis.x`), conservative scattering with a power-law Mie dust hue (`pow(mie_hue, 0.75 * density)`) driven continuously by optical visibility range from `fog_materials[0].x` and `fog_materials[1].w`, and slab ambient `(3/7) * sky_mean + 0.5 * lerp(ground_radiance, (3/7) * sky_mean, 0.65 * density)` (`vis.y`, capped near the camera by `fog_exposure / true_exposure`). With Sky on Vanilla or before tables exist, it falls back to the game's medium and direct share (`vis.x`).

### The sun's direct share

Light that a weather has already scattered arrives from the whole sky and reaches into shadows. A path-traced reference shows it: an object deep in thick fog throws no shaft, only a soft darkening, while one above shallow fog throws a nearly geometric shadow.

The game states how much direct sun a weather has: the sun's light on surfaces. So the share a shadow takes is that light, `pi` times the sun draw's color, over the sun strength in the fog's material, at most 1 (`FogDirectShare` in `fog_medium.hlsli`).

- **At the fog's exposure.** The engine exposes the fog apart from the scene (`GetExternalParameters`; the scene's is `Viewport::GetExposureParam`), so the same weather keeps its fog's brightness while surfaces follow the view. With the scene's exposure the share would grow as the view adapts to the dark.
- **One share for all colors**, taken where it is largest. In clear weather the light on surfaces turns red toward a low sun because the air scatters the rest out. That is the sky's light, which the fog has a term for.
- **Values:** 0.69 at a clear noon, 0.87 at 07:00, 0.48 at night, 0.30 at a cloudy noon, 0.07 in rain, 0.09 to 0.16 in fog. With Sky and Global Illumination on Enhanced a closed sky leaves no beam, and the share is about 0.
- It is 1 where the sun draw's light is not the fog's.

### Height and unevenness

- **Height.** Density falls off as `exp(-height / 1200 units)` above the map's lowest ground, or the sea without terrain, where the game's density holds.
- **Unevenness.** Only dense fog varies: not at all where the game's fog turns opaque beyond 5,000 units, fully below 1,000. That is none on clear, cloudy and rainy days, a little in rain and fog at night, and full in daytime fog and sandstorms. The noise has banks (a texel per 6 units) and wisps (1.5 units) that drift at their own pace. At 100% the density runs from almost none to twice the game's, around the same mean.

### Lamps

The game's fog knows only the sun and the sky. Enhanced adds the view's spot and point lights, scattered by the fog's three terms with nothing added. Their light at a point is what the light shaders put on a surface facing the lamp there, less what the fog takes on the way.

- **The lights** are the ones [Enhanced shadows](../../lighting/shadows/README.md#many-lights-at-once) gather, with their clipping boxes, so a lamp whose box ends at a wall lights no fog inside.
- **Bins** (`fog_light_bins`). Mother Base at night draws about 500 lights. Each block of 8 x 8 cells by 4 slices keeps the 12 that light it most, and the weakest kept light fades as it nears the strongest one left out, so a block does not change at once.
- **Per cell** (`fog_local_lights`). The falloff is integrated in closed form along the cell's part of the view ray, and so is the scattering's angle. The cone, reach, shadow and box are tested at four points that move every frame, and the history blends the result.
- **Shadows** (`fog_spot_shadow`). The game renders all shadowed spotlights into one map, one after another. At each light's draw the map is copied, reduced to 512 x 512, into one of 16 tiles.
- **Reach** ends where the lamp's light on a surface would fall under 0.004 in exposed units.

### Particles and painted shafts

The game shadows the sun on 344 of its 619 lit particle materials, only as far as its maps reach, without the clouds, and with a hard edge across a flat sprite. The rest take the whole sun, so smoke in a building's shadow glows. The ports of all 23 lit particle and trail shaders ([lit_particle.hlsli](../../effects/particles/lit_particle.hlsli)) take the sun visibility of the fog at the particle instead (`fog_particle.hlsli`). Painted canopy light shafts (`Prim_Poly_Softblend_DL_VF`, `0x94C2F79B`, texture path hash `0x156a2f9f5bd8f512`) are marked in `engine/particle_materials.hpp` and dimmed by the fog's sun visibility and the sun beam share.

- They keep the visibility itself, not the direct share, because their sun is the surface's.
- A sandstorm's sheets of dust and blown sand keep the whole sun, which stands for the light inside the storm. `TppFxSmoke_Noise` and `TppHighSpeedDust` are untouched, since no effect was found that uses them. Unlit particles have no light to shadow.
- Without the image (Fog on Vanilla, other views, the first frames) the game's shader stays.

## Decisions

- **The fog's color and strength are not taken from the light surfaces get.** Built first and dropped: the sun on surfaces is about three times what the fog's material carries and the sky five to ten times, and the fog came out far brighter than the sky behind it.
- **The clamp is gone.** The game scales the light by a value per time of day and clamps it to 1, which flattened the glow of the haze at sunrise. The target is float, and no reader clamps.
- **The direct share.** Full shadows had a mean error of 0.31 of the fog's brightness past a tower in deep fog against the reference, and the share 0.07. The price is a ridge above shallow fog, where the full shadow is nearly right.
- **A share per color** counted the sky's light twice, and hills in front of a setting sun glowed teal.
- **Four moving points per lamp and cell.** With one ray through the middle, a beam's edge was drawn in whole cells and re-formed as squares when the camera moved; four fixed points left quarters. Sampling the falloff at points made a lamp's own cell up to three times too bright.
- **Fading the weakest light of a full bin.** Without it, 8 x 8 blocks appeared and vanished near floodlights.
- **The physical medium uses ground-level slab ambient, power-law optical-range dust albedo, and a shared header (`atmosphere/medium.hlsli`).** Offline path-traced comparison showed that placing the fog's full horizontal optical depth above ground-level sky and sun caused overcast collapse, and treating `VolumetricFogDrawer::UpdateMaterial`'s chromatic coefficients as albedo invented fake absorption. An earlier in-game pull toward directional `sky_dir` near the horizon blew out low-sun haze (`07:00` clear) and dragged rainy fog down to the dark CIE overcast horizon. Removing the `sky_dir` pull in favor of `(3/7) * sky_mean + 0.5 * lerp(ground_radiance, (3/7) * sky_mean, 0.65 * density)` uses the exact half-sphere solid-angle mean for cosine-weighted `SKY_VALUES_MEAN` (matching `DECK_AIR_LIGHT` in `sky_view.cs_6_8.hlsl`) while lifting the downward hemisphere toward scattered sky light in optically dense media so overcast fog stays balanced without darkening thick fog or sandstorms. Computing optical visibility range from `fog_materials[0].x` and `fog_materials[1].w` and applying a power-law Mie dust hue (`pow(mie_hue, 0.75 * density)`, matching `SkyTint`) avoids the pinkish sandstorm shift caused by linearly blending toward white, keeps warm Afghan fog and sandstorm tones, avoids low-sun blowout, and breaks circular shader includes between `sky/` and `fog/`.
- **Fog debug overlays undo post-scene exposure.** `Fog Debug View` (`Sun Shadows` and `Sky Visibility`) divides by `post_exposure_scale` from `PassConstants` so visibility `0..1` stays proportional to `0..0.3` in true exposed linear units without saturating when post-scene exposure is active.
- **Near-field indoor adaptation clamp on sky visibility.** Because the game's rain cover map is empty in dry weather, the physical medium caps `vis.y` with `min(vis.y, lerp(saturate(fog_exposure / true_exposure), 1, smoothstep(25, 100, depth)))` while leaving `source` at full scene exposure. A global `fog_exposure / true_exposure` scale fixed indoor haze too, but darkened outdoor fog, rain, dawn, and night because the engine pins `fog_exposure` to `2^-14` all day and roughly `2^-9` all night. Using `min` and fading back toward `1` over 25 to 100 units preserves outdoor horizons and avoids multiplying on top of rain cover masking.
- **No sharper shaft pass for opaque surfaces.** A per-pixel version, replicated from captures, changed 99% of pixels by at most 2%.
- **Finer cells instead of a new volume**, because every reader of the game's keeps working.

## Limits

- Shadow maps reach as far as the [cascades](../../draw_distance/README.md). Past them only the terrain shades the fog, not buildings, trees or distant mountains, and it is too coarse for an exact edge on the ground.
- With Shadows on Vanilla surfaces are lit from a higher sun than the fog, so haze can be in a hill's shadow while the valley floor is lit.
- A shaft is as sharp as a cell, 1/240 of the view's width. A pole's or a branch's shadow mostly disappears.
- Lights without a shadow map, point lights, and spotlights past the sixteenth light the fog on both sides of a wall unless their box ends at it. Projected masks are not applied. An occluder narrower than about 8 shadow-map texels can be missed.
- Some lights sit away from their fixture, such as a Mother Base floodlight's 0.35 units above its glass, and the glow with them. The game's painted light cones are still there.
- Where the player stands high, the fog is thinner than the game's: about 0.7 of it at 600 units in Afghanistan.
- The game's rain cover map is only populated during rain. In dry weather (`clear` and `fog`), indoor rooms and spaces under bridges report sky visibility of 1.0, so close-range indoor haze relies on the near-field `fog_exposure / true_exposure` clamp above instead of real geometry. In rain, the near-field clamp still trims slightly below rain cover's mask inside a room. Full dry-weather roof darkening needs a non-rain occlusion source or ray-traced sky visibility.
- The [environment map](../sky/README.md#the-environment-map) computes its far fog from the same physical medium (`atmosphere/medium.hlsli`), with the clouds' shadow only.
- Fog drifts while the game is paused.

## Checking a change

In the log, the volume is created with 240 x 135 cells a slice when Fog was Enhanced at startup, and the mod reports that it fills the main view's volume. With the probe, capture deferred composition's fog input (t12) on Vanilla and Enhanced at one camera, after a start on Enhanced so both have the same size. With Height Falloff, Unevenness and Local Lights at 0%, alpha must be identical, and RGB may differ only by what shadowed cells withhold and what the clamp cut.
