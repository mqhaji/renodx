# Draw distance

**Shadow Distance** sets how far from the camera objects cast shadows in sunlight and moonlight. **Object Distance** sets how far objects, plants and lights stay visible and keep their detailed models. Both work with Shadows on Vanilla or Enhanced, can be changed while playing, and use more CPU time as they go up.

## Constraints

- **Two separate controls**, apart from Shadows and from each other. Each is a multiple of the game's distances, from 1, with the default in the middle of its slider. Preset Off leaves the game's distances alone.
- **Shadow Distance multiplies** the reach the weather sets, which differs between areas, so the areas keep their differences.
- **Object Distance replaces.** 1 is the game's distance at Extra High, which is the same in every area. The slider sets multiples of that, whatever the game's options or another tool have set.
- **No shader assumes the game's distances.** Each reads the cascades' reach from the game's constants.

## Settings

| Control | Key | Values | Default |
|---|---|---|---|
| Shadow Distance | `DrawDistanceShadows` | 1.0x to 5.0x | 3.0x |
| Object Distance | `DrawDistanceObjects` | 1.0x to 3.0x | 2.0x |

The controls are in `settings.hpp`, and the hooks in `engine/shadow_range.hpp` and `engine/level_of_detail.hpp`. If a hook's engine entries do not verify, the log says so and the game's distances stay.

## How shadows reach farther

The weather hands the engine the reach of the sun's and moon's cascades every frame, and a limit on it for zoomed views. The hooks multiply both on the way in. The width of the first cascade is a separate value, so the added reach goes to the far cascades and close shadows stay as sharp. The game's scripts have an option for this too, `CascadeShadowRangeScale`, but it widens the first cascade as well, which blurs close shadows.

The rest of the mod follows the longer reach: the terrain's shadow takes over where the cascades end ([shadows](../lighting/shadows/README.md#terrain-shadows)), as do the shadows in the [fog](../atmosphere/fog/README.md#limits) and on the [sea](../water/README.md#the-sea).

## How objects stay visible

An object shows while (distance - bias) × pixels ≤ size × width term, and models change at distances in proportion to the width term. So one factor on the width term and on the biases scales every distance alike. The engine keeps the biases in globals: 128 for models, 250 for plants and 200 for lights at Extra High, with a scale of 2 for the distances at which trees change models. The mod writes multiples of these before the main view works out its level of detail, a hair above the game's values so that it can tell a value the game or another tool has set since. Preset Off puts back what was there.

Lights do not push each other out at longer distances: beyond its limit on their number the engine keeps the ones that are brightest at the camera.

The same hooks give the main view the detail of a native view at output size while it is upscaled. The engine bases level of detail on the view's width: `Viewport::CalcLodParameter` stores three scales each frame, and four getters compute one more term whenever a job asks. All are raised by output width over render width. When the engine's fixed level-of-detail width for all views (`g_LodRejectionVirtualWidthSize`) is set, none depends on the render size, so they are not raised; Object Distance turns that width off.

## Decisions

Every step of both sliders was compared with a still camera in Afghanistan, in Africa and at Mother Base.

- **Objects, 2x.** Up to 2x, far trees turn from pale stand-ins into full models. Past it no view showed a visible change, zoomed in either.
- **Shadows, 3x.** It shades a valley and far cliffs that 2x leaves sunlit. 4x only takes the glow off a few far slopes and trees, and from there on thin shadows at middle distance get lost and shadows on Mother Base's decks turn blocky.
- **Override, not a factor, for objects.** Another tool may have raised the game's values already, and a factor on top would stack.

## Limits

- The far shadows get coarser as the reach grows, since the cascades keep their resolution.
- The sea's far rings read no cascades, so the platforms' shadow there comes from the panorama at any distance.
- That Extra High is the same everywhere was read in the ACC, Afghanistan, Africa and Mother Base, not in story missions.

## Checking a change

Both sliders act only while the world runs, because the weather sets the reach then. Switch first, wait, and pause after that. Compare still-camera frames of the same moment, and look at crops: most of what changes between two frames is wind, water and dust. For the cost, measure on the CPU as well as on the GPU.
