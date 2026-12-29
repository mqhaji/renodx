"""Exports decompiles of every function that creates an engine render target.

Writes one file per function (retail decompile, then the 2015 dev decompile
when the database maps one) so the creation sites can be read and parsed.

  python -I export.py
"""
import os
import sqlite3

DB_PATH = os.environ.get('MGSV_DECOMP_DB')
if not DB_PATH:
    raise SystemExit('set MGSV_DECOMP_DB to the path to mgsv.db')
DB = 'file:' + DB_PATH.replace('\\', '/') + '?mode=ro'
HERE = os.path.dirname(os.path.abspath(__file__))
db = sqlite3.connect(DB, uri=True)


def address_of(name):
    rows = db.execute('select address from functions where build=1 and name=?', (name,)).fetchall()
    if len(rows) != 1:
        raise SystemExit(f'{name}: {len(rows)} matches')
    return rows[0][0]


def export(address, folder):
    name, dev = db.execute('select name, dev from functions where build=1 and address=?', (address,)).fetchone()
    retail = db.execute('select code from rdecomp where address=?', (address,)).fetchone()
    dev_code = db.execute('select code from decomp where dev=?', (dev,)).fetchone() if dev else None
    safe = (name or f'FUN_{address:x}').replace('::', '.').replace('<', '(').replace('>', ')').replace('*', '')[:120]
    os.makedirs(os.path.join(HERE, folder), exist_ok=True)
    with open(os.path.join(HERE, folder, f'{address:x}_{safe}.c'), 'w', encoding='utf-8') as out:
        out.write(f'// {name} 0x{address:x}\n// ---- retail ----\n{retail[0] if retail else "(none)"}\n')
        out.write(f'// ---- dev ----\n{dev_code[0] if dev_code else "(none)"}\n')
    return name


targets = {
    'create': ['fox::gr::dg::RenderTargetManager::CreateResource'],
}
for folder, names in targets.items():
    for name in names:
        callee = address_of(name)
        export(callee, 'core')
        callers = sorted({row[0] for row in db.execute('select caller from calls where build=1 and callee=?', (callee,))})
        print(name, hex(callee), 'callers', len(callers))
        for caller in callers:
            print('  ', hex(caller), export(caller, folder))
