"""fire_uses.py: every material node of every effect that draws a fire, explosion or smoke texture, whatever its kind: its shape, blend type, brightness and tint. Writes fire_uses.json."""
import glob, os, re, json, sys, collections
import numpy as np
from multiprocessing import Pool
here = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, here)
import graph
root = here + '/../../forward-effects-20261228/vfx'
sys.argv = [sys.argv[0], root, 'png']
exec(open(here + '/balance.py', encoding='utf-8').read().split('\nrows = []')[0])
def read(path):
    name = os.path.basename(path)[7:-4]; rows = []
    try: nodes = graph.load(path)
    except Exception as e: return [dict(effect=name, material='unread ' + str(e))]
    length = nodes[0].props.get('allFrame', 300); rng = np.random.default_rng(1)
    for n in nodes:
        if not isinstance(length, (int, float)): length = 300
        names = [t.decode() for t in re.findall(rb'/([A-Za-z0-9_\-]+)\.ftex', n.raw)]
        if not names: continue
        users = [u for u in nodes if n in u.inputs.values()]
        shape = users[0] if users else None; color = None
        for port in (7, 6, 5, 4):
            if shape is not None and port in shape.inputs and shape.inputs[port] is not n:
                try: color = np.array([ev(shape.inputs[port], Ctx(rng), a, 1000, length * .5, length) for a in (0, 150, 300, 500, 700, 900) for _ in range(4)]); break
                except Exception: continue
        on = None
        if color is not None: on = color[color[:, 3] > .02] if (color[:, 3] > .02).any() else color
        p = n.props
        rows.append(dict(effect=name, material=n.name, shape=shape.name if shape else None, texture=names, blend=p.get('blendType'), light=p.get('hFC08FF2F', p.get('luminance')), low=p.get('hAB96FA51'), tint=None if on is None else on.mean(0).round(3).tolist()))
    return rows
if __name__ == '__main__':
    files = sorted({os.path.basename(f): f for f in glob.glob(root + '/**/*.vfx', recursive=True)}.values())
    with Pool(6) as pool: rows = [r for part in pool.map(read, files, chunksize=20) for r in part]
    json.dump(rows, open(here + '/../fire_uses.json', 'w'), indent=0)
    print(len(files), 'effects', len(rows), 'materials', [r for r in rows if r['material'].startswith('unread')])
    print(collections.Counter(r['material'] for r in rows).most_common(30))
