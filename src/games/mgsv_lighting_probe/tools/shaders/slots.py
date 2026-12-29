"""slots.py : per material, the slots of the textures beyond the common ones that its reference really samples, and its main version."""
import re
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
def slots(path):
    text = path.read_text(errors='replace')
    tex = {m[2]: m[1] for m in re.finditer(r'Texture2D\s+(\w+)\s*:\s*register\s*\(\s*t(\d+)\s*\)', text)}
    smp = {m[1]: m[2] for m in re.finditer(r'SamplerState\s+(\w+)\s*:\s*register\s*\(\s*s(\d+)\s*\)', text)}
    ref = (ROOT / 'ref' / (path.stem[-10:] + '.asm')).read_text()
    used = set(re.findall(r'dcl_resource_texture\w+ \(float,float,float,float\) t(\d+)', ref))
    pairs = set(re.findall(r'sample\w*(?:\([^)]*\))* .*? t(\d+)\.\w+, s(\d+)', ref))
    return {tex.get(t, '?')[6:] if tex.get(t, '?').startswith('g_tex_') else tex.get(t, '?'): (int(t), sorted(int(s) for a, s in pairs if a == t)) for t in sorted(used, key=int)}
if __name__ == '__main__':
    for p in sorted((ROOT / 'pp').glob('*.hlsl')):
        s = slots(p)
        print(re.sub(r'_0x.*', '', p.name), {k: v for k, v in s.items() if v[0] not in (0, 1, 2, 10, 15)})
