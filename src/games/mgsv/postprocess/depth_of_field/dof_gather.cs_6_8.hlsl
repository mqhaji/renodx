// SPDX-License-Identifier: MIT
#include "dof_common.hlsli"

// Pass 3: scatter-as-gather bokeh at half resolution. Sources arrive already
// divided by disc area. The gather keeps both layers premultiplied and writes
// aperture coverage in alpha. Tiles below the smallest-blur dead zone exit early.
Texture2D<float4> far_half : register(t0);
Texture2D<float4> near_half : register(t1);
Texture2D<float2> coc_half : register(t2);
Texture2D<float4> tile_dilated : register(t3);
RWTexture2D<float4> far_blur : register(u0);
RWTexture2D<float4> near_blur : register(u1);

// Mip 0 always stores both radii in half-resolution pixels. Higher mips use
// StoreMip's compact representation. Each tap stays in source space so a
// moving highlight samples the same circular footprint at each pixel.
float4 GatherDisc(Texture2D<float4> layer, uint2 pixel, float search, bool near_layer) {
  // The dilated near radius is shared across a tile. The far search keeps
  // finer detail as it contracts toward a closer surface.
  // Large far discs use a finer mip so a moving highlight steps less.
  const float target_radius = near_layer ? 2.0 : (search >= 8.0 ? 4.5 : 3.25);
  const int min_mip = (!near_layer && search >= target_radius) ? 1 : 0;
  const int mip = clamp(int(floor(log2(search / target_radius))), min_mip, int(pyramid_mips) - 1);
  const float scale = float(1u << mip);
  const float2 center = (float2(pixel) + 0.5) / scale - 0.5;
  const int2 limit = int2((half_size - 1u) >> mip);
  // Compensate for the blur already introduced by reduction and upsampling.
  const float radius = sqrt(max(0.25, search * search / (scale * scale) - (mip == 0 ? 1.35 : 0.35)));
  // A stored centroid can move a source by half a mip texel, so the tap window
  // has to reach past the unshifted disc.
  const float extent = radius + 1.0;
  float4 accum = 0.0;
  float cover = 0.0;
  float area = 0.0;
  for (int y = int(ceil(center.y - extent)); y <= int(floor(center.y + extent)); ++y) {
    const float dy = float(y) - center.y;
    const float span = sqrt(max(0.0, extent * extent - dy * dy));
    for (int x = int(ceil(center.x - span)); x <= int(floor(center.x + span)); ++x) {
      const int3 coord = int3(clamp(int2(x, y), 0, limit), mip);
      const float4 source = layer.Load(coord);
      const float2 data = coc_half.Load(coord);
      const bool full = source.a < 0.0;
      const float coc = full ? 0.5 * rsqrt(abs(source.a)) : (near_layer ? data.y : data.x);
      const float2 offset = full ? data : 0.0;
      const float dist = length(float2(float(x) - center.x, dy) + offset);
      // The local disc limits visibility. Keep the source area for energy.
      const float weight = saturate(min(radius, coc) - dist + 0.5);
      accum += float4(source.rgb, abs(source.a)) * weight;
      const float src_cov = full ? 1.0 : saturate(abs(source.a) * max(4.0 * coc * coc, 1.0));
      cover += src_cov * weight;
      area += saturate(radius - dist + 0.5);
    }
  }
  // Un-premultiply by the gathered energy, then store coverage in alpha.
  const float alpha = saturate(cover / max(area, 1.0e-4));
  const float3 rgb = accum.a > 1.0e-6 ? accum.rgb / accum.a : 0.0;
  return float4(rgb * alpha, alpha);
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= half_size)) return;

  const int2 tile_coord = int2(id.xy / 8u);
  const float4 tile = tile_dilated.Load(int3(tile_coord, 0));
  if (tile.x <= smallest_blur_px && tile.y <= smallest_blur_px && tile.w <= smallest_blur_px) {
    const int2 max_tile = int2(tile_size) - 1;
    bool neighbor_active = false;
    [unroll] for (int dy = -1; dy <= 1; ++dy) {
      [unroll] for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0) continue;
        const float4 neighbor = tile_dilated.Load(int3(clamp(tile_coord + int2(dx, dy), 0, max_tile), 0));
        if (neighbor.x > smallest_blur_px || neighbor.y > smallest_blur_px || neighbor.w > smallest_blur_px) {
          neighbor_active = true;
        }
      }
    }
    // A sharp tile next to blur still writes zeros so the upsample does not
    // read a stale neighbor from the previous scene.
    if (neighbor_active) {
      far_blur[id.xy] = 0.0;
      near_blur[id.xy] = 0.0;
    }
    return;
  }

  float4 far_result = 0.0;
  if (tile.w > smallest_blur_px) {
    const float2 local = coc_half.Load(int3(id.xy, 0));
    // Background pixels keep the local radius so light stops at a closer edge.
    // Foreground pixels use the dilated far radius so background blur continues under them.
    float search = max(local.x, 1.0);
    // coc_half stores half-resolution radii, while smallest_blur_px is in output pixels.
    if (local.y * 2.0 > smallest_blur_px) {
      search = max(search, tile.w * 0.5);
    }
    far_result = GatherDisc(far_half, id.xy, search, false);
  }
  far_blur[id.xy] = far_result;

  float4 near_result = 0.0;
  if (tile.x > smallest_blur_px) {
    // A foreground disc can extend beyond the object's silhouette.
    near_result = GatherDisc(near_half, id.xy, max(tile.x * 0.5, 1.0), true);
  }
  near_blur[id.xy] = near_result;
}
