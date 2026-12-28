/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

// What the ports of the bloom and lens flare passes share. The Vanilla paths
// follow the game's source. The bloom images are RGBA16F, so each clamps its
// output to the 0-1 range that the game's original UNORM images had.
#ifndef SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_NATIVE_HLSLI_
#define SRC_GAMES_MGSV_POSTPROCESS_BLOOM_BLOOM_NATIVE_HLSLI_

#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"
#include "bloom.hlsli"

Texture2D<float4> inImage : register(t0);

#endif
