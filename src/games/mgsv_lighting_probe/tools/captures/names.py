"""Names engine StringId hashes by StrCode64, which verifies itself.

Candidates: the short names of the decomp database's resident render target
globals, its StrCode dictionary (hashes table) and every string in the exe.
A candidate counts only when StrCode64 of its text equals the hash, so a
mislabeled database global cannot mislabel a target (one did:
0x1429E6B30 is not GBUFFER_VELOCITY at runtime).
"""
import os
import sqlite3
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'exe'))
from strcode import strcode64  # noqa: E402

MASK = 0xFFFFFFFFFFFF


def load():
    db_path = os.environ.get('MGSV_DECOMP_DB')
    if not db_path:
        raise SystemExit('set MGSV_DECOMP_DB to the path to mgsv.db')
    db = sqlite3.connect('file:' + db_path.replace('\\', '/') + '?mode=ro', uri=True)
    names = {}
    candidates = [name.rsplit('::', 1)[1] for (name,) in db.execute("select name from globals where name like '%resident::rendertarget::%'")]
    candidates += [text for (text,) in db.execute('select distinct value from strings') if text and len(text) <= 200]
    for text in candidates:
        names.setdefault(strcode64(text) & MASK, text)
    for value, text in db.execute('select hash, string from hashes where bits = 64'):
        if strcode64(text) & MASK == value & MASK:
            names.setdefault(value & MASK, text)
    return names


def engine_table(folder, manifest):
    """The capture's engine render targets with manifest resource ids.

    Captures from the fixed probe carry the table; older ones use the
    exe/peek.py dump beside the manifest, joined by texture pointer.
    """
    import json
    import os
    table = manifest.get('engine_render_targets')
    if table:
        return table
    external = os.path.join(folder, 'engine-targets.json')
    if not os.path.exists(external):
        raise SystemExit(f'{folder}: no engine render target table; run exe/peek.py <pid> {external}')
    by_pointer = {description.get('pointer'): int(key) for key, description in manifest['resources'].items()}
    table = json.load(open(external, encoding='utf-8'))['entries']
    for target in table:
        target['resource'] = by_pointer.get(target['texture_pointer'], 0)
    return table


if __name__ == '__main__':
    # python -I names.py <capture folder> ... writes ../target-names.json: every
    # target hash in those captures with its verified name and inferred role.
    import json
    import os
    here = os.path.dirname(os.path.abspath(__file__))
    labels = json.load(open(os.path.join(here, '..', 'target-labels.json'), encoding='utf-8'))['labels']
    verified = load()
    out = {}
    for folder in sys.argv[1:]:
        manifest = json.load(open(os.path.join(folder, 'manifest.json'), encoding='utf-8'))
        for target in engine_table(folder, manifest):
            value = int(target['name_hash'], 16) & MASK
            key = f'0x{value:012X}'
            out[key] = {key: text for key, text in (('name', verified.get(value)), ('role', labels.get(key))) if text}
    with open(os.path.join(here, '..', 'target-names.json'), 'w', encoding='utf-8') as handle:
        json.dump(out, handle, indent=1, sort_keys=True)
    print(json.dumps({'targets': len(out), 'named': sum(1 for item in out.values() if 'name' in item), 'roles': sum(1 for item in out.values() if 'role' in item)}))
