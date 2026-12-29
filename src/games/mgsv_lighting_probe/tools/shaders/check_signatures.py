"""Compares the input and output signatures of every port with the game's shader of the same hash: name, index, declared
components, register and type. Added outputs are listed, not counted as faults. python -I check_signatures.py [dir of .cso]"""
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

RENODX_ROOT = Path(os.environ.get("RENODX_ROOT") or Path(__file__).resolve().parents[5])
FXC = os.environ.get("FXC_PATH") or str(RENODX_ROOT / "bin" / "fxc.exe")
DUMP = Path(os.environ.get("MGSV_SHADER_DUMP") or Path(os.environ.get("MGSV_GAME_DIR", ".")) / "renodx-dev" / "dump")
ENV = dict(os.environ, MSYS2_ARG_CONV_EXCL="*")
ports = Path(sys.argv[1])


def signatures(cso: Path):
    with tempfile.TemporaryDirectory() as folder:
        copy = Path(folder) / "s.cso"
        copy.write_bytes(cso.read_bytes())
        text = subprocess.run([FXC, "/nologo", "/dumpbin", str(copy)], capture_output=True, env=ENV).stdout.decode("ascii", "replace")
    found = {}
    for kind in ("Input", "Output"):
        section = re.search(rf"// {kind} signature:(.*?)\n//\s*\r?\n//\s*\r?\n|// {kind} signature:(.*?)\nps_|// {kind} signature:(.*?)\nvs_", text, re.S)
        rows = set()
        for line in (next(g for g in section.groups() if g) if section else "").splitlines():
            m = re.match(r"//\s+(\w+)\s+(\d+)\s+([xyzw ]*?)\s+(\d+|oDepth)\s+(\w+)\s+(\w+)", line)
            if m:
                rows.add((m[1].upper(), m[2], m[3].strip(), m[4], m[6]))
        found[kind] = rows
    return found


def check(cso: Path):
    match = re.search(r"0x[0-9A-F]{8}", cso.name)
    game = next(iter(DUMP.glob(f"{match[0]}.*.cso")), None) if match else None
    if not game:
        return None
    ours, theirs = signatures(cso), signatures(game)
    lines = [f"input: ours {sorted(ours['Input'] - theirs['Input'])} game {sorted(theirs['Input'] - ours['Input'])}"] if ours["Input"] != theirs["Input"] else []
    if theirs["Output"] - ours["Output"]:
        lines.append(f"output: ours {sorted(ours['Output'] - theirs['Output'])} game {sorted(theirs['Output'] - ours['Output'])}")
    return match[0], len(theirs["Input"]) + len(theirs["Output"]), len(ours["Output"] - theirs["Output"]), lines


with ThreadPoolExecutor(12) as pool:
    results = [r for r in pool.map(check, sorted(ports.glob("*.cso"))) if r]
for shader, _, _, lines in results:
    for line in lines:
        print(shader, line)
print(f"{len(results)} ports compared, {sum(bool(r[3]) for r in results)} differ, {sum(r[2] > 0 for r in results)} add outputs, "
      f"{sum(r[1] == 0 for r in results)} with no signature read")
