// Port of DOF_ScatterSprite_vs (0x68815B44) for output-sized depth of field. It
// equals the game's shader except that the baked textures' size comes from the
// size patch. The game draws the sprites in many small batches, and patching a
// copy of its constants for each batch costs more GPU time than the sprites.
cbuffer cVSSystem : register(b0) {
  struct {
    float4 m_param;
    float4 m_renderInfo;
    float4 m_renderBuffer;
    float4 m_dominantLightDir;
  } g_vsSystem;
}

// The start of SizePatch in resources.hpp.
cbuffer OutputDimensions : register(b1) {
  float4 output_buffer_size;
}

cbuffer cVSObject : register(b5) {
  struct {
    float4x4 m_viewWorld;
    float4x4 m_world;
    float4 m_useWeightCount;
    float4 m_localParam[4];
  } g_vsObject;
}

SamplerState g_samplerPoint_Clamp : register(s9);
Texture2D<float4> inColorTexture : register(t0);
Texture2D<float4> inMaskTexture : register(t1);

// One quad per pixel of the baked texture, in patches of 32x16. Quads without
// blur in this layer move behind the near plane.
void main(
    uint vertex_id: SV_VertexID,
    out float4 out_position: SV_Position,
    out float4 out_color: TEXCOORD0,
    out float4 out_param: TEXCOORD1) {
  const uint corner_id = vertex_id % 4u;
  const float2 patch_position = float2(
      float(vertex_id / 2048u) + float((vertex_id / 4u) % 32u) / 32.f,
      float((vertex_id / 128u) % 16u) / 16.f);
  const float2 corner = float2((corner_id & 1u) != 0u ? 1.5f : -1.5f, (corner_id & 2u) != 0u ? -1.5f : 1.5f);
  const float2 base_uv = patch_position * g_vsObject.m_localParam[0].xy + g_vsObject.m_localParam[0].zw;
  const float2 texture_uv = base_uv * g_vsSystem.m_renderInfo.xy * output_buffer_size.zw;

  const float4 color = inColorTexture.SampleLevel(g_samplerPoint_Clamp, texture_uv, 0.f);
  const float2 mask = inMaskTexture.SampleLevel(g_samplerPoint_Clamp, texture_uv, 0.f).zw;
  const float2 select_mask = g_vsObject.m_localParam[1].xy;
  const float half_coc_pixel_size = min(max(color.w, g_vsObject.m_localParam[1].z), g_vsObject.m_localParam[1].w);
  const float mask_factor = dot(mask, select_mask);
  float scale_factor = dot(float2(half_coc_pixel_size, -half_coc_pixel_size), select_mask);
  const bool is_clip = scale_factor <= 0.f || mask_factor == 0.f || base_uv.x > 1.f || base_uv.y > 1.f;

  const float buffer_scale = g_vsObject.m_localParam[2].w;
  const float scale_factor_by_pixel = max(g_vsObject.m_localParam[3].x, scale_factor) * buffer_scale;
  const float fade_factor = min(max(scale_factor_by_pixel - 0.5f, 0.f), 1.f);
  scale_factor = max(scale_factor_by_pixel, 1.5f) / buffer_scale;
  const float coc_area_size = scale_factor * scale_factor * 3.141593f * 0.93f;
  const float occlusion_factor = mask_factor * (g_vsObject.m_localParam[2].z * (1.f / coc_area_size));

  out_position.xy = base_uv * float2(2.f, -2.f) + float2(-1.f, 1.f) + scale_factor * corner * g_vsObject.m_localParam[2].xy;
  out_position.z = is_clip ? -1.f : 1.f;
  out_position.w = 1.f;
  out_color = float4(color.rgb, mask_factor);
  out_param = float4(corner, occlusion_factor, fade_factor);
}
