"""Reads the running game from outside: where every brush tree is placed, and what stands there now.
  python -I trees.py <label>"""
import os, sys, struct, collections, importlib.util
if not os.environ.get('MGSV_ENGINE_LOG'):
    raise SystemExit('set MGSV_ENGINE_LOG to the path to engine_log.py')
spec = importlib.util.spec_from_file_location('engine_log', os.environ['MGSV_ENGINE_LOG'])
e = importlib.util.module_from_spec(spec); spec.loader.exec_module(e)
g = e.Game(e.find_pid()); BASE = 0x140000000
def objects(number_rva, size):
    n = g.u32(BASE + number_rva); scene = g.u64(BASE + 0x2B73298)
    while scene:
        a = g.u64(g.u64(g.u64(scene + 0x30) + (n - 1) * 8))
        while a:
            d = g.read(a, size)
            if not d: break
            yield a, d
            a = struct.unpack_from('<Q', d, 0x18)[0]
        scene = g.u64(scene)
units = collections.defaultdict(list)   # placement records -> the streams that show them
for a, d in objects(0x29FED38, 0x120):
    records, states = struct.unpack_from('<Q', d, 0x68)[0], struct.unpack_from('<Q', d, 0xB0)[0]
    count = struct.unpack_from('<I', d, 0xBC)[0]
    s = g.read(states, count * 16) if count else b''
    if s is None: continue
    units[records].append(dict(mode=struct.unpack_from('<I', d, 0x80)[0], count=count, origin=struct.unpack_from('<3f', d, 0xF0), shown=[not s[i * 16] & 1 for i in range(count)], alpha=[s[i * 16 + 1] for i in range(count)], scale=struct.unpack_from('<2f', d, 0x100), file=g.u64(g.u64(a + 0x50))))
trees = {r: v for r, v in units.items() if any(s['mode'] == 3 for s in v) or all(s['count'] and not any(s['shown']) for s in v)}
models = collections.defaultdict(list)
for a, d in objects(0x29E51B4, 0x1F0):
    x, y, z = struct.unpack_from('<3f', d, 0x70); models[(round(x, 1), round(z, 1))].append((x, y, z, struct.unpack_from('<I', d, 0x1B4)[0] >> 17, struct.unpack_from('<H', d, 0xF8)[0], struct.unpack_from('<I', d, 0x1A4)[0]))
def near(x, y, z):
    return [m for i in (-.1, 0, .1) for k in (-.1, 0, .1) for m in models.get((round(x + i, 1), round(z + k, 1)), []) if abs(m[0] - x) < .02 and abs(m[2] - z) < .02 and abs(m[1] - y) < .5]
import json; placed = []; total = collections.Counter(); kinds = collections.Counter(); lost = []
for r, streams in trees.items():
    s = streams[0]; data = g.read(r, s['count'] * 24)
    if not data: total['unread'] += s['count']; continue
    kinds[(len(streams), tuple(sorted(t['mode'] for t in streams)), len({t['count'] for t in streams}))] += 1
    for i in range(s['count']):
        y, x, z = struct.unpack_from('<fhh', data, i * 24); x = x / 255 + s['origin'][0]; z = z / 255 + s['origin'][2]; y += s['origin'][1]
        placed.append((x, y, z, hex(r))); real = bool(near(x, y, z)); clone = any(t['shown'][i] for t in streams)
        total[('model' if real else '') + (' stream' if clone else '') or 'nothing'] += 1
        if not real and not clone: lost.append((x, y, z))
print(sys.argv[1], 'streams', sum(map(len, units.values())), 'tree units', len(trees), 'streams per unit (count, modes, distinct counts)', dict(kinds))
print('  placements', sum(total.values()), dict(total), 'fully hidden non-tree streams', sum(1 for r, v in units.items() if r not in trees for s in v if s['count'] and not any(s['shown'])))
json.dump(placed, open(sys.argv[2], 'w')) if len(sys.argv) > 2 else None
