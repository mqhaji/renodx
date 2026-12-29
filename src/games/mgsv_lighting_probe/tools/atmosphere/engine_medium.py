"""Does the engine's cloudy medium, solved physically, give the baked cloudy tables (resident_common_sky.atsh)?

The engine's two media (TppAtmosphere in resident_common_sky.fox2): clear Rayleigh (0.0058, 0.0135, 0.0331) per km
with height 8, Mie 0.004 with height 3 (mieHeightScale 3000, taken as meters), absorption rate 0.1, g 0.67;
cloudy Rayleigh 0.04 gray, Mie (0.05, 0.05, 0.03), g 0.05, sun color of cloudy sky 0.5.
Uses the numpy port of the mod's sky tables (deck_model.py) with the medium swapped.
Run: python -I engine_medium.py
"""
import pathlib
import sys

import numpy as np

here = pathlib.Path(__file__).parent
sys.path.insert(0, str(here))
import deck_model as m  # noqa: E402
import atsh  # noqa: E402

RAY_CLEAR = np.array([0.0058, 0.0135, 0.0331])
RAY_CLOUDY = np.array([0.04, 0.04, 0.04])
MIE_CLEAR = np.array([0.004, 0.004, 0.004])
MIE_CLOUDY = np.array([0.05, 0.05, 0.03])


def medium(r, c):
    h = np.maximum(r - m.RG, 0.0)[..., None]
    ray = (RAY_CLEAR + (RAY_CLOUDY - RAY_CLEAR) * c) * np.exp(-h / 8.0)
    mie = (MIE_CLEAR + (MIE_CLOUDY - MIE_CLEAR) * c) * np.exp(-h / 3.0)
    return ray, mie, ray + mie / 0.9


m.medium = medium
LUM = m.LUMA


def sky(c, sun_y, camera=m.RG + 0.01):
    """Per unit of sun irradiance above the air: the sun's transmittance, the cosine-weighted mean sky radiance times pi
    (sky light on level ground) and the plain mean radiance of the upper hemisphere."""
    sun = np.array([np.sqrt(1 - sun_y * sun_y), sun_y, 0.0])
    ms = m.multiple_scattering_table(c)
    hemi = m.cosine_directions(256)
    rad = m.march(camera, hemi, sun, c, ms, 1.0, 0.0, m.RT)[0]
    t = m.transmittance(np.array(camera), np.array(sun_y), c)
    return t, np.pi * rad.mean(0), (rad / hemi[:, 1:2]).mean(0) / (1 / hemi[:, 1]).mean()


if __name__ == '__main__':
    table = atsh.load(19, 256)
    print('sun elev | clear: T(r g b), sky light on ground | cloudy: T, sky light | cloudy/clear sky light r g b | T lum ratio')
    for elevation in (5, 10, 20, 30, 40, 50, 60):
        y = np.sin(np.radians(elevation))
        a, b = sky(0.0, y), sky(1.0, y)
        print('%5d    | %s  %s | %s  %s | %s | %.3f' % (elevation, np.round(a[0], 3), np.round(a[1], 4), np.round(b[0], 3), np.round(b[1], 4),
                                                       np.round(b[1] / a[1], 2), (b[0] @ LUM) / (a[0] @ LUM)))
    print('\nbaked table, daytime entries: clear light r/g, b/g | cloudy/clear light lum | cloudy/clear SH0 r g b | SH0 clear/light clear (g) | SH0 cloudy/light cloudy')
    for i in (7, 8, 9, 10, 11, 12):
        cl, cd = table[0, i], table[1, i]
        print('  entry %2d: %.3f %.3f | %.3f | %s | %.3f | %.3f' % (i, cl[9, 0] / cl[9, 1], cl[9, 2] / cl[9, 1], (cd[9] @ LUM) / (cl[9] @ LUM),
                                                              np.round(cd[0] / cl[0], 2), cl[0, 1] / cl[9, 1], cd[0, 1] / cd[9, 1]))
