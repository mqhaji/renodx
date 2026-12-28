// SPDX-License-Identifier: MIT
// Copyright and license notices: README.md#credits-and-license.

#ifndef SRC_GAMES_MGSV_LIGHTING_INDIRECT_SIGNAL_EXPOSURE_HLSLI_
#define SRC_GAMES_MGSV_LIGHTING_INDIRECT_SIGNAL_EXPOSURE_HLSLI_

// The scene's exposure for the chain's D3D12 passes. The game's buffers hold
// light times the exposure, which changes while the view adapts. NRD averages
// many frames, so its signals are light without the exposure, as its guide
// asks; frames exposed differently would average to a result that lags. The
// hand-off pass (trace/gtvbgi_source.cs_5_0.hlsl) writes this after the
// geometry constants, so b4 is the buffer of b0.
cbuffer SignalExposure : register(b4) {
  // The exposed light one unit of a signal stands for, now and in the previous
  // frame. Their ratio brings an image of that frame to this one's exposure.
  float signal_unit : packoffset(c4);
  float previous_signal_unit : packoffset(c4.y);
}

#endif  // SRC_GAMES_MGSV_LIGHTING_INDIRECT_SIGNAL_EXPOSURE_HLSLI_
