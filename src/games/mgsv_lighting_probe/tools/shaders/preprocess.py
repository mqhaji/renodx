"""For every shader in game_src/defines.json: preprocesses its embedded source with its defines (pp/<name>_<hash>.hlsl,
no line directives or blank lines) and compiles it with the mod's compiler and flags (ref/<hash>.asm, instructions only).
The ref listing is what a cleaned port has to equal. python -I preprocess.py"""
import json
import os
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RENODX_ROOT = Path(os.environ.get("RENODX_ROOT") or Path(__file__).resolve().parents[5])
FXC = os.environ.get("FXC_PATH") or str(RENODX_ROOT / "bin" / "fxc.exe")
ENV = dict(os.environ, MSYS2_ARG_CONV_EXCL="*")


def instructions(cso: Path):
    listing = cso.with_suffix(".lst")
    subprocess.run([FXC, "/nologo", "/dumpbin", "/Fc", str(listing), str(cso)], capture_output=True, env=ENV, check=True)
    lines = [re.sub(r"\s*//.*$", "", l).rstrip() for l in listing.read_text(errors="replace").replace("\r", "").split("\n")]
    listing.unlink()
    return [l for l in lines if l.strip() and not l.startswith("#line")]


def compile_optimized(source: Path, out: Path, entry: str, defines=()):
    args = [FXC, str(source), "-T", "ps_5_0", "/nologo", "/O3", "/Qstrip_reflect", "-E", entry, "-Fo", str(out)]
    for d in defines:
        args += ["/D" + d]  # a trailing "/D NAME" pair is dropped by this fxc
    run = subprocess.run(args, capture_output=True, text=True, errors="replace", env=ENV)
    if run.returncode != 0:
        raise SystemExit(f"{source.name}: " + "\n".join(l for l in (run.stdout + run.stderr).replace("\0", "").splitlines() if "warning X" not in l)[:2000])
    return instructions(out)


if __name__ == "__main__":
    table = json.loads((ROOT / "game_src" / "defines.json").read_text(encoding="utf8"))
    (ROOT / "pp").mkdir(exist_ok=True)
    (ROOT / "ref").mkdir(exist_ok=True)
    for path in sorted((ROOT / "game_src").glob("*.hlsl")):
        shader = re.search(r"0x[0-9A-F]{8}", path.name).group(0)
        defines = table[shader]["defines"]
        out = ROOT / "pp" / path.name.replace(".ps_5_0", "")
        args = [FXC, str(path), "/nologo", "/P", str(out)]
        for d in defines:
            args += ["/D" + d]  # a trailing "/D NAME" pair is dropped by this fxc
        subprocess.run(args, capture_output=True, env=ENV, check=True)
        text = out.read_text(errors="replace").replace("\r", "")
        out.write_text("\n".join(l.rstrip() for l in text.split("\n") if l.strip() and not l.startswith("#line")) + "\n", encoding="ascii", errors="replace")
        body = compile_optimized(path, ROOT / "ref" / f"{shader}.cso", "ps_main", defines)
        (ROOT / "ref" / f"{shader}.asm").write_text("\n".join(body) + "\n", encoding="ascii")
        (ROOT / "ref" / f"{shader}.cso").unlink()
        print(shader, path.name.split("_0x")[0], len(out.read_text().split("\n")), "lines preprocessed,", len(body), "optimized instructions")
