"""Ports that read a chosen level (not 0) through a slot that carries the mip bias under the finished rule, and what the rule changes
per slot for ports. python -I check_ports.py (after static_scan.py)"""
import csv, json, os, re
from pathlib import Path
root = Path(__file__).parent.parent; d = json.load(open(root / 'scan.json')); g, p = d['game'], d['port']
name = {r['hash']: r['source'].replace('_ps.hlsl', '') for r in csv.DictReader(open(root.parent / 'mgsv-render-map/all-shader-catalog.csv', encoding='utf8'))}
repo = Path(os.environ.get('RENODX_ROOT') or Path(__file__).resolve().parents[5]); current = set()
for f in (repo / 'src/games/mgsv').rglob('*.hlsl'):
    m = re.search(r'0x([0-9A-F]{8})\.ps_', f.name)
    if m: current.add('0x' + m.group(1))
TERRAIN = {'0x1EEFED88', '0x3F30B19C', '0x347C2298', '0xB58A83BA', '0x17EA128B', '0x6115D487', '0xBF83EEDD', '0x2FD736E3'}
AUTO = {'sample', 'sample_b', 'sample_d'}
kinds = lambda v, s: {o for t in v['use'].get(s, {}).values() for o in t}
ports = sorted(current & set(p) & set(g), key=lambda h: name.get(h, h)); bad = newly = 0
print(len(ports), 'pixel ports;', len(current - set(p)), 'without a scan')
for h in ports:
    for s in sorted(set(g[h]['use']) | set(p[h]['use']), key=int):
        gk, pk = kinds(g[h], s), kinds(p[h], s)
        new = bool(gk & AUTO) and (h in TERRAIN or not gk & {'sample_l', 'sample_c'}); old = bool(gk & AUTO) and not gk & {'sample_l', 'sample_l0', 'sample_c', 'sample_c_lz'}
        tex = lambda sel: ', '.join(f"{p[h]['tex'].get(t, 't' + t)}({'/'.join(sorted(o))})" for t, o in p[h]['use'].get(s, {}).items() if set(o) & sel)
        if new and pk & {'sample_l'}: bad += 1; print(f"CHOSEN LEVEL IN A BIASED SLOT {h} {name.get(h)} s{s}: {tex({'sample_l'})}")
        if new and 'sample_d' in pk and 'sample_d' not in gk: print(f"own derivatives, biased {h} {name.get(h)} s{s}: {tex({'sample_d'})}")
        if new and not old: newly += 1; print(f"newly biased {h} {name.get(h)} s{s}: port reads {tex(AUTO) or 'nothing at automatic levels'}")
        if not new and pk & AUTO: print(f"automatic without the bias {h} {name.get(h)} s{s}: {tex(AUTO)}")
print('bad', bad, 'newly biased', newly)
