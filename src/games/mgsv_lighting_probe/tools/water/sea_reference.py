"""Ground truth for the far sea's shading: rays traced over a random Gaussian sea with the shader's slope variance, up to four
reflections, against ocean.hlsli's model with every slope unresolved. Prints the reflectance under an even sky (energy), the mean
reflected sky under captured maps, and the sun's reflection. Usage: sea_reference.py [rays]"""
import sys
from pathlib import Path
import numpy as np
sys.argv, args = sys.argv[:1], sys.argv[1:]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from sea_sim import Sky, load, fres
RAYS = int(args[0]) if args else 60000
SECOND = float(args[1]) if len(args) > 1 else .3   # what a wave that a mirror ray meets shows, over the sky
VAR = .16 ** 2 + .057 ** 2          # slope variance along any direction
rng = np.random.default_rng(1)
# The sea: 96 m at 0.125 m, waves of 3 to 14 m.
N, L = 768, 96.
k = np.fft.fftfreq(N, L / N) * 2 * np.pi; KX, KY = np.meshgrid(k, k); K = np.hypot(KX, KY)
amp = np.where((K > 2 * np.pi / 14) & (K < 2 * np.pi / 3), np.maximum(K, 1e-6) ** -2.5, 0)
h = np.fft.ifft2(np.fft.fft2(rng.standard_normal((N, N))) * amp).real
gx = np.fft.ifft2(np.fft.fft2(h) * 1j * KX).real; gy = np.fft.ifft2(np.fft.fft2(h) * 1j * KY).real
s = np.sqrt(VAR / ((gx ** 2 + gy ** 2).mean() / 2)); h *= s; gx *= s; gy *= s; top = h.max() + 1e-3
def look(m, x, y):
    x = x / L * N % N; y = y / L * N % N; i = x.astype(int); j = y.astype(int); a = x - i; b = y - j; i %= N; j %= N; I = (i + 1) % N; J = (j + 1) % N
    return (m[j, i] * (1 - a) + m[j, I] * a) * (1 - b) + (m[J, i] * (1 - a) + m[J, I] * a) * b
def trace(elevation, RAYS=RAYS):
    """Directions the rays leave in, and what is left of their light."""
    e = np.radians(elevation); d = np.tile([np.cos(e), 0., -np.sin(e)], (RAYS, 1)); p = np.column_stack([rng.uniform(0, L, RAYS), rng.uniform(0, L, RAYS), np.full(RAYS, top)])
    w = np.ones(RAYS); out = np.zeros(RAYS, bool); first = np.zeros(RAYS); firstout = np.zeros(RAYS, bool)
    for bounce in range(5):
        alive = np.flatnonzero(~out & (w > 0))
        if bounce == 2: firstout = out.copy()
        while alive.size:
            step = np.minimum(.12, .06 / np.maximum(np.abs(d[alive, 2]), .06) * 1.5); q = p[alive] + d[alive] * step[:, None]
            below = q[:, 2] < look(h, q[:, 0], q[:, 1]); up = (q[:, 2] > top) & (d[alive, 2] > 0)
            out[alive[up]] = True; hit = alive[below]
            if hit.size:
                a = p[hit]; b = q[below]
                for _ in range(8):
                    m = .5 * (a + b); u = (m[:, 2] < look(h, m[:, 0], m[:, 1]))[:, None]; b = np.where(u, m, b); a = np.where(u, a, m)
                p[hit] = a; n = np.column_stack([-look(gx, a[:, 0], a[:, 1]), -look(gy, a[:, 0], a[:, 1]), np.ones(hit.size)]); n /= np.linalg.norm(n, axis=1)[:, None]
                c = -(d[hit] * n).sum(1); f = np.where(c > 0, fres(c), 0.); w[hit] *= f; d[hit] += 2 * c[:, None] * n
                if bounce == 0: first[hit] = f
            p[alive[~below]] = q[~below]; alive = alive[~below & ~up]
    w[~out] = 0; return d, w, first, firstout
def area(r, var): return .5 * (r + np.sqrt(r * r + 2 / np.pi * var))
def model(elevation):
    """The shader's four facets: directions and shares."""
    e = np.radians(elevation); rise = -np.tan(e) if elevation < 90 else -1e4; root = rise * rise + 2 / np.pi * VAR
    lean = VAR / np.sqrt(root); narrowing = np.sqrt(1 - (1 - 2 / np.pi) * VAR / root); d = np.array([np.cos(e), 0., -np.sin(e)]); out = []
    for o in (-1.271, -.325, .325, 1.271):
        sl = -(lean + np.sqrt(VAR) * narrowing * o); n = np.array([sl, 0, 1.]); n /= np.linalg.norm(n); c = max(-(d @ n), 0); r = d + 2 * (-(d @ n)) * n; out.append((r, .25 * fres(np.array(c)), c))
    return out, lean, narrowing
def hiding(slope, var):
    """Smith's lambda of a Gaussian sea for a direction that rises by slope."""
    return .5 * (np.sqrt(1 + 2 / np.pi * var / (slope * slope)) - 1)
def glint(elevation, sun, new):
    """The shader's sun term per unit of the sun's light on a surface that faces it."""
    e = np.radians(elevation); d = np.array([np.cos(e), 0., -np.sin(e)]); f = sun - d; f /= np.linalg.norm(f); c = f @ sun; r = np.tan(e)
    if new: return fres(np.array(c)) * np.exp(-.5 * (f[0] ** 2 + f[1] ** 2) / f[2] ** 2 / VAR) / (8 * np.pi * VAR * f[2] ** 4 * np.cos(e) * (area(r, VAR) + r * hiding(sun[2] / np.hypot(sun[0], sun[1]), VAR)))
    _, lean, narrowing = model(elevation); off = np.array([f[0] / f[2] + lean, f[1] / f[2]]); dev = off / np.sqrt(VAR) / np.array([narrowing, 1])
    return fres(np.array(c)) * np.exp(-.5 * dev @ dev) / (8 * np.pi * VAR * narrowing * c * f[2] ** 3)
if __name__ == '__main__':
    skies = {c: Sky(load(c)['ps_t17']) for c in ('0620', '1230', '1740')}
    ys = lambda v: v @ np.array([.2126, .7152, .0722])
    def world(r, az): ca, sa = np.cos(az), np.sin(az); r = np.atleast_2d(r); return np.column_stack([r[:, 0] * ca - r[:, 1] * sa, r[:, 2], r[:, 0] * sa + r[:, 1] * ca])
    azs = np.linspace(0, 2 * np.pi, 72, endpoint=False); lod = np.log2(np.sqrt(VAR) * 72)   # the brightest azimuth over each map's horizon is the sun's
    print('view | reflectance ref, first bounce, model/ref, new/ref | reflected sky ref, first bounce share, model/ref, new/ref: ' + ', '.join(f'{c} to sun, away' for c in skies))
    for el in (1.5, 3, 6, 9, 12, 18, 25, 50, 89.9):
        d, w, first, firstout = trace(el); m, *_ = model(el); r = np.array([x[0] for x in m]); share = np.array([x[1] for x in m]); rv = np.tan(np.radians(el))
        rise = np.maximum(r[:, 2], 1e-4) / np.hypot(r[:, 0], r[:, 1]); a = area(rv, VAR); escape = a / (a + rv * hiding(rise, VAR)); seen = escape + SECOND * (1 - escape)
        line = f'{el:5.1f} | {w.mean():.3f} {first.mean():.3f} {share.sum() / w.mean():.2f} {(share * seen).sum() / w.mean():.2f} |'
        for c, sky in skies.items():
            horizon = [ys(sky(world([np.cos(.1), 0, np.sin(.1)], a_), 0.))[0] for a_ in azs]; az = azs[int(np.argmax(horizon))]
            for a_ in (az, az + np.pi):
                each = ys(sky(world(d, a_), 0.)) * w; ref = each.mean(); q = r.copy(); q[:, 2] = np.maximum(q[:, 2], 0); q /= np.linalg.norm(q, axis=1)[:, None]
                got = ys(sky(world(q, a_), lod)) * share; line += f' {ref:.3f} {each[firstout].sum() / each.sum():.2f} {got.sum() / ref:.2f} {(got * seen).sum() / ref:.2f},'
        print(line, flush=True)
    print('view | the sun at elevation, azimuth: ref, model/ref, new/ref')
    for el in (1.5, 3, 6, 12, 25, 50):
        d, w, *_ = trace(el, 5 * RAYS); line = f'{el:5.1f} |'
        for se, sa in ((3, 0), (8, 0), (8, 4), (20, 0), (20, 10), (50, 0)):
            u = np.radians([se, sa]); s = np.array([np.cos(u[0]) * np.cos(u[1]), np.cos(u[0]) * np.sin(u[1]), np.sin(u[0])]); size = np.radians(1.5 if se < 5 else 2.5)
            near = [(d @ x) > np.cos(size) for x in (s, s * [1, -1, 1])]; cap = sum(w[x].sum() for x in near) / 2 / d.shape[0]; solid = 2 * np.pi * (1 - np.cos(size))
            cs = 1 - rng.uniform(0, 1 - np.cos(size), 200); ph = rng.uniform(0, 2 * np.pi, 200); x = np.cross(s, [0, 1, .1]); x /= np.linalg.norm(x); y = np.cross(s, x)
            dirs = s * cs[:, None] + (x * np.cos(ph)[:, None] + y * np.sin(ph)[:, None]) * np.sqrt(1 - cs ** 2)[:, None]
            line += f' {se},{sa}: ' + (f'{cap / solid:.3f} ' + ' '.join(f'{np.mean([glint(el, q, z) for q in dirs]) * solid / cap:.2f}' for z in (False, True)) if near[0].sum() > 60 else '-')
        print(line, flush=True)
