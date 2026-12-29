"""Compiles every wrapper of the cleaned port with the mod's compiler and flags and compares its instructions with the
game's source compiled the same way (ref/<hash>.asm). python -I port_check.py <port dir> [--diff HASH]"""
import difflib
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import preprocess

ROOT = Path(__file__).resolve().parent.parent
port = Path(sys.argv[1])
show = sys.argv[sys.argv.index("--diff") + 1] if "--diff" in sys.argv else None
ok = 0
wrappers = sorted(port.glob("*_0x*.ps_5_0.hlsl"))
for wrapper in wrappers:
    shader = re.search(r"0x[0-9A-F]{8}", wrapper.name).group(0)
    try:
        new = preprocess.compile_optimized(wrapper, ROOT / "ref" / f"{shader}.new.cso", "main")
    except SystemExit as error:
        print(shader, wrapper.name, "COMPILE FAILED\n", str(error)[:1500])
        continue
    finally:
        (ROOT / "ref" / f"{shader}.new.cso").unlink(missing_ok=True)
    ref = (ROOT / "ref" / f"{shader}.asm").read_text().split("\n")[:-1]
    # The order the constant buffers are declared in follows the source's and changes nothing.
    new, ref = ([l for l in code if "dcl_constantbuffer" not in l] + sorted(l for l in code if "dcl_constantbuffer" in l) for code in (new, ref))
    if new == ref:
        ok += 1
    else:
        changed = sum(1 for d in difflib.ndiff(ref, new) if d[:1] in "+-")
        print(shader, wrapper.name.split("_0x")[0], f"differs: {changed} lines (game {len(ref)}, port {len(new)})")
        if show == shader:
            print("\n".join(l[:130] for l in difflib.unified_diff(ref, new, "game", "port", n=1, lineterm="")))
print(f"{ok} of {len(wrappers)} match")
