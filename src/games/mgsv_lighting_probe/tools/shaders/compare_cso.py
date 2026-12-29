"""Compares two folders of compiled shaders chunk by chunk (DXBC containers, DXBC or DXIL code).
python -I compare_cso.py <before dir> <after dir>
Prints shaders whose code chunk (SHEX/SHDR/DXIL) differs, and those where only other chunks differ."""
import struct
import sys
from pathlib import Path

CODE = {b"SHEX", b"SHDR", b"DXIL"}
IGNORE = {b"SDBG", b"SPDB", b"ILDB", b"ILDN", b"HASH", b"STAT", b"PRIV", b"VERS"}


def chunks(data: bytes):
    count = struct.unpack_from("<I", data, 28)[0]
    out = {}
    for offset in struct.unpack_from(f"<{count}I", data, 32):
        out[data[offset:offset + 4]] = data[offset + 8:offset + 8 + struct.unpack_from("<I", data, offset + 4)[0]]
    return out


before, after = Path(sys.argv[1]), Path(sys.argv[2])
code_diff, other_diff, missing = [], [], []
for old in sorted(before.glob("*.cso")):
    new = after / old.name
    if not new.exists():
        missing.append(old.name)
        continue
    a, b = chunks(old.read_bytes()), chunks(new.read_bytes())
    if any(a.get(k) != b.get(k) for k in CODE if k in a or k in b):
        code_diff.append(old.name)
    else:
        rest = sorted(k.decode() for k in set(a) | set(b) if k not in IGNORE and k not in CODE and a.get(k) != b.get(k))
        if rest:
            other_diff.append(f"{old.name} ({', '.join(rest)})")
added = sorted(p.name for p in after.glob("*.cso") if not (before / p.name).exists())
print(f"code differs: {len(code_diff)}", *code_diff, sep="\n  ")
print(f"other chunks differ: {len(other_diff)}", *other_diff, sep="\n  ")
print(f"missing after: {missing}; added: {added}")
