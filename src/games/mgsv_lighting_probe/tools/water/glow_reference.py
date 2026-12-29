"""Sunlight scattered once inside the waves, traced through the game's wave patch (its height rebuilt from a captured gradient),
against candidates for ocean.hlsli's scattered light. All in the green, per unit of sun_color (irradiance / pi).
Usage: glow_reference.py [absorption per unit] [scattering per unit]"""
import os, sys
import numpy as np
from pathlib import Path
WATER_DATA = Path(os.environ.get('MGSV_WATER_DATA', '.'))
A = float(sys.argv[1]) if len(sys.argv) > 1 else .1
B = float(sys.argv[2]) if len(sys.argv) > 2 else .56
# Most scattering is nearly straight on and does not take light out of a path.
C = A + .3 * B
ETA = 1.34
patch = np.load(WATER_DATA / '1230_1' / 'ps_t1.npy').reshape(64, 64, 4).astype(float)
# The gradient holds minus the height's differences; the slopes as the shader shades them.
gx, gy = -patch[..., 0] / 78.125, -patch[..., 1] / 78.125
fold = patch[..., 2]
k = np.fft.fftfreq(64, .5) * 2 * np.pi; KX, KY = np.meshgrid(k, k); K2 = KX ** 2 + KY ** 2; K2[0, 0] = 1
H = (-1j * KX * np.fft.fft2(gx) - 1j * KY * np.fft.fft2(gy)) / K2; H[0, 0] = 0
# Finer, by zero padding.
def finer(F, m=8):
    n = 64 * m; G = np.zeros((n, n), complex); i = np.fft.fftfreq(64, 1 / 64).astype(int); G[np.ix_(i % n, i % n)] = F; return np.fft.ifft2(G).real * m * m
h = finer(H); hx = finer(1j * KX * H); hy = finer(1j * KY * H); N = h.shape[0]
f = finer(np.fft.fft2(fold)); f = np.maximum(f, 0)
if __name__ == '__main__': print('height sd %.2f, max %.2f, slope sd %.3f %.3f (given %.3f %.3f)' % (h.std(), h.max(), hx.std(), hy.std(), gx.std(), gy.std()))
def look(m, x, y):
    x = x / 32 * N % N; y = y / 32 * N % N; return m[y.astype(int) % N, x.astype(int) % N]
def normal(x, y): n = np.stack([-look(hx, x, y), -look(hy, x, y), np.ones_like(x)], -1); return n / np.linalg.norm(n, axis=-1, keepdims=True)
def fresnel(c): r = np.sqrt(ETA ** 2 - 1 + c * c); a = ((r - c) / (r + c)) ** 2; b = ((c * (r + c) - 1) / (c * (r - c) + 1)) ** 2; return np.where(c > 0, .5 * a * (1 + b), 1.)
def refract(d, n):
    c = -(d * n).sum(-1, keepdims=True); return d / ETA + (c / ETA - np.sqrt(np.maximum(1 - (1 - c * c) / ETA ** 2, 0))) * n
def phase(c, g=.9): return (1 - g * g) / (4 * np.pi * (1 + g * g - 2 * g * c) ** 1.5)
rng = np.random.default_rng(0)
def hit(p, d, top, step):
    """First points under the surface along d from above."""
    alive = np.ones(len(p), bool); p = p.copy()
    for _ in range(int(3 * top / max(-d[2], .02) / step) + 1):
        if not alive.any(): break
        p[alive] += d * step; alive[alive] = p[alive, 2] > look(h, p[alive, 0], p[alive, 1])
    return p, ~alive
def scene(view, sun, azimuth, rays=6000, steps=14, flat=False):
    v = np.radians(view); d = np.array([np.cos(v), 0., -np.sin(v)]); u = np.radians([sun, azimuth])
    to_sun = np.array([np.cos(u[0]) * np.cos(u[1]), np.cos(u[0]) * np.sin(u[1]), np.sin(u[0])]); top = np.abs(h).max() + .01
    p = np.column_stack([rng.uniform(0, 32, rays), rng.uniform(0, 32, rays), np.full(rays, top)])
    if flat: q = p.copy(); q[:, 2] = 0; n = np.tile([0., 0, 1], (rays, 1))
    else:
        q, ok = hit(p, d, top, .08); q = q[ok]; n = normal(q[:, 0], q[:, 1])
    out_share = 1 - fresnel(-(n @ d)); eye_in = refract(np.tile(d, (len(q), 1)), n); light = np.zeros(len(q))
    # Exponentially spaced samples along the eye's ray in the water.
    t = -np.log(1 - (np.arange(steps) + .5) / steps * .995) / C; w = .995 / steps / C / np.exp(-C * t)
    for ti, wi in zip(t, w):
        x = q + eye_in * ti; into = np.tile(refract(-to_sun[None], np.array([[0., 0, 1]])), (len(q), 1)); m = np.tile([0., 0, 1], (len(q), 1))
        for _ in range(4):   # where the sun's ray that reaches x came in
            depth = -x[:, 2] if flat else None
            if flat: s = np.maximum(depth, 0) / np.maximum(-into[:, 2], 1e-3)
            else:
                s = np.zeros(len(q)); alive = np.ones(len(q), bool); size = .12
                for _ in range(130):
                    if not alive.any(): break
                    s[alive] += size; y = x[alive] - into[alive] * s[alive, None]; alive[alive] = y[:, 2] < look(h, y[:, 0], y[:, 1])
                    size = min(size * 1.03, .5)
                y = x - into * s[:, None]; m = normal(y[:, 0], y[:, 1])
            into = refract(np.tile(-to_sun, (len(q), 1)), m)
        c = m @ to_sun; ct = -(into * m).sum(1)
        # The sun's light over the refracted beam's area, unless another wave hides it (level: Smith's share).
        E = np.pi * (1 - fresnel(c)) * np.maximum(c, 0) / np.maximum(ct, .1)
        if not flat:   # another wave in the sun's way
            g = y + to_sun * .15 + [0, 0, .01]; alive = (E > 0) & (g[:, 2] < top)
            for _ in range(200):
                if not alive.any(): break
                g[alive] += to_sun * .2; under = g[:, 2] < look(h, g[:, 0], g[:, 1]); E = np.where(alive & under, 0, E); alive &= ~under & (g[:, 2] < top)
        light += wi * np.exp(-C * (ti + s)) * B * phase((into * -eye_in).sum(1)) * E
    light *= out_share / ETA ** 2
    return light, q, n, d, to_sun
def one(job):
    sun, azimuth, view = job
    L, q, n, d, s = scene(view, sun, azimuth, 4000, 12); F, *_ = scene(view, sun, azimuth, 50, 40, True)
    z = look(f, q[:, 0], q[:, 1]); mir = d - 2 * (n @ d)[:, None] * n
    game = .5 * (abs(n @ s) + abs(mir[:, 0] * s[0] + mir[:, 1] * s[1])) * (z ** 4 * .25 + z) * .9 * .035
    return job, L, F.mean(), game, z, n, d, s, q[:, 2]
if __name__ == '__main__':
    from multiprocessing import Pool
    jobs = [(e, a, v) for e in (3, 8, 20, 48) for a in (0, 45, 90, 135, 180) for v in (5, 12, 30)]
    with Pool(8) as pool: rows = pool.map(one, jobs, chunksize=1)
    import pickle; pickle.dump(rows, open(WATER_DATA / f'glow_{A}_{B}.pkl', 'wb'))
    print('sun azimuth view | traced mean, 90th, 99th, level sea | the game mean | traced against fold, facet toward the sun, height')
    for (sun, azimuth, view), L, F, game, z, n, d, s, y in rows:
        print(f'{sun:3} {azimuth:4} {view:3} | {L.mean():.4f} {np.percentile(L, 90):.4f} {np.percentile(L, 99):.4f} {F:.4f} | {game.mean():.4f} | ' + ' '.join(f'{np.corrcoef(L, a)[0, 1]:.2f}' for a in (z, n @ s, y)))
