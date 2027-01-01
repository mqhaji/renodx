# Fog

The game keeps its fog in one image, the fog volume: 128 depth slices as a 32 x 4 grid of tiles, with the light scattered toward the camera in RGB and the transmittance in alpha. One draw fills it at the start of each view, and about 170 shaders read it. Its fog glows the same in shade and in sun.

With **Atmosphere** (`AtmosphereMode`) on Enhanced, the mod runs a two-tier volumetric pipeline: a finer **Tier A** froxel volume (`7680 x 540`, `240 x 135 x 128`) with a tileable `128^3` `R8G8_UNORM` Perlin-Worley 3D noise field, ground/valley/sea/canopy mist, HG-Draine Mie phase, two-octave Wrenninge multi-scattering, optical self-shadowing, and restored direct volumetric sunlight in fog, broken clouds, and sandstorms; plus an optional **Tier B** half-resolution near-field raymarch (`0..min(140 m, 0.9 * far)`) filtered by a D3D12 Shader Model 6.8 spatio-temporal pass inside Block 1's existing submission. Lit particles take the same shadows, and Africa's 2D painted canopy shaft cards (`0x94C2F79B`) are suppressed when near-field shafts are active. Vanilla keeps the game's fill.

## Constraints

- **The fog's parameters stay the game's, except where its model is not physically accurate.**
  - *Kept:* its amount per weather and time, its curve over distance, its colors for the Vanilla-sky fallback, and its lobe sharpness.
  - *Corrected:* shadows, lamps, height falloff, low-lying mist, unevenness, optical self-shadowing, HG-Draine phase, two-octave multi-scattering, the clamp on stored light, restored volumetric sunlight under `cloudiness == 1.0` (fixing the `beam_share = 1/256` blackout in fog, broken clouds, and sandstorms), and the unified physical medium lit by the physical sky tables (`atmosphere/medium.hlsli`).
  - *Left although not physical,* because it preserves each weather's authored visibility range: optical depth that grows as a power of distance below 1.
- **No SDR/HDR branching or peak-nits scaling.** Atmosphere and fog compute scene-referred linear light identically regardless of output mode or display peak brightness.
- **Only visibility, lamp light, and near-field scattering are carried over time.** The rest is computed fresh, so a change of weather does not trail.

## Settings

| Control | Key | Default | Effect |
|---|---|---|---|
| Atmosphere | `AtmosphereMode` | Enhanced | Unifies Sky, Clouds, and Fog; switches the physical sky, clouds, and volumetric fog together |
| Fog Shadow Strength | `AtmosphereFogShadowStrength` | 100% | Scales direct sun/moon fog shadowing and sky visibility (`v_sky_terrain` and reprojected `sky_openness`) |
| Fog Height Falloff | `AtmosphereFogHeightFalloff` | 100% | 0% is the game's even fog |
| Ground / Valley Mist | `AtmosphereFogMistStrength` | 100% | Low-lying valley, sea, and humid canopy mist peaking at dawn, dusk, night, and cloudy weather |
| Fog Unevenness | `AtmosphereFogUnevenness` | 100% | 0% is the game's even fog |
| Local Lights in Fog | `AtmosphereFogLocalLights` | 100% | Needs Shadows on Enhanced, which gathers the lights |
| Fog Terrain Shadows | `AtmosphereFogTerrainShadows` | On | The terrain's shadow in the fog |
| Near-Field Volumetric Shafts | `AtmosphereFogNearField` | On | Half-res raymarch + Block 1 D3D12 SM 6.8 temporal filter (`0..140 m`); requires Global Illumination on Enhanced |
| Atmosphere Debug View | `AtmosphereDebugView` | Off | `1` Sun Shadows, `2` Local Lights, `3` Sky Visibility, `4` Near-Field Shafts, `5` Sky Environment Map |

All but the first are under Atmosphere (Advanced). Switching takes effect when the game next records its lists; disabling `AtmosphereFogNearField` or `AtmosphereMode` drains the D3D12 bridge before releasing near-field resources.

## Tier A: the froxel volume

- **Size.** `engine/render_targets.hpp` creates it at 7680 x 540 (240 x 135 cells a slice) instead of 512 x 256 (16 x 64). Shaders address tiles by fractions, so none needs a change; the fill's viewport is widened for the draw.
- **Slices.** Slice s lies at view depth `2^(s / 127 / k)`, with k in `m_fogParam[1].x`, matching `ReadVolumetricFog`. RGB is stored divided by `m_fogParam[1].y`.
- **Reading.** One bilinear lookup shows the grid as fog moves across the screen. The mod's ports of readers use `FogVolumeSample` (`fog_read.hlsli`), a cubic B-spline over 4 x 4 cells in four lookups, and fall back to the game's lookup at the game's size. Shaders without a port keep the bilinear one.

The Tier A passes run on D3D11 just before the first skin scatter (`0x6DAF0C4A`), when the sun's shadow maps are drawn and nothing has read the volume yet. Constants are copied on the GPU inside the game's draws, so a replayed list uses that frame's values.

| Input | Source |
|---|---|
| Fog constants, rain cover map | The fog draw (`VolFog_TppVolFog`, `0x99BEE81F`). A view filled by `Fog_DrawVolume` (`0xD76ECA29`), which has no fog material, keeps the game's fog |
| Shadow maps, cloud shadow, world shadow mask, cascades | The shadowed sun or moon draw |
| Terrain heights | A terrain draw of any view ([terrain.hpp](../../rendering/terrain.hpp)). A view build counts as having terrain only if it draws some |

1. **Noise initialization** (`fog_noise_init.cs_5_0.hlsl`, once at startup): generates a tileable `128^3` `R8G8_UNORM` 3D Perlin-Worley FBM volume (`R` banks, `G` wisps) with mipmaps via `GenerateMips`.
2. **Terrain heights** (`fog_terrain_heights`): the ground at 256 x 256 points across the map, 32 units apart on the 8 km maps, kept for valley concavity and horizon sky visibility.
3. **Terrain shadow** (shared sweep in [terrain_shadows.hpp](../../lighting/shadows/terrain_shadows.hpp)): reuses the sweep Direct Shadows already recorded for the scene, or runs only its whole-map level when Shadows is Vanilla.
4. **Visibility** (`fog_visibility`): four taps per cell jittered with the shared IS-FAST spatiotemporal blue-noise array (`t10`), writing sun visibility (`x`), dimensionless cell scalar optical depth in physical mode or optical thickness in legacy mode (`y`, global haze plus mist modulated by `128^3` noise), sky visibility (`z`), and exact 12-bit packed 3-tap sun-direction optical self-shadow transmittance plus mist optical-depth fraction (`w`, via `PackSelfAndMist`).
5. **History and integration** (`fog_volume`): blends each slice's sun visibility and sky visibility using a `3 x 3 x 3` variance-clamped adaptive temporal filter (`0.08..0.30`), blends local lights, writes the updated history, and integrates light slab by slab. While physical sky tables are published, it evaluates both `AtmospherePhysicalFogSource` and `AtmosphereWaterMistSource` (`atmosphere/medium.hlsli`) and blends them linearly by optical-depth share `mist_frac` inside a consistent scalar-transmittance RTE (`T_0 = exp(-tau)`, matching the single-alpha `RGBA16F` volume contract), using peak-matched CIE 1931 Rayleigh coefficients with analytic 4-band solar Rayleigh transmittance (300 DU ozone), HG-Draine Mie phase (`g_hg` capped at `0.84` to avoid froxel aliasing), and two-octave Wrenninge multi-scattering (`sunlit_ms`).

### Restored volumetric sunlight and ground mist

- **Volumetric beam restoration** (`AtmosphereVolumetricBeam` in `atmosphere/medium.hlsli`). Under `cloudiness == 1.0`, the sky system reduces surface sun light to `1/256` (`DECK_BEAM_SHARE`). In fog, broken clouds, and sandstorms, the volumetric passes divide out `beam_share` to restore physical direct scattering: broken clouds punch shafts through gaps via `CloudShadowRaw`, while fog and sandstorms attenuate the unwithheld beam by overhead boundary-layer optical depth (`lerp(0.22, 0.60, exp(-tau_overhead * 0.35))`).
- **Ground / valley mist** (`fog_density.hlsli`, `AtmosphereWaterMistSource` in `atmosphere/medium.hlsli`). Models liquid water-droplet mist (`omega = 1.0`, achromatic, `8 um` HG-Draine Mie phase for sunlight) as a separate species mixed by optical-depth fraction `mist_frac` (packed into `estimate.w` alongside `t_self` at 12 bits each so Tier A and Tier B agree, with mist multi-scatter scaled by `(1 - t_self) * sqrt(t_self)` so unshadowed mist matches single scattering and authored haze self-luminance `fog_materials[7].xyz` weighted by `(1 - mist_frac)` so water mist does not self-emit). Uses the engine's true sun vector (`fog_toward_sun` in `FogPass`, not the moon at night) for an asymmetric diurnal cycle that peaks pre-dawn/sunrise (`+x` east), burns off in dry afternoons (`-x` west), and rebuilds through nocturnal radiative cooling; references Mother Base's actual ocean surface (`y = -23.4 m`) with a shallow sea-spray layer (`H = 6.0..9.5 m`, partition-invariant vertical slab integral) clamped above sea level; differentiates humid tropical Africa (`location == 20`), arid Afghanistan (`location == 10`), and other terrain via regional scale heights and concavity (`4-tap ±160 m` heightmap ring); and gates off white water mist inside dust sandstorms via `AtmosphereMediumDustAlbedo` (`smoothstep(0.32, 0.48, min(omega))`: `noon-sandstorm = 0.301 -> 0`, `sunrise-foggy = 0.549 -> 1`, `noon-foggy = 0.591 -> 1`). Local lights in both Tier A and Tier B blend by `mist_frac` toward a fixed achromatic water-droplet phase (`0.85` closed-form slab-integrated forward lobe at `k = 0.78`, `0.15` isotropic, `0` Rayleigh), independent of weather or rain-shelter sharpness.

## Tier B: near-field volumetric shafts

To resolve crisp tree canopy shafts, building edges, and floodlight cones without copying MGSV's `8192 x 8192` cascade shadow atlas or `2048 x 2048` spot shadow atlas to D3D12, Tier B splits across the two APIs with **zero extra D3D11/D3D12 round trips**:

1. **D3D11 raymarch** (`fog_near_march.cs_5_0.hlsl`, `near_field.hpp`): half-resolution (`960 x 540` at 1080p render / 4K output), 28 exponential steps from `0.25 m` to `z_max = min(140.0, 0.9 * far)`. Reads the native `t0..t18` shadow maps, terrain sweeps, `128^3` noise, IS-FAST jitter, local light bins, and a checkerboard full-res reverse-Z depth sample (avoiding sky contamination across thin foreground edges). Integrates the same scalar-transmittance medium as Tier A using `FogMediumThickness` and sharp-peak HG-Draine (`g_hg <= 0.935`) plus two-octave multi-scattering (with different step partitioning, `0.25 m` start, and no terrain sky visibility term). Writes shared `RGBA16F` (`raw_inscatter`) and `RGBA32F` (`raw_depth`: `(t_end_z, reproj_ndc, reproj_z, 0)`, chosen for universal Tier-0 D3D11/D3D12 cross-API sharing).
2. **D3D12 SM 6.8 temporal filter** (`fog_near_temporal.cs_6_8.hlsl`): rides inside Block 1's existing D3D12 submission (`lighting/indirect/chain.hpp`). Reprojects using Block 1's `current_to_previous_clip` matrix and engine object velocity, rejects depth disocclusions, clamps to the `3 x 3` depth-weighted neighborhood variance, applies a `3 x 3` bilateral filter, and writes the shared half-res `RGBA16F` `resolved` target.
3. **Bilateral upsample and seamless far stitch** (`fog_read.hlsli`). Deferred composition (`lighting/compose/composition.hlsli`), the physical sky shader (`atmosphere/sky/sky.hlsli`), `Sky_Draw_TppNoSky` (`0x75B74D23`, `sky_draw.hlsli`, bound via `../sky/runtime.hpp`), and clouds (`ApplyCloudVolumetricFog` in `cloud_blend.hlsli`, bound via `../clouds/runtime.hpp` at `t22..t23`) all read `SampleNearFieldFog` (4-tap depth/sky-weighted bilateral upsample) and call `StitchNearAndFarFog` to combine `[0, z_max]` with Tier A's `[z_max, view_z]` segment, applying `SkyFogAmount` only to the far sky segment. Both `fog_visibility` and `fog_near_march` also run a shared `ScreenSpaceSunVisibility` safeguard (`fog_density.hlsli`) against the reverse-Z depth buffer to catch off-cascade mountain ridges and horizon leaks.

`near_field::Destroy()` and resize reallocation drain the D3D12 bridge outside `fog::state.mutex` before releasing shared or history resources, preventing in-flight GPU hangs when toggling `AtmosphereFogNearField` or `AtmosphereMode` live.

## Lamps, particles, and painted shafts

- **Lamps.** Enhanced adds the view's spot and point lights (`fog_light_bins`, `fog_local_lights`, `fog_spot_shadow` in 16 `512 x 512` tiles) with their clipping boxes, evaluated both per froxel and inside Tier B's near-field raymarch.
- **Lit particles.** Ports of the 23 lit particle and trail shaders ([lit_particle.hlsli](../../effects/particles/lit_particle.hlsli)) read the fog's sun visibility (`fog_particle.hlsli`).
- **Painted canopy shafts.** Africa's painted shaft cards (`Prim_Poly_Softblend_DL_VF`, `0x94C2F79B`, texture `0x156a2f9f5bd8f512`) are suppressed (`rgb = 0, a = 0`) when `CUSTOM_FOG_NEAR_FIELD_ACTIVE` is on, and otherwise dimmed by the fog's sun visibility and sun beam share.

## Measured GPU cost (RTX 5080, 1920x1080 render -> 3840x2160 output)

| Pass | API | Mother Base Night Rain | Afghanistan Clear Sunset |
|---|---|---|---|
| `fog_visibility` (Tier A) | D3D11 | 0.409 ms | 0.537 ms |
| `fog_volume` (Tier A) | D3D11 | 0.242 ms | 0.249 ms |
| `fog_local_lights` (Tier A) | D3D11 | 0.111 ms | 0.045 ms |
| `fog_near_march` (Tier B) | D3D11 | 0.593 ms | 0.689 ms |
| `near-field fog temporal` (Tier B) | D3D12 (Block 1) | 0.036 ms | 0.037 ms |
| **Tier B net added cost** | D3D11 + D3D12 | **0.628 ms** | **0.725 ms** |

Block 1 total D3D12 time moved from `1.788 ms` to `1.821 ms` (Mother Base rain) and `1.640 ms` to `1.675 ms` (Afghanistan sunset).

## Limits

- Past `z_max = 140 m`, shafts fall back to the `240 x 135` froxel grid, and beyond the [cascades](../../draw_distance/README.md) only the terrain shades the fog.
- Because `composition.hlsli` replaces `[0, z_max]` with the resolved near-field target when `AtmosphereFogNearField` is active, `AtmosphereDebugView` modes `1` (Sun Shadows), `2` (Local Lights), and `3` (Sky Visibility) only appear beyond `140 m` while near-field shafts are enabled; disable `AtmosphereFogNearField` to inspect those froxel overlays up close.
- The game's rain cover map is intentionally not used to mask `sky_vis` (only `FogLobeSharpness`), because MGSV's `TppRainFilterDepthCapture` swaps per-floor shelter planes across stair elevations and causes sudden popping. While Global Illumination is Enhanced, Tier A and Tier B mask near-field sky-scattered fog by reprojecting the previous frame's depth-tagged `sky_openness` (`R16G16B16A16_FLOAT`, RGB openness from MGSV's light probes and occlusion volumes, A linear view Z with `0` for sky or unmeasured pixels) using a `2 x 2` bilateral depth filter, fading endpoint confidence continuously to `1` over `50..100 m` and fading per-sample influence over `25..100 m`. Tier A evaluates `sky_openness` at each cell's pixel-matched center ray and center depth (falling back to depth-matched footprint corners on disocclusion) rather than `max_cell_z` (which still clamps per-tap depth `tap_depth`), so silhouettes never pair a corner depth with the center ray. Publication is strictly matched to fog's `previous_scene`, execution frame, cut generation, device generation, and render dimensions so skipped GI frames never leave stale openness active. Because openness is sampled at the ray's surface endpoint, looking *out* an open window from inside a foggy room reads the outdoor endpoint (`~1.0`) and does not mask indoor air directly in front of the opening.
- **Fog Shadow Strength** (`AtmosphereFogShadowStrength`) scales both direct sun/moon fog shadowing and the sky-visibility terms (`v_sky_terrain` and `sky_openness`).
- When `sky_openness` is unavailable (Vanilla Global Illumination, startup, camera cuts, or skipped GI frames), both Tier A and Tier B fall back to the near-field `fog_exposure / m_exposure.z` clamp (`25..100 m`) to keep indoor rooms from flooding with sky-lit fog.
- `AtmosphereFogNearField` requires **Global Illumination** on Enhanced because its D3D12 temporal filter runs inside Block 1.
- Fog drift now freezes while the game is paused (`pause_mask != 0`).

## Checking a change

In `ReShade.log`, confirm `MgsvFog: near-field shared targets ready (960x540)` and `MgsvFog: the mod fills the main view's fog volume.` with zero `MgsvFog:` or `MgsvD3D12Dred:` warnings/errors. Inspect `AtmosphereDebugView=4` (near-field shafts and lamp cones), `AtmosphereDebugView=5` (sky environment map), Near-Field ON vs OFF for stitch continuity at `140 m`, and camera-snap frames for temporal ghosting.
