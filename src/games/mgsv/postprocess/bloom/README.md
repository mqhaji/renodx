# Bloom

**Bloom Type** selects Vanilla or Enhanced (the default). **Bloom** sets the strength, lens flares included; zero removes both. Both types use the game's passes and bindings with RGBA16F images.

**Vanilla** keeps the game's equations. Its first two reductions filter encoded color, the bright pass decodes it, and later images hold linear light. The game's clamps stay; its 8-bit rounding does not.

**Enhanced** works in linear light throughout:

- **Blend.** `lerp(scene, filtered_light, strength * 0.1)` before grading. At 100 the result is 90% sharp scene and 10% filtered light, so light is spread and not added. There is no brightness threshold.
- **First reductions.** Scene color is decoded before the first one and clamped at 100 times diffuse white (a stopgap for the sun in `CopyReductionX4_0x72C1D157.ps_5_0.hlsl`). The second integrates cubic weights over each source pixel, which keeps small moving lights steady.
- **Blur.** Each step averages four samples, a quarter of a working pixel off on each axis, which keeps the glow close to its source. After the first reduction, color stays unclipped.
- **Reconstruction.** Four-sample [cubic B-spline filtering](https://developer.nvidia.com/gpugems/gpugems2/part-iii-high-quality-rendering/chapter-20-fast-third-order-texture-filtering) smooths the coarse grid without ringing.
- **Lens flares** keep the game's arrangement, are added, and clip their source per channel.

The working region is 246x138 at every resolution, inside the game's buffers, and the preparation pass makes up for the half-texel offset of the game's [final copy](../../copy/CopyRenderBuffer_0x83272BCB.ps_5_0.hlsl). The fixed grid limits fine detail: this is a compact model of scattering, not a measured lens.

The replacement shaders run only for the bloom chain's draws into the bloom images, since other draws use the same shaders. A new image is cleared once before use. Depth of field later reuses one of the images for its controls, which keep their 0 to 1 range and get no color conversion. Sizes under upscaling are part of [output-size post-processing](../../reconstruction/README.md#post-processing-at-output-size).

To check a change, compare both types in the ACC, daylight, dark interiors, fog and with bright moving lights, at zero, middle and full strength. Look at the screen's edges, flares, depth of field and motion blur, and switch the upscaling quality.
