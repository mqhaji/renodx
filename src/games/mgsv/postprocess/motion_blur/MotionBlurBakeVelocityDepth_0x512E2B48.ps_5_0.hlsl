// Port of the bake that the motion blur reads, after the game's source: the blur's
// length, the depth, and the motion to blur along. The mod reads the combined
// motion image in either form (rendering/motion.hlsli), and scales motion into
// output pixels when post-processing runs at output size.
#include "../../rendering/game_shader_common.hlsli"
#include "../../rendering/motion.hlsli"

Texture2D<float4> inVelocity : register(t2);
Texture2D<float4> inDepth : register(t3);
Texture2D<float4> inTiledVelocity : register(t4);  // MotionBlurTile's longest motion nearby.

void main(
    float4 position : SV_Position,
    float2 texcoord : TEXCOORD0,
    out float4 output : SV_Target0) {
  const float2 uv = ViewToTextureCoordinate(texcoord);
  // m_localParam[0]: xy scales motion to the view, w is the share of a frame that the shutter is open.
  const float2 velocity_to_pixels = g_psObject.m_localParam[0].w * 64.0 * g_psObject.m_localParam[0].xy;
  // projection_jitter.hpp adds (+2 * jitter_uv_x, -2 * jitter_uv_y) to
  // m_cameraCenterOffset.xy. Align the jittered render-size velocity sample
  // with unjittered output-size depth and remove jitter before scaling.
  const float2 jitter_uv = g_psScene.m_cameraCenterOffset.xy * float2(0.5, -0.5);
  const float2 jitter_velocity = jitter_uv * g_psScene.m_viewportSize.xy / 64.0;
  float2 velocity = MotionBlurVelocity(inVelocity.Sample(g_samplerPoint_Clamp, saturate(uv + jitter_uv))) - jitter_velocity;
  const float velocity_length = length(velocity);
  if (velocity_length > 1.0) velocity /= velocity_length;
  // When upscaling, post-processing receives output-sized depth while b2 keeps the
  // render size. Scale both the direct and the tiled motion into output pixels.
  uint depth_width, depth_height;
  inDepth.GetDimensions(depth_width, depth_height);
  const float2 motion_scale = float2(depth_width, depth_height) / g_psScene.m_viewportSize.xy;
  if (any(motion_scale != 1.0)) velocity *= motion_scale;

  const float2 blur = velocity * velocity_to_pixels;
  const float depth = abs(ReconstructViewZ(inDepth.Sample(g_samplerPoint_Clamp, uv).x, g_psScene.m_projectionParam));
  output.y = sqrt(saturate(depth / 32.0));
  output.x = sqrt(dot(blur, blur) + 0.0000001) / 64.0;

  float2 tiled_velocity = inTiledVelocity.Sample(g_samplerLinear_Clamp, min(uv, g_psObject.m_localParam[2].zw)).zw * 2.0 - 1.0 - jitter_velocity;
  const float tiled_length = length(tiled_velocity);
  if (tiled_length > 1.0) tiled_velocity /= tiled_length;
  if (any(motion_scale != 1.0)) tiled_velocity *= motion_scale;
  output.zw = clamp(((dot(tiled_velocity, tiled_velocity) >= dot(velocity, velocity)) ? tiled_velocity : velocity), -1.0, 1.0) * 0.5 + 0.5;
}
