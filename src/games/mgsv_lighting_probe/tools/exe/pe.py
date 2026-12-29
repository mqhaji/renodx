"""Read constants from mgsvtpp.exe on disk by virtual address (static file read, not the running process).
python -I pe.py f <va hex> [count]     floats
python -I pe.py u <va hex> [count]     uint32 (hex)
python -I pe.py q <va hex> [count]     uint64 (hex)
python -I pe.py s <va hex>             zero-terminated string
"""
import os, struct, sys
from pathlib import Path
GAME_DIR = Path(os.environ.get('MGSV_GAME_DIR', '.'))
EXE = GAME_DIR / 'mgsvtpp.exe'
data = open(EXE, 'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe + 6)[0]
opt = struct.unpack_from('<H', data, pe + 20)[0]
base = struct.unpack_from('<Q', data, pe + 24 + 24)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + i * 40
    name = data[o:o + 8].rstrip(b'\0').decode('latin1')
    vsize, va, rsize, raw = struct.unpack_from('<IIII', data, o + 8)
    secs.append((name, base + va, vsize, raw, rsize))
def off(va):
    for name, start, vsize, raw, rsize in secs:
        if start <= va < start + max(vsize, rsize):
            if va - start >= rsize:
                raise SystemExit(f'{va:x} is in {name} past its raw data')
            return raw + va - start
    raise SystemExit(f'{va:x} not in any section')
def read(va, fmt):
    return struct.unpack_from(fmt, data, off(va))
if __name__ == '__main__':
    kind, va = sys.argv[1], int(sys.argv[2], 16)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    if kind == 'f':
        print(', '.join(f'{x:.9g}' for x in read(va, f'<{n}f')))
    elif kind == 'u':
        print(', '.join(f'0x{x:08x}' for x in read(va, f'<{n}I')))
    elif kind == 'q':
        print(', '.join(f'0x{x:016x}' for x in read(va, f'<{n}Q')))
    elif kind == 's':
        o = off(va); print(data[o:data.index(b'\0', o)].decode('latin1'))
    elif kind == 'secs':
        for s in secs: print(s[0], hex(s[1]), hex(s[2]), hex(s[3]), hex(s[4]))
