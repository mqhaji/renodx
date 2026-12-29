"""Parse a TWPF (weather parameters) file, layout as read by tpp::weather::ParametersFile (SearchParameter 0x140533cd0,
SearchWeather 0x140533d70, GetValue 0x140533200, version 1 branch).
python -I twpf.py <file.twpf> [param id hex ...]     dump the given parameters (all if none)
python -I twpf.py <file.twpf> --summary               list parameter ids, types and tag names
"""
import struct, sys

TYPES = {0: 'u8', 1: 'float', 2: 'vec3', 3: 'id64', 4: 'path64'}

def parse(path):
    d = open(path, 'rb').read()
    assert d[:7] == b'TWPFwin', d[:8]
    root = struct.unpack_from('<I', d, 8)[0]
    ngroups = struct.unpack_from('<H', d, root)[0]
    out = {}
    def cstr(o):
        if not 0 < o < len(d): return f'@{o:x}'
        e = d.index(b'\0', o)
        s = d[o:e]
        return s.decode('latin1') if s and all(32 <= c < 127 for c in s) else f'@{o:x}'
    for g in range(ngroups):
        go = struct.unpack_from('<I', d, root + 4 + g * 4)[0]
        nparams, cat = struct.unpack_from('<HB', d, go)
        for p in range(nparams):
            po = struct.unpack_from('<I', d, go + 4 + p * 4)[0]
            ntags, typ, pid = struct.unpack_from('<BBH', d, po)
            tags = []
            for t in range(ntags):
                to = struct.unpack_from('<I', d, po + 4 + t * 4)[0]
                name_off, nweather, tag_id = struct.unpack_from('<IBB', d, to)
                weathers = []
                for w in range(nweather):
                    wo = struct.unpack_from('<I', d, to + 8 + w * 4)[0]
                    wid, _, nkeys = struct.unpack_from('<BBH', d, wo)
                    keys = []
                    for k in range(nkeys):
                        ko = struct.unpack_from('<I', d, wo + 4 + k * 4)[0]
                        minutes = struct.unpack_from('<H', d, ko)[0]
                        if typ == 0: v = d[ko + 4]
                        elif typ == 1: v = struct.unpack_from('<f', d, ko + 4)[0]
                        elif typ == 2: v = struct.unpack_from('<3f', d, ko + 4)
                        else: v = struct.unpack_from('<Q', d, ko + 4)[0]
                        keys.append((minutes, v))
                    weathers.append((wid, keys))
                tags.append((tag_id, cstr(name_off), weathers))
            out[pid] = (typ, tags)
    return out

def fmt(v):
    if isinstance(v, float): return f'{v:.6g}'
    if isinstance(v, tuple): return '(' + ', '.join(f'{x:.5g}' for x in v) + ')'
    if isinstance(v, int) and v > 255: return f'0x{v:x}'
    return str(v)

if __name__ == '__main__':
    params = parse(sys.argv[1])
    if '--summary' in sys.argv:
        tags = {}
        for pid, (typ, ts) in sorted(params.items()):
            print(f'0x{pid:03x} {TYPES.get(typ, typ)} tags {[t[0] for t in ts]}')
            for t in ts: tags[t[0]] = t[1]
        print('tags:', tags)
        sys.exit()
    want = [int(x, 16) for x in sys.argv[2:]] or sorted(params)
    for pid in want:
        if pid not in params:
            print(f'0x{pid:03x}: not in file'); continue
        typ, tags = params[pid]
        print(f'== 0x{pid:03x} {TYPES.get(typ, typ)}')
        for tag_id, name, weathers in tags:
            for wid, keys in weathers:
                ks = ', '.join(f'{m // 60:02d}:{m % 60:02d} {fmt(v)}' for m, v in sorted(keys))
                print(f'  tag {tag_id} {name:24s} weather {wid}: {ks}')


def evaluate(keys, minutes):
    """Value at a time of day, as GetValue 0x140533200 does: linear between the neighboring keys, wrapping at 24 h."""
    keys = sorted(keys)
    if len(keys) == 1: return keys[0][1]
    before = [k for k in keys if k[0] <= minutes]
    after = [k for k in keys if k[0] > minutes]
    a = before[-1] if before else (keys[-1][0] - 1440, keys[-1][1])
    b = after[0] if after else (keys[0][0] + 1440, keys[0][1])
    if a[0] == b[0]: return a[1]
    f = (minutes - a[0]) / (b[0] - a[0])
    if isinstance(a[1], tuple): return tuple(x + (y - x) * f for x, y in zip(a[1], b[1]))
    return a[1] + (b[1] - a[1]) * f


def table(path, pids, tag=0, times=(0, 330, 365, 392, 451, 600, 737, 900, 1024, 1067, 1095, 1134)):
    """Rows: parameter and weather; columns: times of day."""
    params = parse(path)
    print('param weather ' + ' '.join(f'{t // 60:02d}:{t % 60:02d}'.rjust(7) for t in times))
    for pid in pids:
        if pid not in params:
            print(f'0x{pid:03x} not in file'); continue
        typ, tags = params[pid]
        for tag_id, name, weathers in tags:
            if tag_id != tag: continue
            rows = {}
            for wid, keys in weathers:
                rows[wid] = tuple(evaluate(keys, t) for t in times)
            done = set()
            for wid in sorted(rows):
                if wid in done: continue
                same = [w for w in sorted(rows) if rows[w] == rows[wid]]
                done.update(same)
                print(f"0x{pid:03x} w{','.join(map(str, same)):9s} " + ' '.join(('/'.join(f'{x:.3g}' for x in v) if isinstance(v, tuple) else f'{v:7.4g}') for v in rows[wid]))
