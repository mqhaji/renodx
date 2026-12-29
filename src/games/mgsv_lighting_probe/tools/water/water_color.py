"""water_color.py <Morel and Maritorena 2001 as pdftotext -layout>: the color of deep open-ocean (case 1) water by chlorophyll, as a linear sRGB albedo (pi x remote sensing reflectance, for a sea with nothing under it), and of sunlight that crossed some units of it, against ocean.hlsli's constants."""
import re, sys
import numpy as np
lines = open(sys.argv[1], encoding='utf8', errors='ignore').read().split('Table 2.  Spectral Values')[1].split('520\n')[0].split('\n'); left, right = [], {}
for l in lines:
    v = [float(x) for x in re.findall(r'\d+\.\d+|\b[3-7]\d\d\b', l)]
    # The left column's labels sit two rows above their values.
    if len(v) == 7: v = [None] + v if v[0] < 1 else v
    if len(v) == 8 and v[0] is not None: left.append(v[1:4]); right[v[4]] = v[5:]
    elif len(v) == 8: left.append(v[1:4]); right[v[4]] = v[5:]
    elif len(v) == 4: left.append(v[1:])
t = {350 + 5 * i: v for i, v in enumerate(left)}; t.update({int(k): v for k, v in right.items()})
nm = np.arange(400, 701, 5); T = np.array([t[n] for n in nm]); Kw, e, chi = T.T
assert abs(Kw[nm == 440][0] - .00885) < 1e-5 and abs(Kw[nm == 700][0] - .62438) < 1e-5
bw = .0038 * (400 / nm) ** 4.32 * (0.0076 / .0038)   # sea water, Morel 1974: 0.0076 per meter at 400 nm
def g(x, m, a, b): return np.exp(-.5 * ((x - m) / np.where(x < m, a, b)) ** 2)   # Wyman, Sloan and Shirley 2013
cmf = np.stack([1.056 * g(nm, 599.8, 37.9, 31) + .362 * g(nm, 442, 16, 26.7) - .065 * g(nm, 501.1, 20.4, 26.2), .821 * g(nm, 568.8, 46.9, 40.5) + .286 * g(nm, 530.9, 16.3, 31.1), 1.217 * g(nm, 437, 11.8, 36) + .681 * g(nm, 459, 26, 13.8)])
M = np.array([[3.2406, -1.5372, -.4986], [-.9689, 1.8758, .0415], [.0557, -.2040, 1.0570]])
def rgb(s):   # an even spectrum is white
    c = M @ (cmf @ s); return c / (M @ cmf.sum(1))
def water(C):
    v = .5 * (np.log10(C) - .3) if C < 2 else 0; bp = .416 * C ** .766 * 550 / nm
    bb = .5 * bw + (.002 + .01 * (.5 - .25 * np.log10(C)) * (nm / 550.) ** v) * .416 * C ** .766
    K = Kw + chi * C ** e; u = .75
    for _ in range(4): R = .33 * bb / (u * K); u = .9 * (1 - R) / (1 + 2.25 * R)
    rrs = R / 4; return R, .52 * rrs / (1 - 1.7 * rrs), u * K, bp
if __name__ == '__main__':
    np.set_printoptions(precision=4, suppress=True, linewidth=170)
    light, dark, body = np.array([.45, .65, .85]) * .3, np.array([.2, .35, .65]) * .3, np.array([.24, .5, .95]) * .21
    for k in (0, .25, .5): print(f'ours, noise share {k}:', (light + (dark - light) * k) * body)
    print('ours, crest light', np.array([.25, .9, .45]) * .02, 'ratio to green', np.array([.25, .9, .45]) / .9)
    for C in (.05, .1, .2, .3, 1, 3, 10):
        R, Rrs, a, bp = water(C); i = nm == 440; print(f'chlorophyll {C}: R(440) {R[i][0]:.4f} Rrs(440) {Rrs[i][0]:.5f} Rrs(555) {Rrs[nm == 555][0]:.5f}; albedo {rgb(np.pi * Rrs)}; sun through 1, 2, 4, 8 m over its brightest channel:', *[np.round(x / x.max(), 2) for x in (rgb(np.exp(-a * d)) for d in (1, 2, 4, 8))])
