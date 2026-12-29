"""Reads resident_common_sky.atsh (TppAtmosphereBakedData): per key time, nine RGB spherical-harmonic
coefficients of the sky light and the directional light's color, as half floats, a clear set then a cloudy set
(layout from GetDirLightColorByDivRatio 0x1407c3210: entry = 10 RGB half triples, index 9 the light color;
the cloudy set starts at entry N). Set MGSV_GAMEDATA_DIR to the extracted gamedata folder. Run: python -I atsh.py
"""
import os
import pathlib
import struct

import numpy as np

# The key times start with 00:00 (checked against the running game's light color).
TIMES_OFFSET = 176


def atsh_path():
    base = os.environ.get('MGSV_GAMEDATA_DIR')
    if not base:
        raise SystemExit('set MGSV_GAMEDATA_DIR to the extracted gamedata folder')
    return pathlib.Path(base) / 'Assets/tpp/pack/resident/resident00.fpk_/Assets/tpp/level/common/resident_common_sky.atsh'


def load(count, data_offset, path=None):
    # The engine widens the halves itself and treats exponent 31 as an ordinary exponent (values up to 131008).
    d = pathlib.Path(path or atsh_path()).read_bytes()
    bits = np.frombuffer(d, np.uint16, count * 2 * 30, data_offset).astype(np.int64)
    sign = np.where(bits & 0x8000, -1.0, 1.0)
    value = sign * (1 + (bits & 0x3ff) / 1024.0) * 2.0 ** (((bits >> 10) & 0x1f) - 15)
    return np.where((bits & 0x7fff) == 0, 0.0, value).reshape(2, count, 10, 3)


if __name__ == '__main__':
    d = atsh_path().read_bytes()
    u = struct.unpack_from('<64I', d, 0)
    print('header u32:', u[:16])
    print('u32 at 144..256:', struct.unpack_from('<28I', d, 144))
    for count, off in ((19, 256),):
        h = load(count, off, atsh_path())
        times = struct.unpack_from(f'<{count}I', d, TIMES_OFFSET)
        print('times', times)
        lum = np.array([0.2126, 0.7152, 0.0722])
        for s, name in enumerate(('clear', 'cloudy')):
            print(name, ' time     light color (r g b)              lum   | SH0 (r g b)                      lum   | SH (y, z, x) of green over SH0')
            for i in range(count):
                t = times[i]
                print('  %02d:%02d:%02d  %9.4g %9.4g %9.4g %9.4g | %9.4g %9.4g %9.4g %9.4g | %6.3f %6.3f %6.3f' % (
                    t // 3600, t // 60 % 60, t % 60, *h[s, i, 9], h[s, i, 9] @ lum, *h[s, i, 0], h[s, i, 0] @ lum, *(h[s, i, 1:4, 1] / h[s, i, 0, 1])))
        print('cloudy over clear: time, light luminance ratio, SH0 r g b ratios')
        for i in range(count):
            t = times[i]
            print('  %02d:%02d  %6.3f   %6.3f %6.3f %6.3f' % (t // 3600, t // 60 % 60, (h[1, i, 9] @ lum) / (h[0, i, 9] @ lum), *(h[1, i, 0] / h[0, i, 0])))
