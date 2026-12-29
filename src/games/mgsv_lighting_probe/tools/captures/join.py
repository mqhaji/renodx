"""Builds the per-shader view-format table from probe draw-inventory captures.

Each capture is a probe manifest (capture_<pid>_<tick>/manifest.json) taken with
`control.ps1 -Action Ownership -DrawInventory`. Every draw and dispatch lists
its views with DXGI formats; resources join to the engine's render target
table (engine_render_targets) by texture, so targets carry engine names. A view
RenoDX redirected to a float clone also carries the game's own format
(native_format) and allocation (native_resource).

  python -I join.py [<capture folder>[=label] ...]   (default: captures.json)

Writes formats-by-shader.json and formats-by-shader.md beside this script.
"""
import collections
import json
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'exe'))
import names as engine_names  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
FORMATS = json.load(open(os.path.join(HERE, 'exe', 'formats.json'), encoding='utf-8'))
CATALOG = json.load(open(os.path.join(HERE, '..', 'mgsv-render-map', 'all-shader-catalog.json'), encoding='utf-8'))
DXGI = {0: 'UNKNOWN', 2: 'R32G32B32A32_FLOAT', 9: 'R16G16B16A16_TYPELESS', 10: 'R16G16B16A16_FLOAT', 11: 'R16G16B16A16_UNORM',
        16: 'R32G32_FLOAT', 19: 'R32G8X24_TYPELESS', 20: 'D32_FLOAT_S8X24_UINT', 21: 'R32_FLOAT_X8X24_TYPELESS', 23: 'R10G10B10A2_TYPELESS',
        24: 'R10G10B10A2_UNORM', 26: 'R11G11B10_FLOAT', 27: 'R8G8B8A8_TYPELESS', 28: 'R8G8B8A8_UNORM', 29: 'R8G8B8A8_UNORM_SRGB',
        30: 'R8G8B8A8_UINT', 31: 'R8G8B8A8_SNORM', 33: 'R16G16_TYPELESS', 34: 'R16G16_FLOAT', 35: 'R16G16_UNORM', 37: 'R16G16_SNORM',
        39: 'R32_TYPELESS', 40: 'D32_FLOAT', 41: 'R32_FLOAT', 42: 'R32_UINT', 44: 'R24G8_TYPELESS', 45: 'D24_UNORM_S8_UINT',
        46: 'R24_UNORM_X8_TYPELESS', 49: 'R8G8_UNORM', 53: 'R16_TYPELESS', 54: 'R16_FLOAT', 55: 'D16_UNORM', 56: 'R16_UNORM',
        57: 'R16_UINT', 61: 'R8_UNORM', 62: 'R8_UINT', 65: 'A8_UNORM', 71: 'BC1_UNORM', 72: 'BC1_UNORM_SRGB', 74: 'BC2_UNORM',
        75: 'BC2_UNORM_SRGB', 77: 'BC3_UNORM', 78: 'BC3_UNORM_SRGB', 80: 'BC4_UNORM', 83: 'BC5_UNORM', 87: 'B8G8R8A8_UNORM',
        88: 'B8G8R8X8_UNORM', 90: 'B8G8R8A8_TYPELESS', 91: 'B8G8R8A8_UNORM_SRGB', 95: 'BC6H_UF16', 98: 'BC7_UNORM', 99: 'BC7_UNORM_SRGB'}


def fmt(value):
    return None if value is None else DXGI.get(value, f'DXGI_{value}')


def catalog_names():
    names = {}
    for entry in (CATALOG if isinstance(CATALOG, list) else CATALOG.get('shaders') or list(CATALOG.values())):
        name = (entry.get('name') or entry.get('source') or '').replace('_ps.hlsl', '').replace('_cs.hlsl', '').replace('.hlsl', '')
        if re.search('not available|unavailable', name, re.I):
            continue  # The catalog's placeholder; the hash is more useful.
        for value in re.findall(r'0x[0-9A-Fa-f]{8}', json.dumps(entry)):
            names.setdefault(value.upper().replace('0X', '0x'), name)
    return names


def main():
    names = catalog_names()
    hash_names = engine_names.load()
    labels = json.load(open(os.path.join(HERE, 'target-names.json'), encoding='utf-8')) if os.path.exists(os.path.join(HERE, 'target-names.json')) else {}
    shaders = collections.defaultdict(lambda: {'operations': collections.Counter(), 'captures': set(), 'bindings': collections.Counter()})
    captures = []
    targets = {}
    matched_views = collections.Counter()
    # Without arguments, captures.json lists the captures (under mgsv-native-ownership).
    arguments = sys.argv[1:] or [f"{os.path.join(HERE, '..', 'mgsv-native-ownership', item['folder'])}={item['label']}"
                                 for item in json.load(open(os.path.join(HERE, 'captures.json'), encoding='utf-8'))]
    for argument in arguments:
        # folder=label replaces a label that was wrong or incomplete at capture time.
        folder, _, override = argument.partition('=')
        manifest = json.load(open(os.path.join(folder, 'manifest.json'), encoding='utf-8'))
        label = override or manifest.get('label') or os.path.basename(folder)
        resources = manifest['resources']
        engine = engine_names.engine_table(folder, manifest)
        # Several entries share one texture (_SRGB aliases); keep the plain name first.
        target_names = collections.defaultdict(list)
        for target in sorted(engine, key=lambda item: item.get('alias', 0) != 0):
            hashed = int(target['name_hash'], 16) & engine_names.MASK
            known = labels.get(f'0x{hashed:012X}', {})
            target_names[target['resource']].append(hash_names.get(hashed) or known.get('role') or f'0x{hashed:012X}')
        captures.append({'folder': os.path.basename(os.path.normpath(folder)), 'label': label, 'engine_targets': len(engine)})
        # Creation parameters per texture, keyed like the bindings' engine_target.
        entries = collections.defaultdict(list)
        for target in engine:
            if not target['resource']:
                continue  # A texture the inventory never saw (older captures map it to 0).
            hashed = int(target['name_hash'], 16) & engine_names.MASK
            entries[target['resource']].append({'hash': f'0x{hashed:012X}', 'name': hash_names.get(hashed), 'role': labels.get(f'0x{hashed:012X}', {}).get('role'),
                                                'width': target['width'], 'height': target['height'], 'format_code': target['format_code'], 'msaa': target['msaa'],
                                                'kind': target['kind'], 'target_srgb': target['target_srgb'], 'texture_srgb': target['texture_srgb'], 'alias': target['alias'] != 0})
        for resource, items in entries.items():
            key = '/'.join(target_names[resource])
            record = targets.setdefault(key, {'entries': sorted(items, key=lambda item: item['alias']), 'captures': []})
            record['captures'].append(label)

        # Views of entries whose sRGB flag is set. On an engine-created float
        # target every view is FLOAT, so only the entry tells that the game
        # asked for an sRGB view. entry_views confirms the probe's view offsets.
        # Only codes whose view format changes with the flag count: the game's own
        # float targets (the fog atlas) carry the flag too, and it does nothing there.
        codes = FORMATS['format_codes']
        srgb_views = {target[key] for target in engine for key, flag, kind in (('target_view', 'target_srgb', 'target'), ('shader_view', 'texture_srgb', 'shader'))
                      if target.get(key) and target[flag] == 1
                      and codes.get(str(target['format_code']), codes['default'])[kind] != codes.get(str(target['format_code']), codes['default'])[f'{kind}_srgb']}
        entry_views = {target[key] for target in engine for key in ('target_view', 'shader_view') if target.get(key)}

        def describe(binding):
            if binding.get('view') in entry_views:
                matched_views[label] += 1
            bound = resources.get(str(binding['resource']), {})
            native = resources.get(str(binding.get('native_resource')), {})
            # A real clone copies a texture of the same size. Captures before the probe
            # skipped destroyed registry records can carry stale claims on reused view pointers.
            cloned = 'native_format' in binding and native.get('kind') == 'texture2d' and bound.get('kind') == 'texture2d' \
                and (native.get('width'), native.get('height')) == (bound.get('width'), bound.get('height'))
            resource = binding['native_resource'] if cloned else binding['resource']
            desc = native if cloned else bound
            return (binding['role'], fmt(binding.get('format')), fmt(binding.get('native_format')) if cloned else None,
                    '/'.join(target_names.get(resource, [])) or None, f"{desc.get('width')}x{desc.get('height')}" if desc.get('kind') == 'texture2d' else desc.get('kind'),
                    binding.get('view') in srgb_views)

        for recording in manifest['recordings']:
            for event in recording['events']:
                shader = event.get('shader')
                if event['operation'].startswith('Copy') and event.get('destination'):
                    # Copies have no shader or views; they name whole resources.
                    key = event['operation']
                    bindings = [{'role': 'copy_dst', 'resource': event['destination']}, {'role': 'copy_src', 'resource': event['source']}]
                elif shader and 'outputs' in event:
                    key = shader.get('reference') or f"0x{shader.get('crc32', 0):08X}"
                    bindings = [*event.get('outputs', []), *event.get('inputs', [])]
                    if 'depth_view' in event:
                        bindings.append(event['depth_view'])
                else:
                    continue
                entry = shaders[key]
                entry['operations'][event['operation']] += 1
                entry['captures'].add(label)
                entry['resources_known'] = shader.get('resources_known') if shader else None
                for binding in bindings:
                    entry['bindings'][describe(binding)] += 1
    rows = []
    for key, entry in sorted(shaders.items(), key=lambda pair: names.get(pair[0], pair[0])):
        bindings = [{'role': role, 'format': view, 'native_format': native, 'engine_target': target, 'size': size, 'srgb_entry': srgb_entry, 'count': count}
                    for (role, view, native, target, size, srgb_entry), count in sorted(entry['bindings'].items(), key=lambda pair: (pair[0][0], -pair[1]))]
        rows.append({'shader': key, 'name': names.get(key), 'operations': dict(entry['operations']), 'captures': sorted(entry['captures']),
                     'resources_known': entry.get('resources_known'), 'bindings': bindings})
    with open(os.path.join(HERE, 'formats-by-shader.json'), 'w', encoding='utf-8') as out:
        json.dump({'captures': captures, 'format_codes': FORMATS['format_codes'], 'targets': targets, 'shaders': rows}, out, indent=1)
    with open(os.path.join(HERE, 'formats-by-shader.md'), 'w', encoding='utf-8') as out:
        out.write('# View formats by shader\n\nCaptures: ' + ', '.join(f"{c['label']} ({c['engine_targets']} engine targets)" for c in captures) + '\n\n')
        out.write('`format` is the view bound at the draw; `native` is the game view RenoDX replaced with a float clone. Inputs are the t registers the bytecode declares, not proven reads.\n')
        for row in rows:
            out.write(f"\n## {row['name'] or '?'} `{row['shader']}`\n\n{sum(row['operations'].values())} calls in {', '.join(row['captures'])}\n\n")
            out.write('| Role | Format | Native | Engine target | Size | Calls |\n|---|---|---|---|---|---|\n')
            for binding in row['bindings']:
                out.write(f"| {binding['role']} | {binding['format']} | {binding['native_format'] or ''} | {binding['engine_target'] or ''} | {binding['size']} | {binding['count']} |\n")
    srgb = sum(1 for row in rows for binding in row['bindings'] if 'SRGB' in str(binding['native_format'] or binding['format']))
    print(json.dumps({'shaders': len(rows), 'srgb_bindings': srgb, 'bindings_through_entry_views': dict(matched_views), 'captures': captures}))


if __name__ == '__main__':
    main()
