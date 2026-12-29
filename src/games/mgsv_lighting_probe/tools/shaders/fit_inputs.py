"""fit_inputs.py <old tree> <new .cso dir> <out tree> : a copy of the old material ports whose inputs are declared as the game declares
them, so that the probe, which refuses another input layout, can load them. Only the declared widths change; the instructions are compared."""
import re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent)); import preprocess
old, new, out = map(Path, sys.argv[1:4])
shutil.rmtree(out, ignore_errors=True); shutil.copytree(old, out)
ROW = re.compile(r"//\s+(\w+)\s+(\d+)\s+([xyzw ]*?)\s+(\d+)\s+(\w+)\s+(\w+)")
def inputs(cso):
    text = subprocess.run([preprocess.FXC, '/nologo', '/dumpbin', str(cso)], capture_output=True, text=True, errors='replace', env=preprocess.ENV).stdout
    rows = []
    for l in text.split('// Input signature:')[1].split('// Output signature:')[0].splitlines():
        m = ROW.match(l)
        if m: rows.append((m[1].upper() + m[2], len(m[3].strip()), m[4], m[6]))
    return rows
def compile_port(p, folder):
    cso = folder / (p.stem + '.cso')
    r = subprocess.run([preprocess.FXC, str(p), '-T', 'ps_5_0', '/D', '__SHADER_TARGET_MAJOR=5', '/D', '__SHADER_TARGET_MINOR=0', '/Gec', '/nologo', '/O3', '/Qstrip_reflect', '-E', 'main', '-Fo', str(cso)], capture_output=True, text=True, errors='replace', env=preprocess.ENV)
    return cso if not r.returncode else sys.exit(r.stdout + r.stderr)
def one(p):
    h = re.search('0x[0-9A-F]{8}', p.name)[0]
    want = {r[0]: r for r in inputs(new / f'{h}.cso')}
    text = p.read_bytes().decode('utf-8'); at = text.index('void main('); head, main = text[:at], text[at:]
    end = main.index('{')
    widened = []
    declared = re.compile(r'(?m)^(\s*)(?:linear )?float(\d?) (\w+) : ([A-Za-z_]+)(\d*)')
    def fix(m):
        name = m[4].upper() + (m[5] or '0')
        if 'TARGET' in name: return m[0]
        width, had = want[name][1], int(m[2] or 1)
        if width == had: return m[0]
        widened.append(f"  float{had} {m[3]} = 0.0;\n  {m[3]}.{'xyzw'[:width]} = game_{m[3]};\n")
        return f"{m[1]}float{width if width > 1 else ''} game_{m[3]} : {m[4]}{m[5]}"
    main = declared.sub(fix, main[:end]) + '{\n' + ''.join(widened) + main[end + 1:]
    target = out / 'materials/native' / p.name; target.write_bytes((head + main).encode('utf-8'))
    a, b = compile_port(p, tmp_old), compile_port(target, tmp_new)
    code = [[l for l in preprocess.instructions(c) if not l.strip().startswith('dcl_input')] for c in (a, b)]
    return h, code[0] == code[1], inputs(b) == inputs(new / f'{h}.cso')
tmp_old, tmp_new = out.parent / 'fit_old', out.parent / 'fit_new'
for t in (tmp_old, tmp_new): t.mkdir(exist_ok=True)
files = [p for p in sorted((old / 'materials/native').glob('*_0x*.hlsl')) if not p.name.startswith('TppRain')]
with ThreadPoolExecutor(12) as pool: res = list(pool.map(one, files))
for t in (tmp_old, tmp_new): shutil.rmtree(t)
print(len(res), 'ports;', sum(r[1] for r in res), 'keep their instructions;', sum(r[2] for r in res), 'have the inputs of the new ones;', [r for r in res if not (r[1] and r[2])][:6])
