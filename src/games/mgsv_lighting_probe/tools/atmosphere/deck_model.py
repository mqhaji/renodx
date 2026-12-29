"""Offline port of sky_view.cs_6_8.hlsl (current) plus the overcast deck, to predict levels.

Channels are the game's (680, 550, 440 nm). Distances in km. Run: python -I deck_model.py
"""
import numpy as np

RG, RT = 6360.0, 6420.0
RAY = np.array([5.802e-3, 13.558e-3, 33.101e-3])
RAY_H, MIE_H, MIE_ALBEDO = 8.0, 3.0, 0.9
MIE_CLEAR, MIE_OVERCAST = 0.004, 0.05
G_CLEAR, G_OVERCAST = 0.67, 0.05
GROUND = 0.1
LUMA = np.array([0.2126, 0.7152, 0.0722])
DECK_HEIGHT, DECK_T = 2.0, 0.5


def medium(r, c):
    h = np.maximum(r - RG, 0.0)[..., None]
    ray = RAY * np.exp(-h / RAY_H)
    mie = (MIE_CLEAR + (MIE_OVERCAST - MIE_CLEAR) * c) * np.exp(-h / MIE_H) * np.ones(3)
    return ray, mie, ray + mie / MIE_ALBEDO


def hits_ground(r, mu):
    return (mu < 0) & (r * r * (mu * mu - 1) + RG * RG >= 0)


def to_shell(r, mu, shell):
    return np.maximum(0.0, -r * mu + np.sqrt(np.maximum(r * r * (mu * mu - 1) + shell * shell, 0.0)))


def to_ground(r, mu):
    return np.maximum(0.0, -r * mu - np.sqrt(np.maximum(r * r * (mu * mu - 1) + RG * RG, 0.0)))


def transmittance(r, mu, c, steps=40):
    r, mu = np.broadcast_arrays(np.asarray(r, float), np.asarray(mu, float))
    length = to_shell(r, mu, RT)
    depth = np.zeros(r.shape + (3,))
    for i in range(steps):
        t = (i + 0.5) * length / steps
        depth += medium(np.sqrt(r * r + t * t + 2 * r * t * mu), c)[2]
    out = np.exp(-depth * (length / steps)[..., None])
    out[hits_ground(r, mu)] = 0.0
    return out


def multiple_scattering_table(c, n=32, dirs=64, steps=20):
    x = np.arange(n) / (n - 1.0)
    mu_l, height = np.meshgrid(x * 2 - 1, np.maximum(x, 1e-4) * (RT - RG), indexing="xy")  # [y, x]
    radius = RG + height
    light = np.stack([np.sqrt(np.clip(1 - mu_l**2, 0, 1)), mu_l, np.zeros_like(mu_l)], -1)
    second = np.zeros(mu_l.shape + (3,))
    back = np.zeros(mu_l.shape + (3,))
    for k in range(dirs):
        z = 1 - 2 * (k + 0.5) / dirs
        phi = np.pi * (1 + np.sqrt(5.0)) * (k + 0.5)
        ring = np.sqrt(max(1 - z * z, 0))
        d = np.array([ring * np.cos(phi), z, ring * np.sin(phi)])
        mu = np.full_like(radius, z)
        ground = hits_ground(radius, mu)
        length = np.where(ground, to_ground(radius, mu), to_shell(radius, mu, RT))
        nu = light @ d
        through = np.ones(mu_l.shape + (3,))
        for i in range(steps):
            t = (i + 0.5) * length / steps
            r = np.sqrt(radius**2 + t * t + 2 * radius * t * mu)
            mu_here = (radius * mu_l + t * nu) / r
            ray, mie, ext = medium(r, c)
            step_t = np.exp(-ext * (length / steps)[..., None])
            integral = (1 - step_t) / np.maximum(ext, 1e-9)
            second += through * (ray + mie) * transmittance(r, mu_here, c) / (4 * np.pi) * integral
            back += through * (ray + mie) * integral
            through *= step_t
        mu_g = (radius * mu_l + length * nu) / RG
        hit = through * transmittance(np.full_like(radius, RG + 1e-4), mu_g, c) * GROUND / np.pi * np.clip(mu_g, 0, 1)[..., None]
        second += np.where(ground[..., None], hit, 0.0)
    return (second / dirs) / (1 - back / dirs)


def unit_to_uv(x, n):
    return 0.5 / n + x * (1 - 1.0 / n)


def ms_lookup(table, r, mu_l):
    n = table.shape[0]
    u = unit_to_uv(mu_l * 0.5 + 0.5, n) * n - 0.5
    v = unit_to_uv((r - RG) / (RT - RG), n) * n - 0.5
    u, v = np.clip(u, 0, n - 1), np.clip(v, 0, n - 1)
    u0, v0 = np.minimum(u.astype(int), n - 2), np.minimum(v.astype(int), n - 2)
    fu, fv = (u - u0)[..., None], (v - v0)[..., None]
    return (table[v0, u0] * (1 - fu) + table[v0, u0 + 1] * fu) * (1 - fv) + (table[v0 + 1, u0] * (1 - fu) + table[v0 + 1, u0 + 1] * fu) * fv


def hg(nu, g):
    d = 1 + g * g - 2 * g * nu
    return (1 - g * g) / (4 * np.pi * d * np.sqrt(d))


def march(radius, directions, sun, c, ms, sun_level, moon_level, top, steps=40):
    """sky_view's march from the radius toward the directions, ended at the shell `top` or the ground.

    Returns the sun's and moon's light with the Mie phase applied, the scattering of an even unit source,
    the share that reaches the end, and the cosine from the zenith at the end.
    """
    d = np.asarray(directions, float)
    mu = d[:, 1]
    r0 = np.full(mu.shape, radius)
    nu = d @ sun
    ground = hits_ground(r0, mu)
    length = np.where(ground, to_ground(r0, mu), to_shell(r0, mu, top))
    g = G_CLEAR + (G_OVERCAST - G_CLEAR) * c
    ray_phase = 3 / (16 * np.pi) * (1 + nu * nu)
    lit = np.zeros(mu.shape + (3,))
    even = np.zeros(mu.shape + (3,))
    through = np.ones(mu.shape + (3,))
    previous = np.zeros(mu.shape)
    for i in range(steps):
        nxt = length * ((i + 1.0) / steps) ** 2
        step = nxt - previous
        t = 0.5 * (previous + nxt)
        previous = nxt
        r = np.sqrt(r0 * r0 + t * t + 2 * r0 * t * mu)
        mu_sun = (r0 * sun[1] + t * nu) / r
        ray, mie, ext = medium(r, c)
        sun_light = transmittance(r, mu_sun, c) * sun_level
        moon_light = transmittance(r, -mu_sun, c) * moon_level
        multiple = ms_lookup(ms, r, mu_sun) * sun_level + ms_lookup(ms, r, -mu_sun) * moon_level
        step_t = np.exp(-ext * step[..., None])
        integral = through * (1 - step_t) / np.maximum(ext, 1e-9)
        lit += integral * (ray * ray_phase[:, None] * (sun_light + moon_light) + mie * (hg(nu, g)[:, None] * sun_light + hg(-nu, g)[:, None] * moon_light) + (ray + mie) * multiple)
        even += integral * (ray + mie)
        through *= step_t
    end_mu = (r0 * mu + length) / np.maximum(top, 1e-9)
    return lit, even, through, end_mu, ground


def cosine_directions(n=64):
    i = np.arange(n)
    mu = np.sqrt((i + 0.5) / n)
    ring = np.sqrt(1 - mu * mu)
    az = 2.39996323 * i
    return np.stack([ring * np.cos(az), mu, ring * np.sin(az)], -1)


def view(elevation, azimuth):
    e, a = np.radians(elevation), np.radians(azimuth)
    return np.array([np.cos(e) * np.cos(a), np.sin(e), np.cos(e) * np.sin(a)])


def run(name, sun_y, scale, camera_height=0.3):
    sun = np.array([np.sqrt(1 - sun_y * sun_y), sun_y, 0.0])
    sun_level, moon_level = np.pi * 1e5 * scale, np.pi * 50 * scale
    camera = RG + camera_height
    deck = max(RG + DECK_HEIGHT, camera + 0.5)
    ms = multiple_scattering_table(1.0)
    elevations = [0.5, 2, 5, 10, 20, 30, 45, 60, 90]
    views = np.stack([view(e, 90) for e in elevations])
    hemi = cosine_directions()

    # Current build: the open sky in the cloudy air, light halved.
    current = march(camera, views, sun, 1.0, ms, 0.5 * sun_level, 0.5 * moon_level, RT)[0]
    current_mean = march(camera, hemi, sun, 1.0, ms, 0.5 * sun_level, 0.5 * moon_level, RT)[0].mean(0)

    # The deck: the light on its top, from the sky above it and the direct beams.
    above = march(deck, hemi, sun, 1.0, ms, sun_level, moon_level, RT)[0]
    diffuse = np.pi * above.mean(0)
    direct = sun_level * max(sun[1], 0) * transmittance(deck, sun[1], 1.0) + moon_level * max(-sun[1], 0) * transmittance(deck, -sun[1], 1.0)
    top = diffuse + direct
    two_stream = sun_level * max(sun[1], 0) * (1 + transmittance(deck, sun[1], 1.0)) / 2
    ground_light = DECK_T * top / (1 - GROUND * (1 - DECK_T))
    zenith = 9 / (7 * np.pi) * ground_light
    source = 1 / 3 + 0.5 * GROUND * 7 / 9

    def under(directions):
        _, even, through, end_mu, ground = march(camera, directions, sun, 1.0, ms, 0, 0, deck)
        return zenith * (even * source + through * np.where(ground, 0.0, (1 + 2 * end_mu) / 3)[:, None])

    new = under(views)
    new_mean = under(hemi).mean(0)
    print(f"\n== {name}: sun elevation {np.degrees(np.arcsin(sun_y)):.1f} deg, sky color sun scale {scale}, level {sun_level:.0f}")
    print("light on the deck's top  direct", np.round(direct, 0), " sky", np.round(diffuse, 0), " total/level", np.round(top / sun_level, 3))
    print("  closed form mu0 (1+T)/2 x level / total", np.round(two_stream / np.maximum(top, 1e-9), 3))
    print("light on the ground under the deck", np.round(ground_light, 0), " zenith radiance", np.round(zenith, 0), " R/B", round(zenith[0] / zenith[2], 3))
    print("elev   current (r g b)            deck (r g b)               deck/current        deck/zenith(lum)")
    for e, a, b in zip(elevations, current, new):
        print(f"{e:5.1f}  {a[0]:8.0f} {a[1]:8.0f} {a[2]:8.0f}   {b[0]:8.0f} {b[1]:8.0f} {b[2]:8.0f}   {b[0]/a[0]:5.2f} {b[1]/a[1]:5.2f} {b[2]/a[2]:5.2f}   {b@LUMA/(zenith@LUMA):.3f}")
    print("cosine mean radiance  current", np.round(current_mean, 0), " deck", np.round(new_mean, 0), " ratio", np.round(new_mean / current_mean, 2))
    print("sky light on the ground (pi x mean)  current", np.round(np.pi * current_mean, 0), " deck", np.round(np.pi * new_mean, 0))


if __name__ == "__main__":
    run("cloudy 12:00", 0.750, 0.25)
    run("cloudy 17:30", 0.085, 0.75)
    run("cloudy sun 3 deg down", -0.052, 0.75)
