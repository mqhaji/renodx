"""Flags sRGB view conversions that FP16 clones could have dropped.

Reads formats-by-shader.json (join.py) and the repository's shader ports:
  NEEDS FIX  a game sRGB view RenoDX replaced with a float clone, in a shader
             whose port has no FIX_UNORM_SRGB block (or no port at all)
  fixed      the same, in a port with a FIX_UNORM_SRGB block (check the block)
  safe       the same, where the value cannot change (see SAFE)
  MIXED      a texture read or written both through a clone and through its
             own 8-bit view in one capture: the two sides can disagree
Native sRGB views on textures that are never cloned convert in hardware.

  python -I srgb_check.py
"""
import collections
import glob
import json
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
MGSV_DIR = os.path.normpath(os.path.join(HERE, '..', '..', '..', 'mgsv'))
# Conversions that cannot change the stored value.
SAFE = {'0x4B3EDCC3': 'writes zero RGB and unit alpha, which sRGB encoding leaves unchanged'}


def has_fix_unorm_srgb(path, visited=None):
    """True if path or any local quoted #include it reaches contains FIX_UNORM_SRGB."""
    if visited is None:
        visited = set()
    real = os.path.normcase(os.path.abspath(path))
    if real in visited or not os.path.isfile(path):
        return False
    visited.add(real)
    text = open(path, encoding='utf-8', errors='ignore').read()
    if 'FIX_UNORM_SRGB' in text:
        return True
    base = os.path.dirname(path)
    for inc in re.findall(r'^\s*#include\s+"([^"]+)"', text, re.M):
        if has_fix_unorm_srgb(os.path.join(base, inc), visited):
            return True
    return False


def ports():
    """Shader key -> whether its source has a FIX_UNORM_SRGB block, and the source path."""
    found = {}
    for path in glob.glob(os.path.join(MGSV_DIR, '**', '*.hlsl'), recursive=True):
        match = re.search(r'(0x[0-9A-F]{8})', os.path.basename(path))
        # Game ports carry their hash; RenoDX's own passes are named by file stem.
        key = match.group(1) if match else os.path.basename(path).split('.')[0]
        found[key] = (has_fix_unorm_srgb(path), os.path.relpath(path, MGSV_DIR).replace('\\', '/'))
    return found


def findings(data):
    """(sRGB clone rows, mixed targets) from formats-by-shader.json data."""
    sources = ports()
    rows = []
    cloned_targets = collections.defaultdict(set)
    plain_targets = collections.defaultdict(set)
    for row in data['shaders']:
        for binding in row['bindings']:
            target = binding['engine_target'] or f"unnamed {binding['size']}"
            # A game sRGB view lost either to a clone (native_format) or to an
            # engine-created float target, where only the bound entry is sRGB.
            float_srgb_entry = binding.get('srgb_entry') and str(binding['format']).startswith('R16G16B16A16')
            if float_srgb_entry and not binding['native_format']:
                binding = {**binding, 'native_format': 'sRGB entry on a float target'}
            if binding['native_format']:
                cloned_targets[target].add(f"{row['name'] or row['shader']} {binding['role']}")
                if 'SRGB' in binding['native_format'] or float_srgb_entry:
                    port = sources.get(row['shader'])
                    state = 'safe' if row['shader'] in SAFE else 'fixed' if port and port[0] else 'NEEDS FIX'
                    rows.append({'state': state, 'shader': row['shader'], 'name': row['name'], 'role': binding['role'], 'native_format': binding['native_format'],
                                 'format': binding['format'], 'target': target, 'size': binding['size'], 'count': binding['count'], 'captures': row['captures'],
                                 'source': port[1] if port else None, 'safe': SAFE.get(row['shader'])})
            elif binding['format'] and binding['format'].startswith(('B8G8R8A8', 'R8G8B8A8')):
                plain_targets[target].add(f"{row['name'] or row['shader']} {binding['role']} {binding['format']}")
    # Unnamed targets of one size are different textures.
    mixed = {target: (sorted(cloned_targets[target]), sorted(plain_targets[target])) for target in set(cloned_targets) & set(plain_targets) if not target.startswith('unnamed')}
    return rows, mixed


if __name__ == '__main__':
    rows, mixed = findings(json.load(open(os.path.join(HERE, 'formats-by-shader.json'), encoding='utf-8')))
    for row in rows:
        print(f"{row['state']:9} {row['name'] or '?'} {row['shader']} {row['role']} game {row['native_format']} -> {row['format']} {row['target']} {row['size']} x{row['count']} [{', '.join(row['captures'])}]"
              + ('' if row['source'] else ' (no port)'))
    for target, (clone, plain) in sorted(mixed.items()):
        print(f'MIXED     {target}\n          clone: {clone}\n          8-bit: {plain}')
