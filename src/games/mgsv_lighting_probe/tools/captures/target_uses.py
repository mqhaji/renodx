"""Lists, for one capture, every engine render target that is bound through a
RenoDX clone or touched by a chosen set of passes: who writes and reads it,
through which view format, and what the copies involving it are.

  python -I target_uses.py <capture folder> [shader-name substring ...]
"""
import collections
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'exe'))
import names as engine_names  # noqa: E402

FMT = {9: 'RGBA16 typeless', 10: 'RGBA16F', 19: 'D32S8 typeless', 20: 'D32S8', 21: 'R32F depth', 24: 'RGB10A2', 26: 'R11G11B10F', 33: 'RG16 typeless', 34: 'RG16F',
       41: 'R32F', 44: 'D24S8 typeless', 45: 'D24S8', 46: 'R24 depth', 61: 'R8', 87: 'BGRA8', 90: 'BGRA8 typeless', 91: 'BGRA8 sRGB'}
folder = sys.argv[1]
wanted = [text.lower() for text in sys.argv[2:]]
manifest = json.load(open(os.path.join(folder, 'manifest.json'), encoding='utf-8'))
resources = manifest['resources']
hash_names = engine_names.load()
labels = json.load(open(os.path.join(HERE, 'target-names.json'), encoding='utf-8'))
catalog = json.load(open(os.path.join(HERE, '..', 'mgsv-render-map', 'all-shader-catalog.json'), encoding='utf-8'))
shader_names = {}
for entry in catalog['shaders']:
    name = re.sub(r'(_(ps|vs|cs))?\.hlsl$', '', entry.get('source') or '')
    if 'not available' not in name:
        shader_names[entry['hash'].upper().replace('0X', '0x')] = name
target_of = {}
info = {}
for target in sorted(engine_names.engine_table(folder, manifest), key=lambda item: item.get('alias', 0) != 0):
    hashed = int(target['name_hash'], 16) & engine_names.MASK
    key = f'0x{hashed:012X}'
    name = hash_names.get(hashed) or labels.get(key, {}).get('role') or key
    if target['resource']:
        target_of.setdefault(target['resource'], []).append(name)
        info.setdefault(target['resource'], f"{target['width']}x{target['height']} code {target['format_code']}")
uses = collections.defaultdict(collections.Counter)
cloned = set()
touched = set()
for recording in manifest['recordings']:
    for event in recording['events']:
        operation = event.get('operation', '')
        if operation.startswith('Copy') and event.get('destination'):
            for role, resource in (('copy to', event['destination']), ('copy from', event['source'])):
                other = event['source'] if role == 'copy to' else event['destination']
                description = resources.get(str(other), {})
                uses[resource][(role, '/'.join(target_of.get(other, [])) or f"non-engine {description.get('width')}x{description.get('height')} {FMT.get(description.get('format'), description.get('format'))}", '')] += 1
            continue
        if 'outputs' not in event:
            continue
        reference = event['shader'].get('reference', '?')
        shader = shader_names.get(reference, reference)
        selected = any(text in shader.lower() for text in wanted)
        for binding in [*event['outputs'], *event.get('inputs', []), *([event['depth_view']] if 'depth_view' in event else [])]:
            native = resources.get(str(binding.get('native_resource')), {})
            bound = resources.get(str(binding['resource']), {})
            is_clone = 'native_format' in binding and native.get('kind') == 'texture2d' and (native.get('width'), native.get('height')) == (bound.get('width'), bound.get('height'))
            resource = binding['native_resource'] if is_clone else binding['resource']
            view = FMT.get(binding.get('format'), binding.get('format'))
            if is_clone:
                view = f"{view} clone of {FMT.get(binding['native_format'], binding['native_format'])}"
                cloned.add(resource)
            if selected:
                touched.add(resource)
            uses[resource][(binding['role'].rstrip('0123456789'), shader, view)] += 1
for resource in sorted(cloned | touched, key=lambda item: '/'.join(target_of.get(item, ['~'])) ):
    description = resources.get(str(resource), {})
    title = '/'.join(target_of.get(resource, [])) or 'non-engine'
    print(f"\n{title}  [{info.get(resource, '')}]  texture {description.get('width')}x{description.get('height')} {FMT.get(description.get('format'), description.get('format'))}{'  CLONED' if resource in cloned else ''}")
    for (role, who, view), count in sorted(uses[resource].items()):
        print(f'   {role:9} {who[:44]:44} {view} x{count}')
