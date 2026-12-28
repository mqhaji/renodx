// Port of the final composite of the scatter depth of field, after the game's
// source: puts the blurred image over the scene. The mod averages the far blur's
// cover over time (depth_of_field.hpp) and clamps negative output, which float
// targets allow and which shows up as black dots.
#include "../../rendering/game_shader_common.hlsli"

// Bound by depth_of_field.hpp for every draw; .x is 1 when t0 holds only the
// near layer, t2 the far layer and t3 its coverage history; .y is the weight of
// this frame's coverage (1 without history).
cbuffer DepthOfFieldHistory : register(b6) {
  float4 far_history;
}

Texture2D<float4> blurred_image : register(t0);  // Linear, multiplied by its cover in alpha.
Texture2D<float4> scene_image : register(t1);    // sRGB-encoded.
Texture2D<float4> farLayer : register(t2);
Texture2D<float> farCoverHistory : register(t3);

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0,
    out float cover_output : SV_Target1) {
  const float2 uv = ViewToTextureCoordinate(texcoord);
  const float4 blurred = blurred_image.Sample(g_samplerLinear_Clamp, uv);
  const float4 scene = scene_image.Sample(g_samplerLinear_Clamp, uv);
  float scene_share = 1.0 - saturate(blurred.a);
  float3 color = GammaDecode(scene.rgb);

  cover_output = 0.0;
  if (far_history.x != 0.0) {
    // The game adds the far layer to the near one (color * (1 - near alpha),
    // alpha + near alpha) and shows the scene by 1 - the summed alpha. This is
    // the same sum with the far alpha averaged over the jitter cycle: jitter
    // moves depth edges, and with them the far layer's half-size coverage. The
    // clamp to the neighboring half-size texels limits history to moving edges.
    float2 size;
    farLayer.GetDimensions(size.x, size.y);
    const float4 far = farLayer.Sample(g_samplerLinear_Clamp, uv);
    float4 around = 0.0;
    float low = far.a;
    float high = far.a;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
      [unroll]
      for (int x = -1; x <= 1; ++x) {
        const float4 neighbor = farLayer.Sample(g_samplerLinear_Clamp, uv + float2(x, y) / size);
        around += neighbor;
        low = min(low, neighbor.a);
        high = max(high, neighbor.a);
      }
    }
    const float cover = lerp(clamp(farCoverHistory.Load(int3(int2(position.xy), 0)), low, high), far.a, far_history.y);
    cover_output = cover;
    // The layer's color is premultiplied by its alpha. Where this frame left the
    // pixel uncovered, the color comes from its neighbors, so the history still
    // shows the blur.
    const float4 color_source = (far.a > 1e-4) ? far : around;
    const float3 far_color = (color_source.a > 1e-4) ? color_source.rgb / color_source.a : color;
    color = color * saturate(scene_share - cover) + far_color * cover * scene_share;
    scene_share = 1.0;
  }

  color = color * scene_share + blurred.rgb;
  color = GammaCorrection(color);
  output = max(0.0, float4(color, scene.a));
}
