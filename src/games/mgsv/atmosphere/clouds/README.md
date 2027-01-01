# Clouds

The game draws clouds in two forward draws after its sky. The **painted layers** (`tpp3dfw_constant_sky`) are four texture layers on a dome that follows the camera, most of what an overcast sky shows. The **generative clouds** (`tpp3dfw_generativeClouds`) are a nearer dome whose shader takes eight samples of two noise textures along the view ray and lights them with the sun or moon and a flat ambient term. Both are blended in encoded color, and neither casts a shadow.

The ports of both shaders always replace the game's. With **Sky** on Enhanced, both are blended in linear light in any `RGBA16F` view (using a 2-slot `scene_copy` cache), their light follows our [sky](../sky/README.md), and the generative clouds shade the world in the main view. Vanilla, and views without that scene copy, keep the game's light, bilinear far fog, and sRGB-encoded blend.

## Constraints

- **The clouds stay the game's:** the same shapes, amount and drift. The port and the shadow pass share the game's march (`cloud_march.hlsli`) with the draw's textures and constants, and change only what this guide lists.
- **One setting.** Sky selects the physical sky and these clouds together.
- **They make no light**, as the [sky's constraints](../sky/README.md#constraints) ask.

## The ports

`native/tpp3dfw_generativeClouds_0x22DC672A.ps_5_0.hlsl` and `../sky/native/tpp3dfw_constant_sky_0x5333C257.ps_5_0.hlsl` always replace the game's shaders. With the scene copy bound they differ from the game in three things:

- **The blend.** Blending encoded values thins bright cloud edges over a darker sky and thickens dark ones. The host copies the scene before each draw, and the ports blend in linear light and output what the draw's blend turns into that result (`cloud_blend.hlsli`). The output can be negative, so they need the 16-bit float scene target. Where the sun's or moon's disc is behind a cloud, the ports dim it by the beam rule (`SkyBeam`) and pass its new share on in alpha.
- **The light** is multiplied by the [sky change map](../sky/README.md#the-sky-change-map), before the clouds' far fog, so a cloud keeps the brightness the game gives it against the sky behind it. Under a closed sky the map also limits the flat ambient term.
- **The dither.** The game's fixed 8 x 8 pattern hides steps that a float target does not have, so it is left out.

Without the scene copy the ports keep the game's light, bilinear far fog, sRGB encode, and premultiplied blend. The 8 x 8 dither stays only when temporal reconstruction is off, as in the sky ports: reconstruction takes that fixed screen pattern for detail.

## The shadow

The game's clouds have no place in the world: the shader marches from a dome around the camera and reads its noise at that point's world position. So the light that reaches a place is taken through the clouds the camera would see toward the sun if it stood where that light passed the camera's height. The ground around the camera is in shadow when a cloud is in front of the sun, shadows stay on the ground as the camera moves level, and shift when it climbs, as the clouds do.

`cloud_shadow.cs_5_0.hlsl` fills a 512 x 512 map in the cloud draw's list, with the same march along the light's direction. The noise repeats every 4.4 km with the game's data, and the map covers one repeat, so it tiles over the world without origin or fade. It holds no shadow with the light below the horizon, without cover, or at another noise scale.

- **How dark.** From 1 through clear sky down to 0.35 under thick cloud (`SCATTERED_SHARE`, set by eye).
- **Divided by its mean.** The artists' light color for a weather is the light under that weather's clouds, so the clouds only move it between shadows and gaps. In rain a gap got up to 1.6 times the mean, and whole frames drifted between a fifth darker and a third brighter than Vanilla's.
- **Readers** are the sun light ports (whatever Shadows is set to), the fog's sun visibility, the sky environment map, and rivers and the sea. They read the second mip, which steadies the shadow; the view of the map starts there, because DLSS and FSR bias the sampler toward a finer one.
- **Lifetime.** The map is used for five seconds after its pass last ran.

## Decisions

- **The game's clouds, improved, instead of new ones.** A volumetric cloud layer marched into a 2048 × 2048 hemi-octahedral sky map from the game's density formula was built first and shelved after playtesting showed unnatural shapes, banding that still-frame checks missed, and painted background clouds left unchanged; it was replaced by the linear-light port of the game's clouds and the tiling cloud shadow map.
- **The shadow follows the camera's height** because the clouds do; a fixed cloud height would not match the clouds in view.
- **The painted layers cast none.** Their pattern is tied to the camera, so the most they could give is an even dimming, which the weather's light already has.
- **The clouds' light is changed, not recomputed**, to keep their authored contrast: with the game's light as it was, clouds vanished into a cloudy afternoon's sky and stood out dark against a sunset.

## Limits

- Forward models take no cloud shadow. Glass and liquids do with Global Illumination on Enhanced, and lit particles through the [fog's sun visibility](../fog/README.md#lamps-particles-and-painted-shafts).
- Shadows appear when the sun draw is next recorded after switching on, and go at once when switching off.
- In the fog they apply together with the shadow maps, so they fade out around dawn and dusk.
- The shadow map runs with the generative clouds' draw, which the ACC does not have; the painted cloud layers' draw fills the sky environment map without clouds there when no generative cloud fill has run recently.
- With Shadows on Vanilla the shadows follow the light the engine holds high at a low sun, as all shadows do.
- Views without a bound scene copy keep the game's cloud blend.

## Checking a change

Compare Vanilla and Enhanced at a frozen moment: a cloudy noon, a sunny morning with the camera high (soft patches lie across the terrain), rain, a clear sunset, a cloudy dusk, a moonlit night, Mother Base, and the ACC, which has only painted layers. The clouds should differ in blend and light, not in shape. Not checked so far: that a patch of shade lines up with the cloud in front of the sun, and moonlit nights with part cover.
