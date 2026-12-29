# Native shadow and lighting notes

What was measured of the game's lighting for the [shadows](README.md). Values come from inspected frames and are not constants of every scene. Functions are named as in the engine table or the development executable; addresses are relative to the supported build's image base.

## Shadow maps

The shadowed light shaders sample depth at `t3` with comparison sampler `s15`, and turn the average occlusion of four taps into visibility with `(1 - average)^2`. Scene constants are at `b2`, light and material constants at `b3` and `b4`.

| Light | Map | Projection |
|---|---|---|
| Sun / Moon | 8192x8192, four 4096x4096 tiles | Four cascades in one atlas |
| Spot | 4096x4096 | Perspective; divide by `w` |
| Point | 8192x4096, two halves | Dual paraboloid, not a cube map |

In an inspected frame the cascades spanned about 13.2, 31.8, 64.9 and 122.9 units, with texels of 0.003, 0.008, 0.016 and 0.030 units. The length of a row or column of the projection gives its scale; a diagonal entry changes with rotation. A longer cascade spreads the same texels over more ground.

**Sun.** Row vectors: `q = mul(float4(view_position, 1), m_shadowProjection).xyz`. Cascade 0 uses `q`; cascades 1 to 3 use `q * m_shadowProjection2[cascade - 1].w + m_shadowProjection2[cascade - 1].xyz`. Stored depth is `(1 + q.z) * m_shadowProjection2._m30`, larger closer to the light. A blocker's depth gap divided by `length(m_shadowProjection._m02_m12_m22) * abs(cascade_scale * m_shadowProjection2._m30)` is its distance in game units, which PCSS multiplies by the tangent of the light's angular radius.

**Spot.** `m_shadowProjection` already maps to UV after the divide by `w`. With `w_axis = M._m03_m13_m23`, `a = dot(M._m02_m12_m22, w_axis) / dot(w_axis, w_axis)` and `b = M._m32 - a * M._m33`, stored depth is `a + b / w`, and the distance along the light's axis is `b / ((depth - a) * length(w_axis))`. This holds for a rotated or moved light. The cone mask and distance fade come after the filter.

**Point.** Stored depth is `1 - distance * lightParams[7].z`. The game offsets the receiver's camera-space Z before transforming it, reverses X, and projects into two halves with a shrink of two texels and an offset of minus half a texel. PCSS keeps all of that.

## Light sizes

| Input | Location | Seen |
|---|---|---|
| Directional highlight size | PS b3, lightParams[1].w | 0.0436, the sine of 2.5 degrees |
| Local light source size | PS b3, lightParams[4].w | 0 in daytime captures; 0.05–0.421 in 376 of 512 draws in Mother Base night (`mb_2am`), including shadowed spots |

Both only bend the highlight's direction (`AdjustLightSizeFromDistance` for local lights). They are not the size of an emitter, and a light's range or cone is not either, so [PCSS uses sizes of its own](README.md#decisions). Shadowed point lights were not among the inspected draws.

## Local-light collection

- `PluginLocalLight::MainExec` runs on the build thread, finishes its command list, and branches two jobs: one worker draws the unshadowed point and spot groups, and several record, per shadowed light, a map clear, caster lists and the light draw.
- `DgDx11::Kick` executes the node tree in pre-order, so work recorded at MainExec's entry runs before every local light draw.
- Each light has a stencil draw and then a draw that writes lighting. Only the second adds a light to the [batch](batch.hpp).
- The constant register keeps eight CPU banks: the scene's bank 2 with 30 `float4` values and the light's bank 3 with 11. Its Flush uploads them without clearing, so a shaded draw can still copy them. Each worker has its own `CommandBuffer`, which the [view tracking](../../engine/views.hpp) follows.
- Bank 2 already holds the camera jitter.

## Foliage

Grass draws a masked G-buffer pass and a forward soft-blend overlay (`Prim_Poly_Softblend_DL_VF`, `0x94C2F79B`), which gets combined vertex lighting. Multiplying the overlay's output by a shadow would also darken ambient light and fog, so contact shadows reach only what is in scene depth.

## Sun and moon controller

The atmosphere holds the controller at `+0x1F0`, the sun and moon vectors at `+0x140` and `+0x160`, their fades at `+0x1D0` and `+0x1D4`, and a flag for changed time in bit 0 of `+0x3E0`. Elevation is `-direction.y`.

| Function | Role |
|---|---|
| `0x79E3A0` | Updates the atmosphere each frame |
| `0x79EA50` | Recomputes the directions when time changes |
| `0x79CE30`, `0x79CE70`, `0x79D330` | Update the controller, choose sun, moon or none, and build the direction |
| `0x262480`, `0x262080` | Set the shadow-edge adjustment and the light's direction |

| Controller offset | Use |
|---|---|
| `+0x10/+0x20`, `+0x30/+0x40` | Held vectors for sunrise, sunset, moonrise and moonset |
| `+0x60/+0x70` | Current sun and moon directions |
| `+0x88/+0x8C` | Elevation limits |
| `+0x90/+0x94` | Sun fade angles; the code uses `+0x94` as an end angle although the property says length |
| `+0xBC` | Time to ease one step, default 3 seconds |
| `+0xC8` | 0 none, 1 sun, 2 moon |
| `+0xCC`, bit 3 | Stepped movement |
| `+0xD0` | Steps, default 175 |

- **Choice.** The sun while its weight exceeds 0.0001 or the moon's, nothing when the moon's is at most 0.0001, otherwise the moon. The moon's weight rises over 0.3 degrees below the sun's end angle. Color and intensity blend, but the direction switches in one frame, and neither the steps nor Continuous changes that.
- **Steps.** A step starts past `2 * sin(((90 - limit) / divisions) * 0.5 degrees)` and is eased with a smoothstep. The weather sets it through properties `0x23A` (enable), `0x238` (seconds) and `0x239` (divisions).
- **Properties.** `dirLightFadeStart` (`0x23C`), `dirLightFadeLength` (`0x240`), `dirLightSunLimitAngle` (`0x264`) and `dirLightMoonLimitAngle` (`0x268`).
