"""check_all.py [--jobs N] [name part...] : compiles the mod's fxc shaders with the build's flags and compares their
instructions with baseline/ (the build of the last commit). Prints those that differ. Declaration order is ignored."""
import difflib, os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
SRC = Path(__file__).resolve().parents[3] / 'mgsv'
RENODX_ROOT = Path(os.environ.get('RENODX_ROOT') or Path(__file__).resolve().parents[5])
FXC = os.environ.get('FXC_PATH') or str(RENODX_ROOT / 'bin' / 'fxc.exe')
parts = [a for a in sys.argv[1:] if not a.startswith('--')]
work = Path(tempfile.mkdtemp())


def canonical(line):
    # The compiler may write the two operands of a sum, product, min or max either way round.
    m = re.match(r'(\s*)(add|mul|max|min|mad|dp[234]|iadd|and|or)(_sat)? (.*)$', line)
    if not m: return line
    ops = re.split(r', (?![^()]*\))', m.group(4))
    return f"{m.group(1)}{m.group(2)}{m.group(3) or ''} " + ', '.join([ops[0]] + sorted(ops[1:3]) + ops[3:])


def listing(cso):
    out = work / (cso.stem + '.' + str(abs(hash(str(cso)))) + '.lst')
    subprocess.run([FXC, '/nologo', '/dumpbin', '/Fc', str(out), str(cso)], capture_output=True, check=True)
    lines = [re.sub(r'\s*//.*$', '', l).rstrip() for l in out.read_text(errors='replace').split('\n')]
    lines = [canonical(l) for l in lines if l.strip()]
    return sorted(l for l in lines if l.startswith('dcl_')) + [l for l in lines if not l.startswith('dcl_')]


def check(path):
    stage = re.search(r'\.([a-z]s)_5_0\.hlsl$', path.name)
    if not stage: return None
    m = re.search(r'(0x[0-9A-F]{8})', path.name)
    name = m.group(1) if m else path.name.split('.')[0]
    base = ROOT / 'baseline' / (name + '.cso')
    if not base.exists(): return (name, 'no baseline', '')
    out = work / (name + '.cso')
    r = subprocess.run([FXC, str(path), '-T', stage.group(1) + '_5_0', '/D', '__SHADER_TARGET_MAJOR=5', '/D', '__SHADER_TARGET_MINOR=0', '/Gec', '/nologo', '/O3', '/Qstrip_reflect', '-E', 'main', '-Fo', str(out)], capture_output=True, text=True, errors='replace')
    if r.returncode: return (name, 'FAILED', '\n'.join(l for l in (r.stdout + r.stderr).splitlines() if 'error' in l)[:1500])
    if out.read_bytes() == base.read_bytes(): return (name, 'same bytes', '')
    a, b = listing(base), listing(out)
    if a == b: return (name, 'same instructions', '')
    d = [l for l in difflib.ndiff(a, b) if l[:1] in '+-']
    return (name, f'DIFFERS {len(d)} lines ({len(a)} to {len(b)})', '\n'.join(d[:8]))


files = [p for p in sorted(SRC.rglob('*_5_0.hlsl')) if not parts or any(q in str(p) for q in parts)]
with ThreadPoolExecutor(8) as pool: results = [r for r in pool.map(check, files) if r]
counts = {}
for n, s, d in results:
    counts[s.split(' ')[0] + (' ' + s.split(' ')[1] if s.startswith(('same', 'no')) else '')] = counts.get(s.split(' ')[0] + (' ' + s.split(' ')[1] if s.startswith(('same', 'no')) else ''), 0) + 1
    if not s.startswith('same'): print(n, s, '\n' + d if d else '')
print(counts)
