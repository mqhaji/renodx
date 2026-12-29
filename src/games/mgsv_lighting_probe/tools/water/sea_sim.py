"""Offline sea: a flat sea plane under the captured sky map, with the captured wave gradient. Compares the port as it is with
the new far waves and lobe. Linear, exposed; no fog, foam or sun glitter."""
import os, numpy as np, sys
from PIL import Image
DATA = os.environ.get('MGSV_WATER_DATA', '.')
def load(clock, take=1):
    d = os.path.join(DATA, f'{clock}_{take}')
    return {r: np.load(os.path.join(d, r + '.npy')) for r in ('ps_b2', 'ps_b4', 'ps_b5', 'ps_t1', 'ps_t17', 'ps_t18')}
def bilinear(tex, u, v, wrap):
    h, w = tex.shape[:2]; x = u * w - .5; y = v * h - .5
    x0 = np.floor(x).astype(int); y0 = np.floor(y).astype(int); fx = (x - x0)[..., None]; fy = (y - y0)[..., None]
    f = (lambda i, n: i % n) if wrap else (lambda i, n: np.clip(i, 0, n - 1))
    a, b, c, d = (tex[f(y0 + j, h), f(x0 + i, w)] for j, i in ((0, 0), (0, 1), (1, 0), (1, 1)))
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy
class Sky:
    def __init__(s, t17):
        s.m = [t17[..., :3].astype(np.float64)]
        while s.m[-1].shape[0] > 1:
            a = s.m[-1]; s.m.append((a[::2, ::2] + a[1::2, ::2] + a[::2, 1::2] + a[1::2, 1::2]) / 4)
    def __call__(s, d, lod):
        n = np.abs(d).sum(-1); sx, sz = d[..., 0] / n, d[..., 2] / n; low = d[..., 1] < 0
        fx = (1 - np.abs(sz)) * np.where(sx >= 0, 1, -1); fz = (1 - np.abs(sx)) * np.where(sz >= 0, 1, -1)
        u = np.where(low, fx, sx) * .5 + .5; v = np.where(low, fz, sz) * .5 + .5
        lod = np.clip(np.broadcast_to(lod, u.shape), 0, 7.999); i = np.floor(lod).astype(int); out = np.zeros(u.shape + (3,))
        for k in np.unique(i):
            q = i == k; f = (lod[q] - k)[..., None]
            out[q] = bilinear(s.m[k], u[q], v[q], False) * (1 - f) + bilinear(s.m[k + 1], u[q], v[q], False) * f
        return out
def fres(c):
    c = np.clip(c, 1e-4, 1); g = np.sqrt(1.34 ** 2 - 1 + c * c)
    return .5 * ((g - c) / (g + c)) ** 2 * (1 + ((c * (g + c) - 1) / (c * (g - c) + 1)) ** 2)
def rays(yaw, pitch, W, H, tx=.75, ty=.4219, jitter=(0, 0)):
    x = ((np.arange(W) + .5 + jitter[0]) / W * 2 - 1) * tx; y = (1 - (np.arange(H) + .5 + jitter[1]) / H * 2) * ty
    X, Y = np.meshgrid(x, y); cy, sy, cp, sp = np.cos(yaw), np.sin(yaw), np.cos(pitch), np.sin(pitch)
    f = np.array([sy * cp, sp, cy * cp]); r = np.array([-cy, 0, sy]) * -1; u = np.cross(f, r)
    d = f + X[..., None] * r + Y[..., None] * u; zl = np.ones_like(X); n = np.linalg.norm(d, axis=-1); return d / n[..., None], n
