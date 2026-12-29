"""graph.py: reads a retail .vfx as nodes and links (requires PT_PC_TOOLS pointing to the folder containing vfx.py).
Nodes with properties the table does not know are read as far as the table goes, then the reader continues at the next known class;
the links are read from the end of the file."""
import os, struct, sys
if not os.environ.get('PT_PC_TOOLS'):
    raise SystemExit('set PT_PC_TOOLS to the folder containing vfx.py')
sys.path.insert(0, os.environ['PT_PC_TOOLS'])
import vfx

# Retail differs from P.T.: one more value in two classes, and a second point light class.
vfx.CLASSES[0xC3ED2F6E][1].insert(3, (0xF0000001, 2))
vfx.CLASSES[0x7D3E83F4][1].insert(8, (0xF0000002, 0))
vfx.CLASSES[0xFDCC63F5] = ('FxPointLightShapeNode', [])
vfx.CLASSES[0xAE3FF36B] = ('Unknown_AE3FF36B', [])

class Node:
    def __init__(self, index, name): self.index, self.name, self.props, self.inputs = index, name, {}, {}
    def __repr__(self): return f'[{self.index}] {self.name}'

def load(path):
    data = open(path, 'rb').read()
    _, count, edges = struct.unpack_from('<HHH', data, 3)
    size = 8 if count >= 0xFF else 6
    def valid(end):  # Retail may add a table after the links.
        for i in range(edges):
            p = end + i * size
            src, dst = struct.unpack_from('<HH', data, p) if size == 8 else (data[p], data[p + 1])
            if src >= count or dst >= count or max(data[p + size - 4], data[p + size - 2]) > 4 or max(data[p + size - 3], data[p + size - 1]) > 40: return False
        return True
    end = next((e for e in range(len(data) - size * edges, max(0, len(data) - size * edges - 4000), -1) if valid(e)), None)
    if end is None: raise ValueError('links not found')
    known = lambda p: p + 8 <= end and struct.unpack_from('<I', data, p)[0] in vfx.CLASSES and data[p + 6:p + 8] == b'\0\0'
    nodes, o = [], vfx.HEADER_SIZE
    for i in range(count):
        if not known(o):  # A class the table lacks: keep its number, and go on at the next known one.
            start = o; o += 8
            while i + 1 < count and o < end and not known(o): o += 1
            node = Node(i, 'Unknown_%08X' % struct.unpack_from('<I', data, start)[0]); node.raw = data[start:o] if i + 1 < count else data[start:end]
            nodes.append(node); continue
        start = o; name, props = vfx.CLASSES[struct.unpack_from('<I', data, o)[0]]; o += 8; node = Node(i, name)
        try:
            for code, kind in props:
                n = data[o]; o += 1; vals = []
                if n > 8 or o > end: raise ValueError
                for _ in range(n): v, o = vfx.read_value(data, o, kind); vals.append(v)
                if vals: node.props[vfx.property_name(code)] = vals[0] if len(vals) == 1 else vals
        except (ValueError, struct.error, IndexError, vfx.VfxError): o = start + 8
        while i + 1 < count and o < end and not known(o): o += 1
        node.raw = data[start:o] if i + 1 < count else data[start:end]
        nodes.append(node)
    for i in range(edges):
        p = end + i * size
        src, dst = struct.unpack_from('<HH', data, p) if size == 8 else (data[p], data[p + 1])
        st, sp, dt, dp = data[p + size - 4:p + size]
        nodes[dst].inputs[dp] = nodes[src]
    return nodes

def show(node, depth=0, seen=()):
    keep = {k: vfx.short(v) for k, v in node.props.items() if not k.startswith(('h', 'randomGather', 'secondMask', 'boundingBox', 'manualB', 'autoB', 'texture')) or k in ('h9B076750', 'h8F88FA93', 'textureFile', 'hAB96FA51', 'hFC08FF2F')}
    print('  ' * depth + f'{node} {keep}')
    if node.index in seen: return
    for port, child in sorted(node.inputs.items()):
        print('  ' * depth + f' .{port}:'); show(child, depth + 1, seen + (node.index,))

if __name__ == '__main__':
    for n in load(sys.argv[1]):
        if n.name.endswith(('ShapeNode', 'ShapeNodeOld')) and (len(sys.argv) < 3 or sys.argv[2] in n.name): show(n); print()
