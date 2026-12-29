"""Dump entities of a .fox2 file, using fox2.py from PT_PC_TOOLS and property names from the
decomp database's string table (MGSV_DECOMP_DB).
python fox2_dump.py <file.fox2> [class-name substring ...]     (no filter: list class names and counts)
"""
import os, re, sqlite3, sys
from collections import Counter
if not os.environ.get('PT_PC_TOOLS'):
    raise SystemExit('set PT_PC_TOOLS to the folder containing fox2.py')
sys.path.insert(0, os.environ['PT_PC_TOOLS'])
import fox2

lookup = fox2.NameLookup()
db_path = os.environ.get('MGSV_DECOMP_DB')
if not db_path:
    raise SystemExit('set MGSV_DECOMP_DB to the path to mgsv.db')
db = sqlite3.connect(f'file:{db_path}?mode=ro', uri=True)
lookup.add_strings(v for (v,) in db.execute('select value from strings where build=1 and length(value) < 80') if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', v))
reader = fox2.Fox2Reader(open(sys.argv[1], 'rb').read(), lookup)
doc = reader.read()
filters = sys.argv[2:]
if not filters:
    print(Counter(e.get('class') or e.get('className') for e in doc['entities']))
    print(list(doc['entities'][0].keys()))
    sys.exit()

def show(v):
    if isinstance(v, float): return f'{v:.6g}'
    if isinstance(v, (list, tuple)): return '[' + ', '.join(show(x) for x in v) + ']'
    if isinstance(v, dict): return '{' + ', '.join(f'{k}: {show(x)}' for k, x in v.items()) + '}'
    return str(v)
for e in doc['entities']:
    cls = e.get('class') or e.get('className') or ''
    if not any(f.lower() in cls.lower() for f in filters): continue
    print(f"== {cls} address {e.get('address')}")
    for section in ('static', 'dynamic', 'staticProperties', 'dynamicProperties', 'properties'):
        for p in e.get(section) or []:
            print(f"   {p.get('name')} ({p.get('type')}{'' if p.get('container') in (None, 'StaticArray') else ' ' + str(p.get('container'))}) = {show(p.get('values', p.get('value')))}")
