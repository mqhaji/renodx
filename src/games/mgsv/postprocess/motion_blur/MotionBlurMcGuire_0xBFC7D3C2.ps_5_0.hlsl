// Port of the motion blur, after the game's source: McGuire et al.'s
// reconstruction filter with seven samples along the motion. The mod adds the
// strength setting.
#include "../../rendering/game_shader_common.hlsli"
#include "../../shared.h"

Texture2D<float4> inImage : register(t0);
Texture2D<float4> inVelocityDepth : register(t5);  // MotionBlurBakeVelocityDepth's output.

// How far each first depth is behind its second, 0 to 1 over a small range around equal.
float2 CompareDepths(float2 first, float2 second) {
  return saturate(1.0 + (first - second) * (32.0 * 8.0));
}

// Whether blurs of the two lengths reach over a distance: falling off along each
// blur in xy, and nearly all or nothing in zw.
float4 CompareBlurLengths(float distance, float2 lengths) {
  return saturate((1.0 - distance * rcp(lengths)).xyxy + float4(0.0, 0.0, 0.95, 0.95));
}

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0) {
  // m_localParam[0]: xy scales motion to the view, z is the blur's length for this
  // pass, w the share of a frame that the shutter is open. [1].zw: the largest
  // coordinate to read. [2]: y the shortest blur, squared, w one pixel's size.
  const float2 pixel_to_uv = g_psSystem.m_renderBuffer.zw * g_psObject.m_localParam[2].w;
  const float2 uv = ViewToTextureCoordinate(texcoord);
  const float blur_scale = g_psObject.m_localParam[0].z;
  // The strength setting scales only this pass's blur radius; the motion vectors
  // that temporal passes read are unchanged. Frame generation shows each frame
  // for a fraction of the time, so the blur is halved while it does, as
  // NVIDIA's DLSS Frame Generation guide asks.
  const float blur_factor = CUSTOM_MOTION_BLUR_STRENGTH * (CUSTOM_FRAME_GENERATION >= 0.5 ? 0.5 : 1.0);
  const float shutter = g_psObject.m_localParam[0].w * blur_factor;
  const float2 velocity_to_pixels = shutter * 64.0 * g_psObject.m_localParam[0].xy;
  const float4 baked = inVelocityDepth.SampleLevel(g_samplerPoint_Clamp, uv, 0.0);
  const float2 blur = (baked.zw * 2.0 - 1.0) * velocity_to_pixels;

  [branch]
  if (dot(blur, blur) < g_psObject.m_localParam[2].y) {
    output = inImage.SampleLevel(g_samplerPoint_Clamp, uv, 0.0);
    if (blur_scale >= 0.99) output.a = 0.0;
  } else {
    const float step_scale = 1.0 / 6.0 * blur_scale;
    const float2 uv_step = blur * step_scale * pixel_to_uv;
    const float2 first_uv = uv - uv_step * 3.0;
    const float length_step = length(blur) * step_scale / 64.0;
    const float first_length = -3.0 * length_step;

    const float2 center = float2(baked.x * blur_factor, baked.y * baked.y);  // The blur's length and the depth.
    const float center_weight = 1.0 / max(center.x, 0.0001);
    const float4 center_color = inImage.SampleLevel(g_samplerLinear_Clamp, uv, 0.0);
    float3 color = center_color.rgb * center_weight;
    float total_weight = center_weight;
    [loop]
    for (int i = 0; i < 7; i++) {
      if (i != 3) {
        const float2 sample_uv = min(first_uv + uv_step * i, g_psObject.m_localParam[1].zw);
        const float distance = abs(first_length + length_step * i);
        float2 other = inVelocityDepth.SampleLevel(g_samplerPoint_Clamp, sample_uv, 0.0).xy;
        other.x *= blur_factor;
        other.y *= other.y;
        // The sample counts where it is in front and its blur reaches the pixel, where
        // it is behind and the pixel's blur reaches it, and where both blur alike.
        const float2 in_front = CompareDepths(float2(center.y, other.y), float2(other.y, center.y));
        const float4 reach = CompareBlurLengths(distance, float2(other.x, center.x));
        const float weight = dot(in_front, reach.xy) + reach.z * reach.w * 2.0;
        color += inImage.SampleLevel(g_samplerPoint_Clamp, sample_uv, 0.0).rgb * weight;
        total_weight += weight;
      }
    }
    output.rgb = color / total_weight;
    // The blurred image's share when it is put over the scene.
    const float others_share = 1.0 - center_weight / total_weight;
    output.a = (blur_scale >= 0.99) ? others_share : saturate(center_color.a * others_share / 0.125 - 1.0);
  }
}
