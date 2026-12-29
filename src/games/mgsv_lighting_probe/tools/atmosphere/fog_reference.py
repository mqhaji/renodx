"""Path-traced reference for sun shadows inside fog.

World: flat ground (Lambertian), a fog layer whose density depends on height only, the sun as a parallel beam, and one
opaque black occluder: a ridge (a wall along y at x = 0) or a tower (a box on the ground at the origin). The sun's light
travels toward +x and down.

For a probe point x and a view direction v (the direction scattered light leaves toward the camera) the script
estimates the fog's source function S(x, v) = integral of phase(w, v) L(x, w) dw, split into
  S1: light straight from the sun (analytic: phase * exp(-optical depth toward the sun) * geometric visibility), and
  Sm: light that scattered or bounced at least once before (backward path tracing with a sun connection per vertex),
in the world without the occluder ("free") and with it ("occ"). Free and occluded share their paths: a path counts for
the occluded world until one of its segments hits the occluder, and each sun connection is tested against it.

python -I fog_reference.py validate          forward against backward estimate of Sm in the free world
python -I fog_reference.py run <out.json>    every configuration below, on all cores
"""
import json
import math
import multiprocessing
import sys
import time

import numpy as np

E0 = 1.0  # The sun's irradiance on a plane facing it, above the fog.


class Layer:
    """Height-only density. u(z) is the vertical optical depth from the ground up to z."""

    def __init__(self, kind, sigma, size):
        self.kind, self.sigma, self.size = kind, sigma, size
        if kind == 'slab':  # Even density up to the height `size`.
            self.u_top = sigma * size
        else:  # 'exp': density sigma * exp(-z / size), cut at 8 scale heights.
            self.u_top = sigma * size * (1.0 - math.exp(-8.0))

    def u(self, z):
        if self.kind == 'slab':
            return self.sigma * z
        return self.sigma * self.size * (1.0 - np.exp(-z / self.size))

    def z(self, u):
        if self.kind == 'slab':
            return u / self.sigma
        return -self.size * np.log(1.0 - u / (self.sigma * self.size))


def phase(g, cosine):
    return (1.0 - g * g) / (4.0 * math.pi * (1.0 + g * g - 2.0 * g * cosine) ** 1.5)


def sample_phase_cosine(rng, n, g):
    xi = rng.random(n)
    if abs(g) < 1.0e-3:
        return 1.0 - 2.0 * xi
    s = (1.0 - g * g) / (1.0 - g + 2.0 * g * xi)
    return np.clip((1.0 + g * g - s * s) / (2.0 * g), -1.0, 1.0)


def around(axis, cosine, phi):
    """Unit vectors at the given cosine from each axis (Duff et al. 2017 basis)."""
    sine = np.sqrt(np.maximum(0.0, 1.0 - cosine * cosine))
    sign = np.copysign(1.0, axis[:, 2])
    a = -1.0 / (sign + axis[:, 2])
    b = axis[:, 0] * axis[:, 1] * a
    t = np.stack([1.0 + sign * axis[:, 0] ** 2 * a, sign * b, -sign * axis[:, 0]], axis=1)
    s = np.stack([b, sign + axis[:, 1] ** 2 * a, -axis[:, 1]], axis=1)
    return t * (sine * np.cos(phi))[:, None] + s * (sine * np.sin(phi))[:, None] + axis * cosine[:, None]


def segment_hits(occluder, p0, p1):
    """Whether each segment p0 -> p1 meets the occluder."""
    if occluder is None:
        return np.zeros(len(p0), bool)
    if occluder['kind'] == 'ridge':
        x0, x1 = p0[:, 0], p1[:, 0]
        crosses = (x0 * x1) < 0.0
        t = np.where(crosses, x0 / np.where(crosses, x0 - x1, 1.0), 0.0)
        height = p0[:, 2] + t * (p1[:, 2] - p0[:, 2])
        return crosses & (height < occluder['height'])
    half, top = occluder['half'], occluder['height']
    low = np.array([-half, -half, 0.0])
    high = np.array([half, half, top])
    d = p1 - p0
    safe = np.where(np.abs(d) < 1.0e-12, 1.0e-12, d)
    t0 = (low - p0) / safe
    t1 = (high - p0) / safe
    near = np.max(np.minimum(t0, t1), axis=1)
    far = np.min(np.maximum(t0, t1), axis=1)
    return (near <= far) & (far >= 0.0) & (near <= 1.0)


def sun_visible(occluder, p, toward_sun):
    if occluder is None:
        return np.ones(len(p), bool)
    return ~segment_hits(occluder, p, p + toward_sun * 1.0e5)


def backward(cfg, probe, view, n, seed, max_vertices=6000):
    """Sm at one probe for one view direction: per-path sums for the free and the occluded world."""
    rng = np.random.default_rng(seed)
    layer = Layer(*cfg['layer'])
    g, albedo, ground = cfg['g'], cfg['albedo'], cfg['ground']
    elevation = math.radians(cfg['elevation'])
    sun_dir = np.array([math.cos(elevation), 0.0, -math.sin(elevation)])  # The light's travel direction.
    occluder = cfg.get('occluder')
    sine = math.sin(elevation)

    free = np.zeros(n)
    occ = np.zeros(n)
    index = np.arange(n)
    pos = np.tile(np.asarray(probe, float), (n, 1))
    # The light arriving at the probe travels along w; it is sampled by the phase function around the view direction.
    w = around(np.tile(np.asarray(view, float), (n, 1)), sample_phase_cosine(rng, n, g), rng.random(n) * 2.0 * math.pi)
    ray = -w
    open_path = np.ones(n, bool)  # Not yet stopped by the occluder.
    for _ in range(max_vertices):
        m = len(index)
        if m == 0:
            break
        dz = np.where(np.abs(ray[:, 2]) < 1.0e-7, np.copysign(1.0e-7, ray[:, 2]), ray[:, 2])
        u0 = layer.u(pos[:, 2])
        u1 = u0 - np.log(1.0 - rng.random(m)) * dz
        leaves = u1 >= layer.u_top
        lands = u1 <= 0.0
        u1 = np.clip(u1, 0.0, layer.u_top * (1.0 - 1.0e-12))
        z1 = np.where(lands, 0.0, layer.z(u1))
        end = pos + ray * ((z1 - pos[:, 2]) / dz)[:, None]
        end[:, 2] = z1
        open_path &= ~segment_hits(occluder, pos, end)

        keep = ~leaves
        collide = keep & ~lands
        if collide.any():
            p = end[collide]
            # The light leaves this vertex along -ray, toward the previous one.
            direct = albedo * phase(g, -(ray[collide] @ sun_dir)) * E0 * np.exp(-(layer.u_top - u1[collide]) / sine)
            np.add.at(free, index[collide], direct)
            lit = open_path[collide] & sun_visible(occluder, p, -sun_dir)
            np.add.at(occ, index[collide][lit], direct[lit])
        if lands.any():
            landed = lands & keep
            p = end[landed]
            direct = np.full(len(p), ground / math.pi * E0 * sine * math.exp(-layer.u_top / sine))
            np.add.at(free, index[landed], direct)
            lit = open_path[landed] & sun_visible(occluder, p, -sun_dir)
            np.add.at(occ, index[landed][lit], direct[lit])

        # Next direction. A collision with albedo below 1 or a ground hit survives with that probability.
        survive = keep & (rng.random(m) < np.where(lands, ground, albedo))
        new_ray = np.empty_like(ray)
        if collide.any():
            new_w = around(-ray[collide], sample_phase_cosine(rng, int(collide.sum()), g), rng.random(int(collide.sum())) * 2.0 * math.pi)
            new_ray[collide] = -new_w
        if lands.any():
            count = int(lands.sum())
            up = np.tile(np.array([0.0, 0.0, 1.0]), (count, 1))
            new_ray[lands] = around(up, np.sqrt(rng.random(count)), rng.random(count) * 2.0 * math.pi)
            end[lands, 2] = 1.0e-6
        index, pos, ray, open_path = index[survive], end[survive], new_ray[survive], open_path[survive]
    return free, occ, len(index)


def single(cfg, probe, view):
    """S1 without the occluder, and whether the probe sees the sun."""
    layer = Layer(*cfg['layer'])
    elevation = math.radians(cfg['elevation'])
    sun_dir = np.array([math.cos(elevation), 0.0, -math.sin(elevation)])
    s1 = phase(cfg['g'], float(np.dot(sun_dir, view))) * E0 * math.exp(-(layer.u_top - float(layer.u(probe[2]))) / math.sin(elevation))
    return s1, bool(sun_visible(cfg.get('occluder'), np.asarray([probe], float), -sun_dir)[0])


def forward_profile(cfg, views, n, seed, bins):
    """Free world, forward from the sun: Sm per height bin for each view direction (validation of `backward`)."""
    rng = np.random.default_rng(seed)
    layer = Layer(*cfg['layer'])
    g, albedo, ground = cfg['g'], cfg['albedo'], cfg['ground']
    elevation = math.radians(cfg['elevation'])
    sun_dir = np.array([math.cos(elevation), 0.0, -math.sin(elevation)])
    edges = np.asarray(bins, float)
    tally = np.zeros((len(views), len(edges) - 1))
    z = np.full(n, layer.z(layer.u_top * (1.0 - 1.0e-12)))
    direction = np.tile(sun_dir, (n, 1))
    weight = np.ones(n)
    scattered = np.zeros(n, bool)
    while len(z):
        m = len(z)
        dz = np.where(np.abs(direction[:, 2]) < 1.0e-7, np.copysign(1.0e-7, direction[:, 2]), direction[:, 2])
        u1 = layer.u(z) - np.log(1.0 - rng.random(m)) * dz
        leaves = u1 >= layer.u_top
        lands = u1 <= 0.0
        u1 = np.clip(u1, 0.0, layer.u_top * (1.0 - 1.0e-12))
        z1 = np.where(lands, 0.0, layer.z(u1))
        collide = ~leaves & ~lands
        which = np.digitize(z1, edges) - 1
        inside = collide & scattered & (which >= 0) & (which < len(edges) - 1)
        for k, view in enumerate(views):
            # A collision adds phase(w, view) to the integral of sigma_t * S over its bin (S has no albedo of its own).
            np.add.at(tally[k], which[inside], weight[inside] * phase(g, direction[inside] @ np.asarray(view, float)))
        survive = ~leaves & (rng.random(m) < np.where(lands, ground, albedo))
        new_direction = np.empty_like(direction)
        if collide.any():
            count = int(collide.sum())
            new_direction[collide] = around(direction[collide], sample_phase_cosine(rng, count, g), rng.random(count) * 2.0 * math.pi)
        if lands.any():
            count = int(lands.sum())
            new_direction[lands] = around(np.tile(np.array([0.0, 0.0, 1.0]), (count, 1)), np.sqrt(rng.random(count)), rng.random(count) * 2.0 * math.pi)
            z1 = np.where(lands, 1.0e-6, z1)
        scattered = scattered | collide | lands
        z, direction, weight, scattered = z1[survive], new_direction[survive], weight[survive], scattered[survive]
    # Each photon carries E0 * sin(elevation) per unit of ground area; a bin holds sigma_t(z) * dz collisions per
    # unit of fluence, so the bin's mean of S is tally / n * E0 * sin / (u(top of bin) - u(bottom of bin)).
    thickness = layer.u(edges[1:]) - layer.u(edges[:-1])
    return tally / n * E0 * math.sin(elevation) / thickness


def job(args):
    cfg, probe, view, n, seed = args
    chunks = max(1, n // 50000)
    frees, occs, left = [], [], 0
    for c in range(chunks):
        f, o, unfinished = backward(cfg, probe, view, n // chunks, seed * 1000 + c)
        frees.append(f.mean())
        occs.append(o.mean())
        left += unfinished
    frees, occs = np.array(frees), np.array(occs)
    s1, sees_sun = single(cfg, probe, view)
    return {
        'name': cfg['name'], 'probe': list(probe), 'view': list(view), 's1': s1, 'sees_sun': sees_sun,
        'sm_free': float(frees.mean()), 'sm_free_err': float(frees.std(ddof=1) / math.sqrt(chunks)) if chunks > 1 else 0.0,
        'sm_occ': float(occs.mean()), 'sm_occ_err': float(occs.std(ddof=1) / math.sqrt(chunks)) if chunks > 1 else 0.0,
        'ratio_err': float((occs / np.maximum(frees, 1.0e-30)).std(ddof=1) / math.sqrt(chunks)) if chunks > 1 else 0.0,
        'unfinished': left,
    }


VIEWS = {'toward_sun': (1.0, 0.0, 0.0), 'across': (0.0, 1.0, 0.0), 'away': (-1.0, 0.0, 0.0)}
LAYERS = {'slab100': ('slab', 0.01, 100.0), 'slab300': ('slab', 0.01, 300.0), 'exp1200': ('exp', 0.01, 1200.0), 'haze': ('exp', 0.0002, 1200.0)}


def configurations():
    out = []
    for layer_name, layer in LAYERS.items():
        for elevation in (7.0, 48.5):
            for g in (0.85, 0.25):
                if layer_name == 'haze' and g != 0.85:
                    continue
                shadow = 1.0 / math.tan(math.radians(elevation))
                base = {'layer': layer, 'elevation': elevation, 'g': g, 'albedo': 1.0, 'ground': 0.25}
                ridge = dict(base, name=f'ridge150_{layer_name}_el{elevation:g}_g{g:g}', occluder={'kind': 'ridge', 'height': 150.0})
                ridge['probes'] = [(f * 150.0 * shadow, 0.0, z) for z in (2.0, 60.0) for f in (-0.5, 0.03, 0.1, 0.2, 0.35, 0.5, 0.7, 0.9, 1.1, 1.5, 2.5)]
                tower = dict(base, name=f'tower20x60_{layer_name}_el{elevation:g}_g{g:g}', occluder={'kind': 'tower', 'half': 10.0, 'height': 60.0})
                reach = 60.0 * shadow
                tower['probes'] = [(10.0 + f * reach, 0.0, 2.0) for f in (0.03, 0.1, 0.2, 0.35, 0.5, 0.7, 0.9, 1.1, 1.5, 2.5)] + [(10.0 + 0.2 * reach, 40.0, 2.0)]
                out += [ridge, tower]
    return out


if __name__ == '__main__':
    mode = sys.argv[1]
    if mode == 'validate':
        for layer_name, elevation, g in (('slab300', 48.5, 0.85), ('slab300', 7.0, 0.25), ('exp1200', 48.5, 0.85), ('slab100', 7.0, 0.85)):
            cfg = {'name': 'validate', 'layer': LAYERS[layer_name], 'elevation': elevation, 'g': g, 'albedo': 1.0, 'ground': 0.25}
            views = list(VIEWS.values())
            start = time.time()
            with multiprocessing.Pool(12) as pool:
                profiles = pool.starmap(forward_profile, [(cfg, views, 400000, 100 + i, (0.0, 4.0, 58.0, 62.0)) for i in range(12)])
                forward = np.mean(profiles, axis=0)
                forward_err = np.std(profiles, axis=0, ddof=1) / math.sqrt(len(profiles))
                results = pool.map(job, [(cfg, (0.0, 0.0, z), v, 200000, 7 + i) for i, (z, v) in enumerate((z, v) for z in (2.0, 60.0) for v in views)])
            print(f'{layer_name} elevation {elevation} g {g}  ({time.time() - start:.0f} s)')
            for i, r in enumerate(results):
                k, b = i % 3, (0 if i < 3 else 2)
                print(f"  z {r['probe'][2]:5.1f} view {list(VIEWS)[k]:10}  backward {r['sm_free']:.5f} +- {r['sm_free_err']:.5f}   forward {forward[k][b]:.5f} +- {forward_err[k][b]:.5f}"
                      f"   S1 {r['s1']:.5f}  unfinished {r['unfinished']}")
    else:
        jobs = []
        for c, cfg in enumerate(configurations()):
            for p, probe in enumerate(cfg['probes']):
                for v, view in enumerate(VIEWS.values()):
                    jobs.append(({k: cfg[k] for k in cfg if k != 'probes'}, probe, view, int(sys.argv[3]) if len(sys.argv) > 3 else 200000, c * 10000 + p * 10 + v))
        print(len(jobs), 'jobs')
        start = time.time()
        results = []
        with multiprocessing.Pool(16) as pool:
            for i, r in enumerate(pool.imap_unordered(job, jobs, chunksize=1)):
                results.append(r)
                if i % 100 == 0:
                    print(i, f'{time.time() - start:.0f} s', flush=True)
                    json.dump(results, open(sys.argv[2], 'w'))
        json.dump(results, open(sys.argv[2], 'w'))
        print('done', f'{time.time() - start:.0f} s')
