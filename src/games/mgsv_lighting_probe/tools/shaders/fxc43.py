"""Compiles HLSL with the compiler the game's shaders were built with (D3DCompiler_43.dll, 9.29.952.3111) and
compares the instructions with the game's shader.
python -I fxc43.py <source.hlsl> <0xHASH> [--flags N] [--entry name] [--define NAME]... [--diff]   (flags: D3DCOMPILE bits; default DEBUG|SKIP_OPTIMIZATION)
"""
import ctypes
import difflib
import os
import re
import sys
from ctypes import POINTER, byref, c_char_p, c_size_t, c_uint, c_void_p
from pathlib import Path

DUMP = Path(os.environ.get("MGSV_SHADER_DUMP") or Path(os.environ.get("MGSV_GAME_DIR", ".")) / "renodx-dev" / "dump")
WORK = Path(__file__).resolve().parent.parent / "work"
dll = ctypes.WinDLL(os.environ.get("D3DCOMPILER_43_DLL", "D3DCompiler_43.dll"))


class Blob:
    def __init__(self, pointer):
        self.pointer = pointer
        self.vtable = ctypes.cast(ctypes.cast(pointer, POINTER(c_void_p))[0], POINTER(c_void_p))

    def bytes(self):
        get_pointer = ctypes.WINFUNCTYPE(c_void_p, c_void_p)(self.vtable[3])
        get_size = ctypes.WINFUNCTYPE(c_size_t, c_void_p)(self.vtable[4])
        return ctypes.string_at(get_pointer(self.pointer), get_size(self.pointer))


def compile_source(source: bytes, name: str, flags: int, entry: bytes = b"main"):
    code, errors = c_void_p(), c_void_p()
    dll.D3DCompile.argtypes = [c_char_p, c_size_t, c_char_p, c_void_p, c_void_p, c_char_p, c_char_p, c_uint, c_uint, POINTER(c_void_p), POINTER(c_void_p)]
    hr = dll.D3DCompile(source, len(source), name.encode(), None, None, entry, b"ps_5_0", flags, 0, byref(code), byref(errors))
    message = Blob(errors).bytes().decode(errors="replace") if errors else ""
    if hr != 0:
        raise SystemExit(f"compile failed {hr & 0xffffffff:#x}\n" + "\n".join(l for l in message.replace("\0", "").splitlines() if "warning X" not in l))
    return Blob(code).bytes()


def disassemble(code: bytes):
    text = c_void_p()
    dll.D3DDisassemble.argtypes = [c_char_p, c_size_t, c_uint, c_char_p, POINTER(c_void_p)]
    hr = dll.D3DDisassemble(code, len(code), 0, None, byref(text))
    if hr != 0:
        raise SystemExit(f"disassemble failed {hr & 0xffffffff:#x}")
    return Blob(text).bytes().decode(errors="replace")


def body(listing: str, names: bool):
    lines = []
    for line in listing.replace("\r", "").split("\n"):
        if line.startswith("//") or line.startswith("#line") or not line.strip():
            continue
        lines.append(line.rstrip() if names else re.sub(r"\s*//.*$", "", line).rstrip())
    return lines


if __name__ == "__main__":
    args = sys.argv[1:]
    flags = 1 | 4  # D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION
    if "--flags" in args:
        flags = int(args[args.index("--flags") + 1], 0)
    source, shader = Path(args[0]), args[1]
    entry = args[args.index("--entry") + 1].encode() if "--entry" in args else b"main"
    defines = b"".join(b"#define " + args[i + 1].encode() + b"\n" for i, x in enumerate(args) if x == "--define")
    new = disassemble(compile_source(defines + source.read_bytes(), source.name, flags, entry))
    old = disassemble((DUMP / f"{shader}.ps_5_0.cso").read_bytes())
    WORK.mkdir(exist_ok=True)
    (WORK / f"{shader}.new43.asm").write_text(new, encoding="utf8")
    (WORK / f"{shader}.old43.asm").write_text(old, encoding="utf8")
    a, b = body(old, False), body(new, False)
    changed = sum(1 for d in difflib.ndiff(a, b) if d[:1] in "+-")
    if "--diff" in args:
        for d in difflib.unified_diff(body(old, True), body(new, True), "game", "new", n=2, lineterm=""):
            print(d[:150])
    print(f"{shader} {'MATCH' if a == b else 'differs: ' + str(changed) + ' lines'} (game {len(a)}, new {len(b)} instructions)")
