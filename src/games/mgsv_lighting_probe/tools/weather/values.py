"""Compact per-weather value summary of every parameter in the three shipped weather files (default tag).

  set MGSV_GAMEDATA_DIR=<extracted gamedata>
  python -I values.py > ../VALUES.txt

Per id and location: per weather type, the single value when constant over the day, else min..max over the keys
with the noon value. Other tags that override the parameter are listed by name.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import twpf  # noqa: E402

GAMEDATA = os.environ.get('MGSV_GAMEDATA_DIR')
if not GAMEDATA:
    raise SystemExit('set MGSV_GAMEDATA_DIR to the extracted gamedata folder')


def path_of(loc):
    return os.path.join(GAMEDATA, 'Assets', 'tpp', 'pack', 'location', loc, 'pack_common', f'{loc}_common.fpk_',
                        'Assets', 'tpp', 'level', 'location', loc, 'block_common', f'{loc}_climateSettings_dx11.twpf')


def short(v):
    if isinstance(v, tuple):
        return '(' + ' '.join(f'{x:.4g}' for x in v) + ')'
    if isinstance(v, float):
        return f'{v:.5g}'
    return hex(v) if isinstance(v, int) and v > 255 else str(v)


files = {loc: twpf.parse(path_of(loc)) for loc in ('afgh', 'mafr', 'mtbs')}
ids = sorted(set().union(*[set(f) for f in files.values()]))
for pid in ids:
    print(f'== 0x{pid:03x}')
    for loc, params in files.items():
        if pid not in params:
            print(f'  {loc}: not in file')
            continue
        typ, tags = params[pid]
        parts = []
        others = []
        for tag_id, name, weathers in tags:
            if tag_id != 0:
                others.append(name)
                continue
            for wid, keys in weathers:
                values = [v for _, v in sorted(keys)]
                if all(v == values[0] for v in values):
                    parts.append(f'w{wid} {short(values[0])}')
                elif isinstance(values[0], tuple) or isinstance(values[0], int):
                    parts.append(f'w{wid} noon {short(twpf.evaluate(keys, 737))} midnight {short(twpf.evaluate(keys, 0))} ({len(keys)} keys)')
                else:
                    parts.append(f'w{wid} {short(min(values))}..{short(max(values))} noon {short(twpf.evaluate(keys, 737))} midnight {short(twpf.evaluate(keys, 0))}')
        print(f'  {loc} {twpf.TYPES.get(typ, typ)}: ' + '; '.join(parts))
        if others:
            print(f'    other tags: {", ".join(others)}')
