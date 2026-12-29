"""Caustic estimators against a photon reference, with the Africa puddle's ripple normal map.

usage: python -I caustic_ref.py <puddle_normal.png> [sun elevation in degrees]
Reference: photons on a fine lattice of the surface, refracted by Snell's law at the game's shading normal (two
scrolled layers summed), weighted by Fresnel's transmittance over a level surface's, directions jittered over the
sun's disc (radius 0.2666 degrees), counted in bed cells of 3.66 mm at depth h.
Estimators, evaluated at the bed cells' centers and compared with the reference at that cell size:
  det      max(0, det(I - hG)) at the level surface's entry point (the earlier plan's)
  inverse  the entry point found by fixed-point iteration, T / |det(I + hG)| there (one ray branch)
  gather   K x K surface samples around the level entry point, each landing as a tent as wide as the sample
           spacing (Yuksel and Keyser 2009), spacing = reach / radius, normal map read at the level whose texel
           is the spacing
  mesh     the same lattice as a mesh: each of its triangles lands as a triangle on the bed, and one that holds the
           bed point adds its transmittance times its area before over its area after (every ray branch the
           lattice resolves; the ratio is at most LIMIT)
Estimators are evaluated on an interior window of the bed. Images of the window go to out/.
"""
import sys

import numpy as np
from PIL import Image

base = np.array(Image.open(sys.argv[1])).astype(np.float32) / 255.0
mips = [base]
while mips[-1].shape[0] > 4:
    t = mips[-1]
    mips.append((t[0::2, 0::2] + t[1::2, 0::2] + t[0::2, 1::2] + t[1::2, 1::2]) / 4.0)
UNITS_PER_UV = 3.0
SCALE0, SCALE1 = 0.8, 0.694 * 0.97
N = 1024
EXTENT = UNITS_PER_UV / SCALE0
ELEVATION = float(sys.argv[2]) if len(sys.argv) > 2 else 25.9
azimuth = np.arctan2(-0.532, 0.725)
sun = np.array([np.cos(np.radians(ELEVATION)) * np.cos(azimuth), np.sin(np.radians(ELEVATION)), np.cos(np.radians(ELEVATION)) * np.sin(azimuth)])
INDEX = 1.333
ETA = 1.0 / INDEX
TEXEL0 = UNITS_PER_UV / SCALE0 / base.shape[0]


def bilinear(image, u, v):
    size = image.shape[0]
    x = (u % 1.0) * size - 0.5
    y = (v % 1.0) * size - 0.5
    x0 = np.floor(x).astype(np.int64)
    y0 = np.floor(y).astype(np.int64)
    fx, fy = (x - x0).astype(np.float32), (y - y0).astype(np.float32)
    x1, y1 = (x0 + 1) % size, (y0 + 1) % size
    x0 %= size
    y0 %= size
    return image[y0, x0] * (1 - fx) * (1 - fy) + image[y0, x1] * fx * (1 - fy) + image[y1, x0] * (1 - fx) * fy + image[y1, x1] * fx * fy


def texture(u, v, level):
    level = float(np.clip(level, 0, len(mips) - 1.001))
    low = int(np.floor(level))
    part = level - low
    a = np.stack([bilinear(mips[low][:, :, c], u, v) for c in (3, 1)])
    if part < 1e-3:
        return a
    b = np.stack([bilinear(mips[low + 1][:, :, c], u, v) for c in (3, 1)])
    return a * (1 - part) + b * part


def fresnel_transmittance(cos_i):
    cos_i = np.clip(cos_i, 0, 1)
    sin_t2 = ETA * ETA * (1 - cos_i * cos_i)
    cos_t = np.sqrt(1 - sin_t2)
    rs = (cos_i - INDEX * cos_t) / (cos_i + INDEX * cos_t)
    rp = (INDEX * cos_i - cos_t) / (INDEX * cos_i + cos_t)
    return 1 - 0.5 * (rs * rs + rp * rp)


FLAT_T = fresnel_transmittance(sun[1])


def travel(px, pz, level, light=None):
    """Horizontal travel per unit depth of the sun's refracted ray at surface point (px, pz), and T / T_flat."""
    u, v = -pz / UNITS_PER_UV, px / UNITS_PER_UV

    def layer(lu, lv, scale):
        # The level is for a texel of the first layer; the second layer's texels are slightly larger in world space.
        x, y = texture(lu, lv, level) * 2 - 1
        return x, y, np.sqrt(np.clip(1 - x * x - y * y, 0, 1))

    x0, y0, z0 = layer(u * SCALE0 + 0.3087, v * SCALE0 + 1.0, SCALE0)
    x1, y1, z1 = layer(u * SCALE1 + 1.0, v * SCALE1 + 0.8629, SCALE1)
    nx, ny, nz = -(y0 + y1), z0 + z1, -(x0 + x1)
    length = np.sqrt(nx * nx + ny * ny + nz * nz)
    nx, ny, nz = nx / length, ny / length, nz / length
    lx, ly, lz = sun if light is None else light
    cos_i = nx * lx + ny * ly + nz * lz
    cos_t = np.sqrt(1 - ETA * ETA * (1 - cos_i * cos_i))
    k = ETA * cos_i - cos_t
    rx, ry, rz = -ETA * lx + k * nx, -ETA * ly + k * ny, -ETA * lz + k * nz
    return rx / -ry, rz / -ry, fresnel_transmittance(cos_i) / FLAT_T


flat_cos_t = np.sqrt(1 - ETA * ETA * (1 - sun[1] ** 2))
flat = np.array([-sun[0] * ETA / flat_cos_t, -sun[2] * ETA / flat_cos_t])
cell = EXTENT / N
SUB = 3
rng = np.random.default_rng(1)
axis = ((np.arange(N * SUB) + 0.5) * cell / SUB).astype(np.float32)
fx, fz = np.meshgrid(axis, axis)
# Sun disc: uniform over a disc of 0.2666 degrees, as a perturbed light direction per photon.
radius = np.radians(0.2666) * np.sqrt(rng.random(fx.shape, dtype=np.float32))
angle = 2 * np.pi * rng.random(fx.shape, dtype=np.float32)
side = np.cross(sun, [0, 1, 0])
side /= np.linalg.norm(side)
up = np.cross(side, sun)
light = [sun[i] + radius * (np.cos(angle) * side[i] + np.sin(angle) * up[i]) for i in range(3)]
norm = np.sqrt(light[0] ** 2 + light[1] ** 2 + light[2] ** 2)
light = [c / norm for c in light]
fdx, fdz, ft = travel(fx, fz, 0, light)
pdx, pdz, pt = travel(fx, fz, 0)
slope = np.sqrt((pdx - flat[0]) ** 2 + (pdz - flat[1]) ** 2)
RHO = float(np.percentile(slope[::5, ::5], 99))
print(f"sun elevation {ELEVATION} deg; cell {cell * 1000:.2f} mm; texel {TEXEL0 * 1000:.2f} mm; flat travel {flat.round(3)}; |d - d_flat| rms {np.sqrt((slope ** 2).mean()):.3f} p99 {RHO:.3f}; mean T/T_flat {pt.mean():.4f}")


W0, W1 = 256, 640
centers = ((np.arange(W0, W1) + 0.5) * cell).astype(np.float32)
gx, gz = np.meshgrid(centers, centers)
LIMIT = 16.0
OUT = sys.argv[3] if len(sys.argv) > 3 else None


def count(dx, dz, weight, h):
    qx = (fx + h * dx) % EXTENT
    qz = (fz + h * dz) % EXTENT
    index = (qz / cell).astype(np.int64) % N * N + (qx / cell).astype(np.int64) % N
    return (np.bincount(index.ravel(), weights=weight.ravel(), minlength=N * N).reshape(N, N) / float(SUB * SUB))[W0:W1, W0:W1]


def gradient(px, pz, level, h, step):
    ax, az, _ = travel(px + step, pz, level)
    bx, bz, _ = travel(px - step, pz, level)
    ex, ez, _ = travel(px, pz + step, level)
    kx, kz, _ = travel(px, pz - step, level)
    return h * (ax - bx) / (2 * step), h * (az - bz) / (2 * step), h * (ex - kx) / (2 * step), h * (ez - kz) / (2 * step)


def save(name, value):
    if OUT:
        Image.fromarray((np.clip(value / 4.0, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)).save(f"{OUT}/{name}.png")


def report(name, reads, value, truth, image=None):
    print(f"   {name:<40} {reads:>3} reads: mean {value.mean():.3f} std {value.std():.3f} p99 {np.percentile(value, 99):5.2f} corr {np.corrcoef(value.ravel(), truth.ravel())[0, 1]:.3f} rmse {np.sqrt(((value - truth) ** 2).mean()):.3f}", flush=True)
    if image:
        save(image, value)


def level_of(size):
    return max(0.0, float(np.log2(max(size, 1e-9) / TEXEL0)))


def lattice(h, samples, spacing, level):
    half = samples // 2
    cx, cz = gx - h * flat[0], gz - h * flat[1]
    land = {}
    for i in range(-half, half + 1):
        for j in range(-half, half + 1):
            px, pz = cx + i * spacing, cz + j * spacing
            dx, dz, weight = travel(px, pz, level)
            land[i, j] = (px + h * dx - gx, pz + h * dz - gz, weight)
    return half, land


for h in (0.05, 0.15, 0.3, 0.6, 1.0):
    truth = count(fdx, fdz, ft, h)
    print(f"h={h}: reference mean {truth.mean():.3f} std {truth.std():.3f} p99 {np.percentile(truth, 99):.2f} max {truth.max():.1f}; point sun std {count(pdx, pdz, pt, h).std():.3f}; reach {h * RHO * 1000:.1f} mm", flush=True)
    save(f"h{h}_reference", truth)
    cx, cz = gx - h * flat[0], gz - h * flat[1]
    level = level_of(h * RHO)
    step = 0.5 * TEXEL0 * 2 ** level
    dxx, dzx, dxz, dzz = gradient(cx, cz, level, h, step)
    report(f"det, texel = reach (L{level:.1f})", 8, np.maximum((1 - dxx) * (1 - dzz) - dxz * dzx, 0), truth, f"h{h}_det")
    for scale in (0.5, 1.0):
        level = level_of(scale * h * RHO)
        step = 0.5 * TEXEL0 * 2 ** level
        px, pz = cx, cz
        for _ in range(3):
            dx, dz, _ = travel(px, pz, level)
            px, pz = gx - h * dx, gz - h * dz
        dxx, dzx, dxz, dzz = gradient(px, pz, level, h, step)
        _, _, weight = travel(px, pz, level)
        report(f"inverse x3, texel {scale} reach (L{level:.1f})", 16, weight / np.maximum(np.abs((1 + dxx) * (1 + dzz) - dxz * dzx), 1 / LIMIT), truth, f"h{h}_inverse{scale}")
    for samples in (5, 7, 9):
        spacing = max(h * RHO / (samples // 2), cell)
        level = level_of(spacing)
        half, land = lattice(h, samples, spacing, level)
        total = np.zeros(gx.shape, np.float32)
        for lx, lz, weight in land.values():
            total += weight * np.maximum(0, 1 - np.abs(lx) / spacing) * np.maximum(0, 1 - np.abs(lz) / spacing)
        report(f"gather K={samples} spacing {spacing * 1000:.1f} mm (L{level:.1f})", samples * samples * 2, total, truth, f"h{h}_gather{samples}")
        for finer in (1.0, 0.5):
            # The mesh may read the normals finer than its spacing: the triangles interpolate between.
            if finer != 1.0:
                level = level_of(spacing * finer)
                half, land = lattice(h, samples, spacing, level)
            total = np.zeros(gx.shape, np.float32)
            for i in range(-half, half):
                for j in range(-half, half):
                    for corners in (((i, j), (i + 1, j), (i, j + 1)), ((i + 1, j), (i + 1, j + 1), (i, j + 1))):
                        (ax, az, aw), (bx, bz, bw), (ex, ez, ew) = (land[c] for c in corners)
                        area = (bx - ax) * (ez - az) - (bz - az) * (ex - ax)
                        e0 = ax * bz - az * bx
                        e1 = bx * ez - bz * ex
                        e2 = ex * az - ez * ax
                        inside = ((e0 >= 0) & (e1 >= 0) & (e2 >= 0)) | ((e0 <= 0) & (e1 <= 0) & (e2 <= 0))
                        total += inside * (aw + bw + ew) / 3 * np.minimum(spacing * spacing / np.maximum(np.abs(area), 1e-12), LIMIT)
            report(f"mesh K={samples}, texel {finer} spacing (L{level:.1f})", samples * samples * 2, total, truth, f"h{h}_mesh{samples}_{finer}")
