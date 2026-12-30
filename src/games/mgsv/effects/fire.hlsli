// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_FIRE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_FIRE_HLSLI_

#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"

// The light of real fire, in linear BT.709 and cd/m2. Flames and glowing char are close to
// black bodies: the temperature gives both the color and the luminance.
// - In fire that covers what is behind it, dark texels are cooler. By Wien's law a
//   wavelength's light falls as a power of another's, so each channel is a power of the
//   authored luminance.
// - In flames that the game adds, dark texels have less soot at the same temperature: the
//   soot layers of a buoyant flame have nearly the same one (Sivathanu and Faeth 1990,
//   osti.gov/biblio/6634401).

// A flame's light is the glow of its soot. Soot in pool, jet and wood fires is mostly 1500
// to 1800 K (osti.gov/servlets/purl/1399500, osti.gov/servlets/purl/1078917), so the
// brightest texels are 1650 K. With that, the game's footage of a fireball radiates 330
// kW/m2 at first. Real ones average 340 to 370 (icheme.org/media/10225/xv-paper-10.pdf).
static const float3 FLAME_LIGHT = float3(92500.0, 20400.0, 0.0);  // Where soot hides all behind it.
static const float3 FLAME_COOLING = float3(0.946, 1.101, 1.0);

// Soot absorbs 2.3 to 4.4 per meter across the visible in wood fires and 5.5 to 8.3 in fires
// of liquid fuel (Bard and Pagni 1981, escholarship.org/uc/item/29s67571). The game has both,
// so this is between them.
static const float SOOT_ABSORPTION = 5.0;

// Wood embers glow at 750 to 1070 degrees Celsius with 73% of a black body's light
// (drum.lib.umd.edu/handle/1903/21928).
static const float3 CHAR_LIGHT = float3(2990.0, 322.0, 0.0);
static const float3 CHAR_COOLING = float3(0.962, 1.155, 1.0);

// The game's exposure does not react to fire, so in a dark place a view full of it would
// burn out to white. Photographers expose fires and burning buildings at EV 9 (ANSI PH2.7,
// en.wikipedia.org/wiki/Exposure_value), where white is 1.2 * 2^9 cd/m2 (ISO 12232). Fire
// gets no more exposure than that.
static const float FIRE_EXPOSURE_MAX = 1.0 / (1.2 * exp2(9.0));

float GetFireExposure() {
  return min(CUSTOM_TRUE_EXPOSURE(g_psScene.m_exposure.z), FIRE_EXPOSURE_MAX) / CUSTOM_POST_SCENE_EXPOSURE_SCALE;
}

// level: the authored luminance over the brightest its texture has.
float3 ComputeFlameLight(float level) {
  return FLAME_LIGHT * pow(level, FLAME_COOLING);
}

// color: the authored linear color, which is white where the char is hottest.
float3 ComputeCharLight(float3 color) {
  return CHAR_LIGHT * pow(saturate(renodx::color::y::from::BT709(color)), CHAR_COOLING);
}

// Hot smoke, sparks and the glow around a fire shine with the light of hot bodies, so they
// have no more blue than a black body with the same share of green to red. The game tints
// many of them pink, which its clipping hides where they are bright. Its brown dust and smoke
// are already below the limit. Fitted to Planck's law up to 7000 K, within 0.007 of the red.
float3 LimitBlueToBlackBody(float3 light) {
  if (light.r >= light.g && light.g >= light.b && light.r > 0.0) {
    light.b = min(light.b, light.r * (1.7 * pow(max(light.g / light.r - 0.175, 0.0), 2.08)));
  }
  return light;
}

#endif  // SRC_GAMES_MGSV_EFFECTS_FIRE_HLSLI_
