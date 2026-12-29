"""Read-only queries over the community MGSV decomp database.

The database's retail build (build=1) places code at the same addresses as the
installed mgsvtpp.exe (3,000 sampled function prefixes matched byte for byte on
2026-11-17), so its names, call graph and retail decompiles apply directly.
Names come from a 2015 dev build and are matched, not proven.

  python -I db.py fn <addr|name> [--dev] [--lines N]
  python -I db.py callers <addr|name>
  python -I db.py callees <addr|name>
  python -I db.py vtable <class-substring>
  python -I db.py strings <like-pattern> [--refs]
  python -I db.py find <name-like-pattern>
  python -I db.py mcp <tool> '<json arguments>'
      Runs a tool from the database's own MCP server (mgsv_mcp.py) without
      registering a server: search, function, global, address, vtable, decomp,
      code_search, call_path, call_tree, hook, hash, before_after, field, sql.
      Examples:
        mcp code_search '{"query": "0x290", "limit": 10}'
        mcp field '{"target": "fox::gr::PluginSunlight+0x88"}'
        mcp before_after '{"target": "0x14020df50"}'
        mcp hook '{"target": "fox::gr::dg::DgDx11::PerformanceEventBegin"}'
"""
import os
import re
import sqlite3
import sys

# Path of the community decompile database
DB = 'file:' + os.environ['MGSV_DECOMP_DB'].replace('\\', '/') + '?mode=ro'
db = sqlite3.connect(DB, uri=True)


def q(sql, *args):
    return db.execute(sql, args).fetchall()


def name_of(address):
    row = q('select name from functions where build=1 and address=?', address)
    return row[0][0] if row and row[0][0] else f'FUN_{address:x}'


def resolve(text):
    if re.fullmatch(r'(0x)?[0-9a-fA-F]{6,}', text):
        return int(text, 16)
    rows = q('select address from functions where build=1 and name=?', text)
    if not rows:
        rows = q('select address from functions where build=1 and name like ? order by length(name) limit 5', f'%{text}%')
    if not rows:
        sys.exit(f'No function matches {text}')
    if len(rows) > 1:
        print('# several matches:', ', '.join(f'{name_of(r[0])} 0x{r[0]:x}' for r in rows), file=sys.stderr)
    return rows[0][0]


def fn(address, dev=False, lines=None):
    row = q('select name, obj, size, dev, source from functions where build=1 and address=?', address)
    name, obj, size, dev_address, source = row[0] if row else (None, None, None, None, None)
    print(f'# {name or "unnamed"} 0x{address:x} size {size} [{obj}] name source {source}')
    code = q('select code from rdecomp where address=?', address)
    text = code[0][0] if code else '(no retail decompile)'
    out = text.splitlines()
    print('\n'.join(out[:lines] if lines else out))
    if dev and dev_address:
        code = q('select code from decomp where dev=?', dev_address)
        if code:
            print('\n# ---- 2015 dev source decompile')
            out = code[0][0].splitlines()
            print('\n'.join(out[:lines] if lines else out))


def main():
    command, *rest = sys.argv[1:]
    flags = {item for item in rest if item.startswith('--')}
    args = [item for item in rest if not item.startswith('--')]
    lines = None
    if '--lines' in flags:
        lines = int(args.pop())
    if command == 'fn':
        fn(resolve(args[0]), dev='--dev' in flags, lines=lines)
    elif command == 'callers':
        address = resolve(args[0])
        for (caller,) in q('select distinct caller from calls where build=1 and callee=? order by caller', address):
            print(f'0x{caller:x} {name_of(caller)}')
    elif command == 'callees':
        address = resolve(args[0])
        for (callee,) in q('select distinct callee from calls where build=1 and caller=? order by callee', address):
            print(f'0x{callee:x} {name_of(callee)}')
    elif command == 'vtable':
        for vftable, name in q("select retail, name from globals where kind='vftable' and name like ? order by name", f'%{args[0]}%'):
            print(f'# 0x{vftable:x} {name}')
            for slot, func in q('select slot, func from vtables where vftable=? order by slot', vftable):
                print(f'  slot {slot:3d} +0x{slot * 8:03x} 0x{func:x} {name_of(func)}')
    elif command == 'strings':
        for address, value in q('select address, value from strings where build=1 and value like ? order by value', args[0]):
            refs = q('select distinct func from strrefs where build=1 and string=?', address) if '--refs' in flags else []
            print(f'0x{address:x} {value!r}' + ('' if not refs else '  <- ' + ', '.join(f'{name_of(r[0])} 0x{r[0]:x}' for r in refs)))
    elif command == 'mcp':
        import importlib.util
        import json
        folder = os.environ.get('MGSV_DECOMP_DIR') or os.path.dirname(os.environ['MGSV_DECOMP_DB'])
        spec = importlib.util.spec_from_file_location('mgsv_mcp', os.path.join(folder, 'mgsv_mcp.py'))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        ref = module.Ref(os.environ['MGSV_DECOMP_DB'])
        result = module.call(ref, args[0], json.loads(args[1]) if len(args) > 1 else {})
        sys.stdout.reconfigure(encoding='utf-8')
        print(json.dumps(result, indent=1, ensure_ascii=False))
    elif command == 'find':
        for address, name, obj in q('select address, name, obj from functions where build=1 and name like ? order by address', args[0]):
            print(f'0x{address:x} {name} [{obj}]')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
