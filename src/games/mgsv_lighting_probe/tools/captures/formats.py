"""Writes the engine's render target format map and resident target names.

The map is read from three switches in DgRenderBufferDx11 (retail addresses):
  GetBufferFormatFromParameter  0x1402B29D0  texture format
  GetTargetFormatFromParameter  0x1402B2B80  render target or depth view, sRGB flag at parameter +0x20
  GetTextureFormatFromParameter 0x1402B2CB0  shader view, sRGB flag at parameter +0x28
RenderTargetDx11::Initialize (0x1402B2F90) treats codes 10-12 as depth (DSV) and the rest as color (RTV).
Names come from the database's StringId reference globals; StrCode64 gives the hash the probe reports.

  python -I formats.py
"""
import json
import os
import sqlite3
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'exe'))
from strcode import strcode64  # noqa: E402

DB_PATH = os.environ.get('MGSV_DECOMP_DB')
if not DB_PATH:
    raise SystemExit('set MGSV_DECOMP_DB to the path to mgsv.db')
DXGI = {9: 'R16G16B16A16_TYPELESS', 10: 'R16G16B16A16_FLOAT', 11: 'R16G16B16A16_UNORM', 19: 'R32G8X24_TYPELESS',
        20: 'D32_FLOAT_S8X24_UINT', 21: 'R32_FLOAT_X8X24_TYPELESS', 26: 'R11G11B10_FLOAT', 27: 'R8G8B8A8_TYPELESS',
        28: 'R8G8B8A8_UNORM', 29: 'R8G8B8A8_UNORM_SRGB', 33: 'R16G16_TYPELESS', 34: 'R16G16_FLOAT', 39: 'R32_TYPELESS',
        41: 'R32_FLOAT', 44: 'R24G8_TYPELESS', 45: 'D24_UNORM_S8_UINT', 46: 'R24_UNORM_X8_TYPELESS', 53: 'R16_TYPELESS',
        55: 'D16_UNORM', 56: 'R16_UNORM', 60: 'R8_TYPELESS', 61: 'R8_UNORM', 65: 'A8_UNORM', 87: 'B8G8R8A8_UNORM',
        90: 'B8G8R8A8_TYPELESS', 91: 'B8G8R8A8_UNORM_SRGB'}
# code: (texture, view, view when its sRGB flag is 1); 'default' covers every other code.
TEXTURE = {0: 60, 2: 60, 3: 27, 4: 27, 6: 9, 7: 39, 8: 33, 9: 33, 10: 53, 11: 44, 12: 19, 13: 26, 'default': 90}
TARGET = {0: 65, 2: 61, 3: (28, 29), 4: (28, 29), 6: 10, 7: 41, 8: 34, 9: 34, 10: 55, 11: 45, 12: 20, 13: 26, 14: 11, 'default': (87, 91)}
SHADER = {0: 65, 2: 61, 3: (28, 29), 4: (28, 29), 6: 10, 7: 41, 8: 34, 9: 34, 10: 56, 11: 46, 12: 21, 13: 26, 'default': (87, 91)}


def view(table, code, srgb):
    value = table.get(code, table['default'])
    return DXGI[value[srgb] if isinstance(value, tuple) else value]


codes = sorted({key for key in TARGET if key != 'default'} | {1, 5})
format_map = {str(code): {'texture': DXGI[TEXTURE.get(code, TEXTURE['default'])], 'depth': 10 <= code <= 12,
                          'target': view(TARGET, code, 0), 'target_srgb': view(TARGET, code, 1),
                          'shader': view(SHADER, code, 0), 'shader_srgb': view(SHADER, code, 1)} for code in codes}
format_map['default'] = format_map.pop('1')
format_map.pop('5')
db = sqlite3.connect('file:' + DB_PATH.replace('\\', '/') + '?mode=ro', uri=True)
names = []
for address, name in db.execute("select retail, name from globals where name like '%resident::rendertarget::%' order by retail"):
    short = name.rsplit('::', 1)[1]
    names.append({'global': hex(address), 'name': short, 'strcode64': hex(strcode64(short))})
with open(os.path.join(HERE, 'formats.json'), 'w', encoding='utf-8') as out:
    json.dump({'format_codes': format_map, 'resident_targets': names,
               'notes': ['Code 14 pairs a B8G8R8A8_TYPELESS texture with an R16G16B16A16_UNORM target view, which D3D11 rejects; no target is expected to use it.',
                         'The render target and shader views carry separate sRGB flags (+0x20 and +0x28), so one texture can be written linear and read sRGB, or the reverse.',
                         'The _SRGB resident names are separate entries whose alias (+0x30) shares the texture of the plain entry.']}, out, indent=1)
for code, entry in format_map.items():
    print(code, entry)
print(len(names), 'resident names')
