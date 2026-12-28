// SPDX-License-Identifier: MIT
#ifndef SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_READ_HLSLI_
#define SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_READ_HLSLI_

// The game's shaders read the fog volume with one bilinear lookup in each of
// two slices. A cell is 1/240 of the view wide, and a bilinear read shows the
// grid as the fog moves across it: a lamp's glow changes shape from cell to
// cell. The ports read the same place through a cubic B-spline over 4 x 4
// cells instead, in four bilinear lookups, kept inside the slice's tile so no
// other slice bleeds in. The B-spline smooths a little more than the cells
// already are and adds no detail.
float4 FogVolumeSample(Texture2D<float4> volume, SamplerState linear_clamp, float2 uv) {
  float2 size;
  volume.GetDimensions(size.x, size.y);
  // Fog on Vanilla at startup keeps the game's 16 cells a side, read as the game does.
  if (size.x <= 512.0) return volume.SampleLevel(linear_clamp, uv, 0.0);
  // The volume is 32 x 4 tiles, one per slice. The lookups stay between the
  // centers of the tile's first and last texels.
  const float2 tiles = float2(32.0, 4.0);
  const float2 tile = min(floor(saturate(uv) * tiles), tiles - 1.0);
  const float2 first_texel = tile * size / tiles;
  const float2 last_texel = (tile + 1.0) * size / tiles - 1.0;
  // Texel i's center is at position i.
  const float2 position = uv * size - 0.5;
  const float2 base = floor(position);
  const float2 f = position - base;
  const float2 f2 = f * f;
  const float2 f3 = f2 * f;
  const float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
  const float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
  const float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
  const float2 w3 = f3 / 6.0;
  // Each pair of weights becomes one bilinear lookup between its two texels.
  const float2 near_weight = w0 + w1;
  const float2 far_weight = w2 + w3;
  const float2 near_uv = (clamp(base - 1.0 + w1 / near_weight, first_texel, last_texel) + 0.5) / size;
  const float2 far_uv = (clamp(base + 1.0 + w3 / far_weight, first_texel, last_texel) + 0.5) / size;
  return near_weight.y * (near_weight.x * volume.SampleLevel(linear_clamp, near_uv, 0.0) + far_weight.x * volume.SampleLevel(linear_clamp, float2(far_uv.x, near_uv.y), 0.0))
         + far_weight.y * (near_weight.x * volume.SampleLevel(linear_clamp, float2(near_uv.x, far_uv.y), 0.0) + far_weight.x * volume.SampleLevel(linear_clamp, far_uv, 0.0));
}

// GetVolumetricFog2D: the fog's light and transmittance at a clip-space position
// and view depth. The volume's 128 depth slices are laid out as 32 x 4 tiles;
// the two nearest blend. The game reads each with one bilinear lookup; cubic
// reads them through FogVolumeSample. fog_param: the scene's m_fogParam[1].xy,
// one over the log of the far depth and the light's scale.
float4 ReadVolumetricFog(Texture2D<float4> volume, SamplerState linear_clamp, float2 clip_position, float view_z, float2 fog_param, bool cubic) {
  float slice = saturate(fog_param.x * log2(view_z));
  slice *= (128.0 - 1.0);
  const float2 tile_size = float2(1.0 / 32.0, 1.0 / 4.0);
  // The game's half-texel inset is for its tiles of 16 x 64 cells.
  const float2 uv = float2(0.5 / 32.0 - 0.5 / (32.0 * 16.0), 0.5 / 4.0 - 0.5 / (4.0 * 64.0)) * clip_position + float2(0.5 / 32.0, 0.5 / 4.0);
  const float2 slices = floor(float2(slice, clamp(slice + 1, 0, 128.0 - 1.0)));
  float4 tiles;
  tiles.xz = frac(slices.xy / 32.0) * 32.0;
  tiles.yw = floor(slices.xy / 32.0);
  const float4 tile_uv = uv.xyxy + tile_size.xyxy * tiles.xyzw;
  const float4 slice_blend = frac(slice);
  float4 near_slice = volume.Sample(linear_clamp, tile_uv.xy);
  float4 far_slice = volume.Sample(linear_clamp, tile_uv.zw);
  if (cubic) {
    near_slice = FogVolumeSample(volume, linear_clamp, tile_uv.xy);
    far_slice = FogVolumeSample(volume, linear_clamp, tile_uv.zw);
  }
  float4 fog = (1.0 - slice_blend) * near_slice + slice_blend * far_slice;
  fog.xyz *= fog_param.y;
  return fog;
}

// CalculateVolumeFogBlend: a transparent surface's color and cover seen through
// the fog. An additive one only dims, since the scene behind it has the fog's
// light already.
float4 ApplyVolumetricFog(float4 color, float4 fog, bool additive) {
  color.rgb = lerp(color.rgb * fog.a + fog.rgb, color.rgb, additive ? 1.0 : 0.0);
  color.a *= 1.0 - (additive ? 1.0 : 0.0) * (1.0 - fog.a);
  return color;
}

// GetFurthestVolumetricFog2D: the volume's last slice, for the sky. light_scale:
// the scene's m_fogParam[1].y. cubic: as in ReadVolumetricFog.
float4 ReadFurthestFog(Texture2D<float4> volume, SamplerState linear_clamp, float2 clip_position, float light_scale, bool cubic) {
  const float2 uv = float2(0.5 / 32.0 - 0.5 / (32.0 * 16.0), 0.5 / 4.0 - 0.5 / (4.0 * 64.0)) * clip_position + float2(0.5 / 32.0, 0.5 / 4.0) + float2(31.0 / 32.0, 3.0 / 4.0);
  float4 fog = volume.Sample(linear_clamp, uv);
  if (cubic) fog = FogVolumeSample(volume, linear_clamp, uv);
  fog.rgb *= light_scale;
  return fog;
}

// NApplyFurthestFog2: the far fog over the sky, less of it higher up. view_height:
// the view ray's y. least, added: its share of the fog straight up and what the
// horizon adds. falloff, start: how the rest falls with height.
float3 ApplyFurthestFog(float3 color, float4 fog, float view_height, float least, float added, float falloff, float start) {
  const float height = saturate((view_height - 1.0) * start);
  const float amount = least + added * ((falloff * height + height) / (falloff * height + 1.0));
  fog.rgb *= amount;
  fog.a = 1.0 - (1.0 - fog.a) * amount;
  return color * fog.a + fog.rgb;
}

#endif  // SRC_GAMES_MGSV_ATMOSPHERE_FOG_FOG_READ_HLSLI_
