# Materials

How the game stores a surface, how the mod reads it, and the BRDF the enhanced lighting uses. The code here records the true color of materials that bake a cube map into their albedo, decodes a pixel into one material record, and wets surfaces in rain. The sun's and lamps' light keeps the game's lighting model, and glass and water have ports of their own.

## Constraints

- **One decode.** Every enhanced pass reads a surface through `material_record.hlsli`. Do not interpret the channels anew in a pass.
- **Material values stay the game's.** No material is given another color, reflectance or class because of how it looks. That needs a list of what uses the material first.
- **Read the final G-buffer.** Material shaders, dirt, decals and rain have already changed it. Sampling the source textures again discards that, and applying it twice is as wrong.
- **A field means what its writer put there.** Channel uses differ between shader families, and nothing tells metals from paint but the palette. Do not infer a class or an index of refraction from brightness.
- **Lit color is not material data.** The game's environment light, floor reflections and wet cube are already shaded and cannot be turned back into incoming light.
- **Report a missing shader variant** instead of guessing its layout.

## From asset to pixel

1. **Technique.** Models bring parameters and textures, and the CPU picks the shader technique, including those with a baked reflection. Terrain brings its own selection, weight and packed textures. The palette is a texture of 256 materials.
2. **Constants.** Parameters are packed into pixel b4 for that technique only; an offset in b4 has no meaning elsewhere.
3. **Material shader.** SRM textures, artist constants, layers and dirt give three G-buffer outputs. Some shaders also add a local cube map to albedo.
4. **Cube materials.** The 59 ports in `native/` keep their outputs and also write a record with the color before the cube, lamp cover, material and depth. Only material capture enables these ports. Two [skin coverage passes](../reconstruction/README.md#skin-coverage) reuse the standard material code and write just the game's three targets.
5. **The material record.** Linear albedo without a cube (with a flag where that is unknown), view normal, the game's material values and the material ID. `LoadSpecularMaterial` adds reflectance, GGX roughness and the reflection multiplier from the palette.

**When a cube record counts.** It belongs to the visible surface when its depth matches exactly, or, for a draw without depth, when all three stored values do. If the albedo still matches within one step it gives the cube-free color. If a decal changed the albedo afterwards, the cube's share is unknown and the pixel keeps the game's reflection. Without a record the albedo needs no correction. The two rain ports carry records over to the wet values, reading copies because the draw writes the originals.

**Covers.** A lamp or reflector with a colored cover (six ports) is one surface to the game, whose palette entry is the reflector's metal. Where the cover is opaque it reflects like plastic, and where it is clear the metal is tinted by it.

The ports follow the game's embedded source: `native/material_steps.hlsli` has the steps of its material graphs, `native/blin.hlsli` chains them into the standard material (55 shaders) and `native/metallic_bacteria.hlsli` into the archaea's (three); the burning material is one file. `material_capture.hlsli` writes the record.

## Packed fields

RGBA as a shader sees them; BGRA readback differs. Material and palette are data without sRGB. Albedo is read through its sRGB view.

| Input | Meaning | Use |
|---|---|---|
| Material R | Final roughness, after wetness and decals | First roughness input |
| Material G | Specular multiplier; some shaders bake a view-dependent factor into it | Applied once, apart from F0 |
| Material B | Palette index, which the engine calls `MaterialID` | Nearest of 256 entries |
| Material A | Translucency or a material's own value | Kept for the game's lighting; not metalness or transmission |
| Normal RGB | `(Nx/2+1/2, Ny/2+1/2, sqrt(Nz/2+1/2))` in view space | Decoded |
| Normal A | `CalcedReflectionTh`, often from SRM B | Not a second roughness; not used |
| Palette row 0 RGB, A | `SPECULER_COLOR`; `TANSLUCENT` | Tint times F0; the game's wrapped diffuse |
| Palette row 1 R | `F0` | Reflectance at normal incidence |
| Palette row 1 G, B | `Roughness_Threshold`, `ReflectionDependDiffuse` | Used only by cube materials, in their baking; no deferred light reads them |
| Palette row 1 A | `ANISO_ROUGHNESS` | Second roughness input; it must not be ignored |
| `g_lut1` | 64x64 Fresnel table, Schlick within one step | The game's lights; ours evaluate Schlick |
| `g_lut2` | 64x16x16 highlight table over `(NoH², roughness², aniso roughness²)` | The game's lights |

- **Foliage** is index 43: every grass, bush and tree-leaf pixel at the Afghanistan hillside and nothing else.
- **Skin** is 10 and 110: the diffuse copy marks them in its alpha, and the scatter passes blur only those pixels.
- **Hair** has no marker. Its two shaders write a highlight for the current view and light into Material G, so its reflection rate holds only from the camera, and a ray that hits hair must know it from the mesh.

### Shader families

| G-buffer writers | What matters |
|---|---|
| Ordinary, layered, dirty, reflector | Layer blends, an optional cube, dirt that changes roughness and color |
| Terrain | Selection and weight textures; read only the blended result |
| Skin and eyes | Tint by incidence; scattering comes later |
| Foliage, waves, translucent | Alpha tests; opaque depth says nothing about transmission through a leaf |
| Metallic archaea | A color of their own by incidence; not a mask for metal |
| Hair | A highlight baked into Material G |
| Cloth | No separate sheen can be recovered |
| Decals | Change albedo, normal and material without depth, or only some of them |

## The game's lighting model

**Highlights** of the sun and lamps: Fresnel from `g_lut1`, the lobe from `g_lut2`, times the multiplier, tint, light, shadow and `saturate(4 * NoL)`. The table is close to `p = 2^(12 - 11*r)`, `q = 2^(12 - 11*max(r, a))`, `((sqrt(p*q) + 2) / 8) * NoH^q`, with `r` the material's roughness and `a` the palette's. Its extra gain where `a > r` is not reflectance. Despite the name, there is no direction in it, so it cannot give an anisotropic lobe.

**Diffuse** has its own wrapped term with translucency.

**Environment light** reads a directional atlas with fades and gains, and cube materials and rain add theirs on top. Spherical harmonics give only diffuse light.

## The enhanced BRDF

- **Roughness.** `r = max(material.R, palette_row_1.A)`, `q = 2^(12 - 11*r)`, `r_ggx = (2 / (q + 2))^(1/4)`, with `alpha = r_ggx²`. This matches the peak of the game's lobe with a GGX lobe. It keeps the authored width, and leaves the table's gain out.
- **Reflectance.** `F0 = saturate(palette_tint * palette_F0)` per color, with Schlick to white at grazing angles. Zero means no interface: a valid black reflection, not missing data.
- **Lobe.** GGX with height-correlated Smith masking. The light one bounce loses inside the microsurface is given back by scaling the lobe (Turquin 2019).
- **Response to even light.** `GetSpecularResponse` ([brdf.hlsli](brdf.hlsli)) samples a shared `64×64` `R16G16_UNORM` directional-albedo LUT (`brdf_lut.hpp`, indexed by `(sqrt(NoV), roughness)`) integrated for the height-correlated Smith-GGX model, used by the trace, resolve and composition.
- **Diffuse under it.** Diffuse light keeps one less what the interface reflects (OpenPBR's albedo scaling), so under even light a white surface returns what it receives ([specular_composition.hlsli](../lighting/compose/specular_composition.hlsli)).

The sun's and lamps' highlights keep the game's lobe and gain, so energy is conserved for the environment, not for them. The bounce-light search takes a surface as albedo times its light, which stands for both lobes.

## Wet surfaces

The game's rain draws (`TppRainFilterGBufferMaterial`, `0x2C230875` and `0xC3538951`) rewrite the view's roughness and albedo from ratios the CPU sets as rain starts, and the first reads the map of rain shelters. With Global Illumination on Enhanced both run the model in `rain_surface.hlsli`, which takes from the game when and where it is wet:

- **Darkening.** A porous material takes up water, and the film over it sends 0.475 of the light coming out back down (Lekner and Dorf 1988), so it looks darker and more saturated. Porosity comes from the dry roughness (Lagarde 2013). Materials with a reflectance of 0.09 or more, which are metal and its paint, take up none, and neither do skin and leaves.
- **Film.** Roughness follows the game's rule, but gloss (1 minus roughness) grows at most 2.5 times.
- **Reflection.** The rain composition (`DR_TonemapRainFilter`) adds the sky the surface mirrors ([reflections](../lighting/reflections/README.md#the-environment)).

The game fades wetness out in the last 3 to 5 meters before the camera; the model does not. A replayed list keeps the port after the mode is turned off, so the port reads the mode when it runs.

## Decisions

- **Physical wetness instead of the game's.** Its data smooths every rough material by one ratio, darkens nothing, and reflects one cube at a fixed brightness that glows at night. That is a stand-in for a wet look, not an authored one.
- **The gloss limit.** Sand has a roughness of 1, and the game's rule alone made Afghanistan's flats mirror the sky.
- **Wetness has no control of its own.** It feeds the reflections, which Global Illumination owns.
- **Matching the lobe's peak.** Matching half-width or median angle is as valid; none recovers a real surface from artist values. GGX's longer tails stay.
- **Turquin's scaled lobe, not Kulla/Conty.** The latter is reciprocal but returns the light as a diffuse lobe, further from simulated surfaces.
- **The game's highlights stay for direct light.** Changing them means changing every light's diffuse and specular share, transmission and special classes together.
- **No metalness is derived.** The game has a specular-color workflow, and guessing a class per material would reauthor it.

## What is missing

A true hair model needs strand direction and absorption. Leaf transmission, skin, layered water and cloth sheen need explicit data too, not guesses from palette IDs. When their writers are established, add material class, tangent, sidedness and transmission to the one record, so that raster, ray-traced and path-traced lighting share it with one BSDF ([design](../docs/DESIGN.md)).

## Where the engine does it

Retail addresses, image base `0x140000000`; the names are from the development executable, matched by code.

| Function | Role |
|---|---|
| `0x140200200`, `0x140297D30` | `SetMaterialTexture`: selects and loads the palette |
| `0x140297C00`, `0x140297BD0` | Load and expose the separate 8 KiB CPU material table |
| `0x140269990` | Picks a baked-reflection technique from that table; it does not replace the GPU palette |
| `0x140268A00`, `0x140268B90` | `ShaderTechnique::BuildPackedParameter` |
| `0x14027A1C0`, `0x14027B020` | Update and return packed parameters |
| `0x14026C750`, `0x1402D7920` | Set up a model's material and bind it |
| `0x1402853C0`, `0x1402DB910` | Terrain textures and materials |
| `0x140728180` | Picks the rain technique and binds the wetness |

The material and palette mechanics are documented in [notes/materials-and-gbuffer.md](../notes/materials-and-gbuffer.md) and [notes/shaders-and-embedded-source.md](../notes/shaders-and-embedded-source.md); raw shader inventories, lookup tables, and working dumps stay local under the ignored `build/analysis/` folders. Refresh the inventory when new dumps appear.

## Checking a change

Check packing and conversion against the game's inputs before judging a picture: both roughness inputs separately, colored and zero F0, invalid inputs, and cube materials under rain and decals. Test the BRDF by itself under constant light, at grazing views and at sharp and rough limits. Then compare in the game. A denoiser cannot repair a wrong material.

## References

- [Walter et al., Microfacet Models for Refraction through Rough Surfaces (2007)](https://www.cs.cornell.edu/~srm/publications/EGSR07-btdf.pdf): normalized microfacet distributions and their different shapes; GGX and Phong do not have an exact one-parameter correspondence.
- [Turquin, Practical multiple scattering compensation for microfacet models (2019)](https://blog.selfshadow.com/publications/turquin/ms_comp_final.pdf): the scaled lobe.
- [OpenPBR Surface specification](https://academysoftwarefoundation.github.io/OpenPBR/): albedo scaling between a layer and what lies under it.
