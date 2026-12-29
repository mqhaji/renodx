"""classify.py: which materials of fire_uses.json are fire by the lists in engine/particle_materials.hpp."""
import json, pathlib, re, sys, collections
MGSV_DIR = pathlib.Path(__file__).resolve().parents[3] / 'mgsv'
R = [r for r in json.load(open('fire_uses.json')) if not r['material'].startswith('unread')]
src = (MGSV_DIR / 'engine' / 'particle_materials.hpp').read_text(encoding='utf8')
short = lambda t: re.sub(r'^fx_|_alp|_clp', '', t)
rows = re.findall(r'FlameTexture\{\.path = (0x\w+)u, \.brightest = [\d.]+f(?:, \.depth = [\d.]+f)?(?:, \.opacity = [\d.]+f)?(, \.smoke = true)?\},\s*// \w+/(fx_\w+)', src)
table = {short(n): 'SMOKE' if s else 'FLAME' for _, s, n in rows}
name = {p: short(n) for p, _, n in rows}
listed = {(name[p], float(a), float(b)) for p, a, b in re.findall(r'NonFireUse\{\.path = (0x\w+)u, \.in_dark = (-?[\d.]+)f, \.in_light = (-?[\d.]+)f\}', src)}
def burns(r, why=False):
    t = short(r['texture'][0]); use = table.get(t); tint = r['tint'] or [1, 0, 0, 1]; low, light = (round(r[k] or 0, 4) for k in ('low', 'light'))
    dyn, con = r['material'] == 'FxDynamicLuminanceMaterialNode', r['material'] == 'FxConstantMaterialNode'
    reason = ('texture' if use is None else 'material' if not (dyn or con) else 'listed' if dyn and r['blend'] and (t, low, light) in listed
              else 'smoke' if dyn and use == 'SMOKE' and max(low, light) < 2 else 'color' if tint[0] < tint[2] * (3 if use == 'SMOKE' else .2) else '')
    return reason if why else not reason
if __name__ == '__main__':
    print(len(table), 'textures', collections.Counter(table.values()), len(listed), 'non-fire uses;', collections.Counter(burns(r, True) or 'FIRE' for r in R))
    used = {(short(r['texture'][0]), round(r['low'] or 0, 4), round(r['light'] or 0, 4)) for r in R if r['material'].startswith('FxDyn') and r['blend']}
    print('listed but not in the data:', listed - used)
