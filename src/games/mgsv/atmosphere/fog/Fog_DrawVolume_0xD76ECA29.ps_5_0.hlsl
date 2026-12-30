// SPDX-License-Identifier: MIT
// Port of Fog_DrawVolume_ps (0xD76ECA29), after the embedded source: lifts the
// native saturate(rgb) ceiling by 1 / CUSTOM_POST_SCENE_EXPOSURE_SCALE so
// post-scene exposure does not clamp the RGBA16F fog volume prematurely.
#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"

float CalcGlobalVolumetricFogDensity(float3 cameraToObj, float globalDensity, float heightFallOff, float densityAtViewer) {
  const float c = max(cameraToObj.y * heightFallOff, 1e-5);
  return exp(-length(cameraToObj) * densityAtViewer * ((1.0 - exp(-c)) / c) * globalDensity);
}

float4 NComputeFogColor(float3 inWorldPos) {
  const float globalDensity = g_psLight.m_lightParams[7].x;
  const float heightFallOff = g_psLight.m_lightParams[7].y;
  const float3 cameraPos = g_psObject.m_localParam[0].xyz;
  const float densityAtViewer = exp(-heightFallOff * cameraPos.y * 0.001);
  const float3 cameraToObj = (inWorldPos - cameraPos) * 0.001;
  const float outScatter = saturate(CalcGlobalVolumetricFogDensity(cameraToObj, globalDensity, heightFallOff, densityAtViewer));
  return float4(g_psScene.m_fogColor.xyz * (1.0 - outScatter), outScatter);
}

float4 NComputeOutputColor(float4 inColor) {
  const float n = g_psScene.m_fogParam[1].y;
  return float4(clamp(inColor.rgb / n, 0.0, 1.0 / CUSTOM_POST_SCENE_EXPOSURE_SCALE), saturate(inColor.a));
}

float4 main(float3 inWorldPos : TEXCOORD0) : SV_Target0 {
  return NComputeOutputColor(NComputeFogColor(inWorldPos));
}
