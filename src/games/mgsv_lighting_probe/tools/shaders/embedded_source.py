"""Extracts the preprocessed source that the game's shaders carry in their debug data (DXBC chunk SDBG).
python -I embedded_source.py <out dir> <0xHASH.stage> [...]     e.g. 0x08292A5E.ps_5_0   ("all-lights" for lighting/native)
The compiler stored each shader's whole file after includes (D3D10_SHADER_DEBUG_INFO); CompileFlags there is 0x505."""
import os
import re
import struct
import sys
from pathlib import Path

MGSV_DIR = Path(__file__).resolve().parents[3] / "mgsv"
DUMP = Path(os.environ.get("MGSV_SHADER_DUMP") or Path(os.environ.get("MGSV_GAME_DIR", ".")) / "renodx-dev" / "dump")
NATIVE = MGSV_DIR / "lighting" / "native"


def source(cso: bytes):
    count = struct.unpack_from("<I", cso, 28)[0]
    for offset in struct.unpack_from(f"<{count}I", cso, 32):
        if cso[offset:offset + 4] == b"SDBG":
            chunk = cso[offset + 8:offset + 8 + struct.unpack_from("<I", cso, offset + 4)[0]]
            # D3D10_SHADER_DEBUG_INFO: 21 UINTs; Files is the 6th, FileInfo the 7th, StringOffset the last. Offsets
            # count from the end of the header; a file entry is name, name length, data, data length in the strings.
            header = struct.unpack_from("<21I", chunk, 0)
            base, files, file_info, strings = header[0], header[5], header[6], header[20]
            if files != 1:
                raise SystemExit(f"{files} files in the debug data")
            _, _, data, length = struct.unpack_from("<4I", chunk, base + file_info)
            text = chunk[base + strings + data:base + strings + data + length]
            # Comments are Japanese in two encodings. This compiler fails on them outside a Japanese system, so
            # every non-ASCII byte becomes "?", and a comment line that then ends in a backslash gets a space.
            text = bytes(63 if c > 127 else c for c in text)
            return text.replace(b"\\\r\n", b"\\ \r\n").replace(b"\\\n", b"\\ \n")
    return None


if __name__ == "__main__":
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    names = sys.argv[2:]
    if names == ["all-lights"]:
        names = [re.search(r"(.+)_(0x[0-9A-F]{8})\.(ps_5_0)", p.name).expand(r"\2.\3 \1").split() for p in sorted(NATIVE.glob("*_0x*.hlsl"))]
    else:
        names = [[n, n] for n in names]
    for key, label in names:
        text = source((DUMP / f"{key}.cso").read_bytes())
        if text is None:
            print(key, "no embedded source")
            continue
        (out / f"{label}_{key}.hlsl").write_bytes(text)
        print(key, label, len(text), "bytes", text.count(b"\n"), "lines")
