// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_EFFECTS_FIRE_HLSLI_
#define SRC_GAMES_MGSV_EFFECTS_FIRE_HLSLI_

#include "../rendering/game_shader_common.hlsli"
#include "../shared.h"

// The light of real fire, in linear BT.709 and cd/m2. Flames and glowing char are close to
// black bodies: the temperature gives both the color and the luminance. The game's textures
// say how hot each part is: the brightest texels are the hottest, and darker ones are cooler.
// By Wien's law a wavelength's light falls as a power of another's, so each channel is a
// power of the authored luminance.

// A flame's light is the glow of its soot. Soot in pool, jet and wood fires is mostly 1500
// to 1800 K (osti.gov/servlets/purl/1399500, osti.gov/servlets/purl/1078917), so the
// brightest texels are 1650 K.
static const float3 FLAME_LIGHT = float3(92500.0, 20400.0, 0.0);  // Where soot hides all behind it.
static const float3 FLAME_COOLING = float3(0.946, 1.101, 1.0);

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
  return min(g_psScene.m_exposure.z, FIRE_EXPOSURE_MAX);
}

// color: the authored linear color over the brightest its texture has.
float3 ComputeFlameLight(float3 color) {
  return FLAME_LIGHT * pow(saturate(renodx::color::y::from::BT709(color)), FLAME_COOLING);
}

// color: the authored linear color, which is white where the char is hottest.
float3 ComputeCharLight(float3 color) {
  return CHAR_LIGHT * pow(saturate(renodx::color::y::from::BT709(color)), CHAR_COOLING);
}

#endif  // SRC_GAMES_MGSV_EFFECTS_FIRE_HLSLI_
