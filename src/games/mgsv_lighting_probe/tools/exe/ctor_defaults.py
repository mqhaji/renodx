"""Resolve the obfuscated constants in the retail GenerativeCloudsManagerImpl constructor (0x14644b5d0) from the exe on disk."""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pe
M = 0xffffffff
def u(va): return pe.read(va, '<I')[0]
def f(x): return struct.unpack('<f', struct.pack('<I', x & M))[0]
print('Dst offset', hex((u(0x147a4e979) ^ 0x824a49d) & M))
items = [
 ('+0xb0', (u(0x148edc8e8) - 0x419d105e) & M, 'int'),
 ('+0xb4 scroll speed rate', u(0x143abecee + 2) ^ 0x3f882494, 'f'),
 ('+0xb8 scale', (-0x729cd6b3 - u(0x144114e38)) & M, 'f'),
 ('+0xbc cloud cover', (u(0x149160248) - 0x97a9ded) & M, 'f'),
 ('+0xc0 fog max', u(0x1489f513c) ^ 0x3f8038a7, 'f'),
 ('+0xc4 fog min', (u(0x1438bfe90) - 0x8800000) & M, 'f'),
 ('+0xc8 fog falloff', (0x4d668348 - u(0x143893608)) & M, 'f'),
 ('+0xcc fog inv falloff start', (u(0x144e7cdd9) + 0x7755abf7) & M, 'f'),
 ('+0x24 density base', u(0x14794d9d4) ^ 0x73e17519, 'f'),
 ('+0x34 steps', (u(0x14794d9d8) - 0x4d242c87) & M, 'int'),
 ('+0x2c scroll rate', u(0x1469a5cc8) ^ 0xf845d382, 'f'),
 ('+0x30 second offset factor', (u(0x148987c78) - 0x77494cce) & M, 'f'),
 ('+0x28 sampling interval', (u(0x144a4e90c) - 0x6dff4800) & M, 'f'),
 ('+0x48 scattering', u(0x146c0f348) ^ 0x94f3148, 'f'),
 ('+0x44 absorption', u(0x1466e8af0) ^ 0x95c92eb, 'f'),
 ('+0x50 d0 exponent', u(0x1441727b0) ^ 0x77f11a7f, 'f'),
 ('+0x54 exponent scale', (u(0x148928cb0) + 0x22fa1e77) & M, 'f'),
 ('+0x4c phase g', u(0x14491a8d0) ^ 0xc1d8d4c, 'f'),
 ('+0x58 march depth', (u(0x1495ff154) + 0x42685076) & M, 'f'),
 ('+0x5c sun scale', (u(0x146a5bb4d) + 0x38a6fe75) & M, 'f'),
 ('+0x60 ambient scale', u(0x1467e48d4) ^ 0xb7485700, 'f'),
]
for name, v, kind in items:
    print(f'{name:32s} 0x{v:08x} ' + (f'{f(v):.6g}' if kind == 'f' else str(v)))
print('+0x10 size', pe.read(0x1421facd0, '<4f'), '+0x20 heading offset', pe.read(0x142a37460, '<f')[0] * pe.read(0x142134588, '<f')[0])
