// SPDX-License-Identifier: MIT

// One-time GPU generator for the tileable 128^3 RG8_UNORM volumetric noise
// texture. R holds billowing Perlin-Worley FBM (fog banks); G holds finer
// inverted Worley FBM (wisps and tendrils). Both channels tile seamlessly.

RWTexture3D<float2> noise_out : register(u0);

static const uint NOISE_SIDE = 128u;

float3 Hash33(int3 p, int period) {
  int3 w = ((p % period) + period) % period;
  uint3 u = uint3(w);
  uint n = u.x * 73856093u ^ u.y * 19349663u ^ u.z * 83492791u ^ uint(period) * 2654435761u;
  uint3 h = uint3(n, n * 0x2C1B3C6Du + 0x9E3779B9u, n * 0x297A2D39u + 0x85EBCA6Bu);
  h ^= h >> 15u;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12u;
  h *= 0x297A2D39u;
  h ^= h >> 15u;
  return float3(h & 0xFFFFFFu) / 16777215.0;
}

float TileableValue(float3 uvw, int period) {
  const float3 p = uvw * float(period);
  const int3 c = int3(floor(p));
  const float3 f = frac(p);
  const float3 b = f * f * (3.0 - 2.0 * f);
  float sum = 0.0;
  [unroll]
  for (int dz = 0; dz < 2; ++dz) {
    [unroll]
    for (int dy = 0; dy < 2; ++dy) {
      [unroll]
      for (int dx = 0; dx < 2; ++dx) {
        const float w = ((dx == 0) ? (1.0 - b.x) : b.x)
                        * ((dy == 0) ? (1.0 - b.y) : b.y)
                        * ((dz == 0) ? (1.0 - b.z) : b.z);
        sum += w * Hash33(c + int3(dx, dy, dz), period).x;
      }
    }
  }
  return sum;
}

float TileableWorley(float3 uvw, int period) {
  const float3 p = uvw * float(period);
  const int3 c = int3(floor(p));
  const float3 f = frac(p);
  float min_d2 = 9.0;
  [unroll]
  for (int dz = -1; dz <= 1; ++dz) {
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
      [unroll]
      for (int dx = -1; dx <= 1; ++dx) {
        const int3 cell = c + int3(dx, dy, dz);
        const float3 pt = float3(dx, dy, dz) + Hash33(cell, period);
        const float3 diff = pt - f;
        min_d2 = min(min_d2, dot(diff, diff));
      }
    }
  }
  return saturate(1.0 - sqrt(min_d2));
}

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id >= NOISE_SIDE)) return;
  const float3 uvw = (float3(id) + 0.5) / float(NOISE_SIDE);

  const float val_fbm = 0.57 * TileableValue(uvw, 6) + 0.29 * TileableValue(uvw, 12) + 0.14 * TileableValue(uvw, 24);
  const float worley_lo = 0.625 * TileableWorley(uvw, 6) + 0.25 * TileableWorley(uvw, 12) + 0.125 * TileableWorley(uvw, 24);
  const float worley_hi = 0.55 * TileableWorley(uvw, 12) + 0.30 * TileableWorley(uvw, 24) + 0.15 * TileableWorley(uvw, 48);

  // Perlin-Worley remap for fluffy billowing fog banks, stretched around ~0.5.
  const float pw = saturate((val_fbm - (1.0 - worley_lo) * 0.38) * 1.45 + 0.22);
  const float wisps = saturate((worley_hi - 0.35) * 1.65 + 0.45);
  noise_out[id] = float2(pw, wisps);
}
