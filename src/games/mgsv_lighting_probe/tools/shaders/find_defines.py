"""Finds the build defines of each game shader: compiles its embedded source with subsets of the macros its
conditions test and it does not define, until the instructions match. python -I find_defines.py <game_src dir> [max subset size]
Writes defines.json beside the sources."""
import itertools
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import fxc43

folder = Path(sys.argv[1])
limit = int(sys.argv[2]) if len(sys.argv) > 2 else 3
PLATFORM = {"F_TARGET_PS3", "F_TARGET_PS4", "F_TARGET_XBOX360", "F_TARGET_XBOXONE", "F_TARGET_WIN32"}
result = {}
for path in sorted(folder.glob("*.hlsl")):
    shader = re.search(r"0x[0-9A-F]{8}", path.name).group(0)
    text = path.read_bytes()
    words = text.decode("ascii", "replace")
    tested = set(re.findall(r"^\s*#\s*(?:ifdef|ifndef)\s+(\w+)", words, re.M)) | set(re.findall(r"defined\s*\(?\s*(\w+)", words))
    defined = set(re.findall(r"^\s*#\s*define\s+(\w+)", words, re.M))
    candidates = sorted(tested - defined - PLATFORM)
    game = fxc43.body(fxc43.disassemble((fxc43.DUMP / f"{shader}.ps_5_0.cso").read_bytes()), False)
    found = None
    for size in range(limit + 1):
        for subset in itertools.combinations(candidates, size):
            source = b"".join(b"#define " + d.encode() + b"\n" for d in ("F_TARGET_WIN32",) + subset) + text
            try:
                new = fxc43.body(fxc43.disassemble(fxc43.compile_source(source, path.name, 5, b"ps_main")), False)
            except SystemExit:
                continue
            if new == game:
                found = ["F_TARGET_WIN32", *subset]
                break
        if found:
            break
    result[shader] = {"name": path.name.split("_0x")[0], "defines": found, "candidates": candidates}
    print(shader, path.name.split("_0x")[0], "->", found if found else f"NOT FOUND among {candidates}", flush=True)
(folder / "defines.json").write_text(json.dumps(result, indent=1), encoding="utf8")
print(sum(1 for r in result.values() if r["defines"]), "of", len(result), "matched")
