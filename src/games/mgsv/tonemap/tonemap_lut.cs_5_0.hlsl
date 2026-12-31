// SPDX-License-Identifier: MIT
// Bakes the final tone mapper (PhotopicDRT) into a 64x64x64 R16G16B16A16_UNORM
// 3D LUT directly from the shared RenoDXSettings cbuffer (b13):
//   - HDR: PQ-encoded BT.709 (100 nits ref) -> PQ-encoded BT.2020 (Game Brightness nits)
//   - SDR: PQ-encoded BT.709 (100 nits ref) -> gamma 2.2-encoded BT.709
#include "../shared.h"
#include "photopic_drt.hlsli"

static const float TONEMAP_LUT_WHITE_CLIP = 100.f;

// Parameters fitted to pow(srgb_encode(x), 2.2) with anchor_in = anchor_out = 0.18
// so "2.2 EOTF Emulation" shapes PhotopicDRT smoothly (slightly gentler in deep
// shadows) without a piecewise toe kink.
static const float GAMMA_CORRECTION_SHADOWS = 0.94f;
static const float GAMMA_CORRECTION_FLARE = 0.50f;

RWTexture3D<float4> lut_output : register(u0);

groupshared photopic_drt::PreparedConfig g_prepared;

[numthreads(8, 8, 4)]
void main(uint3 tid : SV_DispatchThreadID, uint group_index : SV_GroupIndex) {
  if (group_index == 0u) {
    const bool use_gamma_correction = (RENODX_GAMMA_CORRECTION != 0.f);
    photopic_drt::Config cfg = photopic_drt::CreateConfig();
    cfg.peak = RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;
    cfg.contrast = RENODX_TONE_MAP_CONTRAST;
    cfg.highlights = RENODX_TONE_MAP_HIGHLIGHTS;
    cfg.shadows = use_gamma_correction ? (GAMMA_CORRECTION_SHADOWS * RENODX_TONE_MAP_SHADOWS) : RENODX_TONE_MAP_SHADOWS;
    cfg.flare = use_gamma_correction ? (GAMMA_CORRECTION_FLARE + RENODX_TONE_MAP_FLARE) : RENODX_TONE_MAP_FLARE;
    cfg.highlight_rolloff = 1.0f;
    cfg.white_clip = TONEMAP_LUT_WHITE_CLIP;
    cfg.saturation = RENODX_TONE_MAP_SATURATION;
    cfg.blowout = RENODX_TONE_MAP_BLOWOUT;
    cfg.gamut_to_xyz = (RENODX_SWAP_CHAIN_OUTPUT_PRESET == renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_SDR)
                           ? photopic_drt::gamut::BT709
                           : photopic_drt::gamut::BT2020;
    g_prepared = photopic_drt::PrepareConfig(cfg);
  }
  GroupMemoryBarrierWithGroupSync();

  if (any(tid >= TONEMAP_LUT_SIZE)) return;

  const float3 uvw = float3(tid) / float(TONEMAP_LUT_SIZE - 1u);
  const float3 scene_bt709 = renodx::color::pq::Decode(uvw, TONEMAP_LUT_PQ_REF_NITS);
  if (RENODX_SWAP_CHAIN_OUTPUT_PRESET == renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_SDR) {
    const float3 bt709 = max(photopic_drt::ApplyBT709(scene_bt709, g_prepared), 0.f);
    lut_output[tid] = float4(renodx::color::gamma::EncodeSafe(bt709, 2.2f), 1.f);
  } else {
    const float3 bt2020 = max(photopic_drt::ApplyBT709ToBT2020(scene_bt709, g_prepared), 0.f);
    lut_output[tid] = float4(renodx::color::pq::EncodeSafe(bt2020, RENODX_DIFFUSE_WHITE_NITS), 1.f);
  }
}
