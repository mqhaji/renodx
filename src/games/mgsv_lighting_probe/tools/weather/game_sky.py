"""The game's drawn sky, offline: its baked in-scatter table (resident_common_sky.pcsp) through the math of its sky
shader (Sky_Draw_TppBaked, as ported in src/games/mgsv/sky/sky_change.cs_5_0.hlsl), before the sky color tint, the
far fog, the sprite and exposure. Radiance is in the sky draw's units: the table times the light's level
(pi x lux x sky color sun scale).

Engine constants (PluginSky::CalcShaderParameters): Rayleigh coefficient and Mie anisotropy are lerp(clear, cloudy,
weather ratio); the Mie phase parameter is 1.55 g - 0.55 g^3; the overcast share is the weather ratio.
Run: python -I game_sky.py
"""
import pathlib

import numpy as np

here = pathlib.Path(__file__).parent
PCSP = here / 'gamedata/Assets/tpp/pack/resident/resident00.fpk_/Assets/tpp/level/common/resident_common_sky.pcsp'
RAY_CLEAR = np.array([0.0058, 0.0135, 0.0331])
RAY_CLOUDY = np.array([0.04, 0.04, 0.04])
G_CLEAR, G_CLOUDY = 0.67, 0.05
FLOOR = np.array([0.003284, 0.00411, 0.00624])
LUM = np.array([0.2126, 0.7152, 0.0722])


def load_table():
    d = PCSP.read_bytes()
    return np.frombuffer(d, np.float16, 128 * 64 * 4, len(d) - 128 * 64 * 8).astype(np.float64).reshape(64, 128, 4)


TABLE = load_table()


def sample(u, v):
    """Bilinear, clamped, as the sky draw's sampler."""
    x = np.clip(u * 128 - 0.5, 0, 127)
    y = np.clip(v * 64 - 0.5, 0, 63)
    x0 = np.minimum(x.astype(int), 126)
    y0 = np.minimum(y.astype(int), 62)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    return (TABLE[y0, x0] * (1 - fx) + TABLE[y0, x0 + 1] * fx) * (1 - fy) + (TABLE[y0 + 1, x0] * (1 - fx) + TABLE[y0 + 1, x0 + 1] * fx) * fy


def game_sky(views, light, ratio, level, floor_level=0.0):
    """Sky radiance toward unit view vectors (N x 3, y up) for the light direction, weather ratio and light level."""
    views = np.asarray(views, float)
    above = views.copy()
    above[:, 1] = np.maximum(above[:, 1], 0.0)
    cosine = above @ light
    light_height = (np.arctan(5.34962368 * max(-0.1975, light[1])) / 1.1 + 0.74) * 0.5 * 0.96875 + 0.015625
    rise = 6360.00977 * above[:, 1]
    view_height = 0.50390625 + 0.4921875 * (np.sqrt(rise * rise - 40449728.0 + 40449600.0 + 766800.0) - rise) / 886.949463
    slice_ = 7.0 * (1.0 + cosine) / 2.0
    u = (np.floor(slice_) + light_height) / 8.0
    f = (slice_ - np.floor(slice_))[:, None]
    scattered = np.maximum(0.0, sample(u, view_height) * (1 - f) + sample(u + 0.125, view_height) * f)
    rayleigh_coefficient = RAY_CLEAR + (RAY_CLOUDY - RAY_CLEAR) * ratio
    g = G_CLEAR + (G_CLOUDY - G_CLEAR) * ratio
    k = 1.55 * g - 0.55 * g ** 3
    mie_phase = 0.0795774683 * (1 - k * k) / (1 - k * cosine) ** 2
    rgb = scattered[:, :3]
    mie = rgb * (scattered[:, 3] / np.maximum(scattered[:, 0], 1e-4))[:, None] * (rayleigh_coefficient[0] / rayleigh_coefficient) * mie_phase[:, None]
    rayleigh = rgb * (0.0596831031 * (1 + cosine * cosine))[:, None]
    overcast = 0.1 * (0.2 * mie + 0.8 * np.linalg.norm(rgb, axis=1)[:, None])
    return np.maximum(0.0, rayleigh * (1 - ratio) + overcast * ratio + mie) * level + FLOOR * floor_level


def view(elevation, azimuth):
    e, a = np.radians(elevation), np.radians(azimuth)
    return np.array([np.cos(e) * np.cos(a), np.sin(e), np.cos(e) * np.sin(a)])


def light_at(elevation):
    e = np.radians(elevation)
    return np.array([np.cos(e), np.sin(e), 0.0])


if __name__ == '__main__':
    print('table', TABLE.shape, 'max', TABLE.reshape(-1, 4).max(0))
    elevations = [1, 5, 10, 20, 30, 45, 60, 90]
    for name, sun, ratio, scale in (('sunny 12:00', 49.4, 0.0, 0.5), ('cloudy 12:00', 49.4, 1.0, 0.75), ('rainy 12:00', 49.4, 1.0, 0.25),
                                    ('sunny 17:30', 6.0, 0.0, 0.7), ('cloudy 17:30', 6.0, 1.0, 0.75)):
        level = np.pi * 1e5 * scale
        print(f'\n== {name}: sun {sun} deg, weather ratio {ratio}, level pi x 1e5 x {scale}')
        for azimuth in (0, 90, 180):
            sky = game_sky(np.stack([view(e, azimuth) for e in elevations]), light_at(sun), ratio, level)
            print(f'  azimuth {azimuth:3d}: ' + '  '.join(f'{e}:{s @ LUM:8.0f}' for e, s in zip(elevations, sky)))
        sky = game_sky(np.stack([view(e, 90) for e in elevations]), light_at(sun), ratio, level)
        print('  r/g, b/g at azimuth 90: ' + '  '.join(f'{e}: {s[0] / s[1]:.2f} {s[2] / s[1]:.2f}' for e, s in zip(elevations, sky)))
