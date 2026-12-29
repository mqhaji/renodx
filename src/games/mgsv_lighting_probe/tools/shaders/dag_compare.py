"""Prove two ps_5_0 listings compute the same outputs: hash-cons every output component's
expression DAG and compare node ids.

Usage: python dag_compare.py game.asm port.asm
Compile both with /Lx (literals as bit patterns, so constants compare exactly, not as the six
decimals a listing prints) and /Gis (IEEE strictness, so the compiler does not reassociate).

Adapted from water-step1-20261213/scripts/dag_compare.py. Changes:
- literals are bit patterns; a decimal literal other than 0 is refused (compile with /Lx);
- if_nz / if_z / else / endif become phi nodes on the registers and outputs a branch writes
  (the fog read's and the tone curve's branches need this);
- resinfo (GetDimensions) is a node;
- an opcode that is not listed below stops the run instead of being read as componentwise;
- a difference prints the first differing node under each differing output component.

Sound simplifications: commutative operands are sorted, x / 1.0 is x,
phi(c, phi(c, a, _), b) is phi(c, a, b) (two complementary ifs on one condition), and
movc(c, phi(c, a, _), b) is movc(c, a, b) (the compiler's early return from ApplyTppTonemap: the
value a register held before the branch is never selected, and it differs with register
allocation).
"""
import re
import sys

COMMUTATIVE = {"add", "mul", "min", "max", "eq", "ne", "and", "or", "xor", "iadd", "imul", "umul", "ieq", "ine"}
COMPONENTWISE = COMMUTATIVE | {
    "mov", "movc", "mad", "div", "lt", "ge", "log", "exp", "sqrt", "rsq", "frc", "round_ni", "round_pi", "round_z", "round_ne",
    "not", "ftoi", "ftou", "itof", "utof", "ilt", "ige", "ult", "uge", "ineg", "rcp",
}
SCALAR_OUT = {"dp2": 2, "dp3": 3, "dp4": 4}
SAMPLES = {"sample_indexable": 0, "sample_l_indexable": 1, "sample_b_indexable": 1, "sample_c_indexable": 1, "sample_c_lz_indexable": 1}
COMP = "xyzw"
ONE = 0x3F800000


class Nodes:
    def __init__(self):
        self.table = {}
        self.keys = []

    def get(self, key):
        if key not in self.table:
            self.table[key] = len(self.keys)
            self.keys.append(key)
        return self.table[key]

    def show(self, node, depth=3):
        key = self.keys[node]
        if key[0] == "lit":
            return f"0x{key[1]:08x}"
        if key[0] in ("cb", "in"):
            return f"{key[1]}.{key[2]}"
        if depth == 0:
            return f"#{node}"
        parts = []
        for part in key[1:]:
            if isinstance(part, int) and not isinstance(part, bool):
                parts.append(self.show(part, depth - 1))
            elif isinstance(part, tuple):
                parts.append("(" + ", ".join(self.show(p, depth - 1) if isinstance(p, int) else str(p) for p in flatten(part)) + ")")
            else:
                parts.append(str(part))
        return f"{key[0]}[{', '.join(parts)}]"


def flatten(part):
    for p in part:
        if isinstance(p, tuple):
            yield from flatten(p)
        else:
            yield p


def children(key):
    """The node ids a key refers to, in the key's order."""
    if key[0] in ("lit", "cb", "in", "undef"):
        return []
    return [p for p in flatten(key[1:]) if isinstance(p, int)]


def parse_operand(tok):
    tok = tok.strip()
    neg = tok.startswith("-")
    if neg:
        tok = tok[1:]
    absv = tok.startswith("|") and tok.endswith("|")
    if absv:
        tok = tok[1:-1]
    m = re.match(r"l\(([^)]*)\)$", tok)
    if m:
        vals = []
        for v in (v.strip() for v in m.group(1).split(",")):
            if re.fullmatch(r"0x[0-9a-fA-F]+", v):
                vals.append(int(v, 16))
            elif v == "0":
                vals.append(0)
            else:
                raise ValueError(f"decimal literal {v}: compile with /Lx")
        if len(vals) == 1:
            vals = vals * 4
        return {"kind": "lit", "vals": vals, "neg": neg, "abs": absv}
    m = re.match(r"(cb\d+)\[(\d+)\]\.?([xyzw]*)$", tok, re.I)
    if m:
        return {"kind": "cb", "name": f"{m.group(1).lower()}[{m.group(2)}]", "swz": m.group(3) or "xyzw", "neg": neg, "abs": absv}
    m = re.match(r"([rvots]\d+)(?:\.([xyzw]+))?$", tok)
    if m:
        return {"kind": "reg", "name": m.group(1), "swz": m.group(2) or "xyzw", "neg": neg, "abs": absv}
    raise ValueError(tok)


def split_operands(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur)
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur)
    return [o.strip() for o in out]


def widen(swz):
    return (swz + swz[-1] * 4)[:4]


def evaluate(path, nodes):
    regs = {}
    lines = []
    for raw in open(path, encoding="utf-8", errors="replace"):
        s = re.sub(r"//.*$", "", raw).strip()
        if not s or s.startswith("#line") or s.startswith("dcl_") or s == "ps_5_0":
            continue
        lines.append(s)

    def read(op, comp_index):
        if op["kind"] == "lit":
            node = nodes.get(("lit", op["vals"][comp_index]))
        else:
            c = widen(op["swz"])[comp_index]
            if op["kind"] == "cb":
                node = nodes.get(("cb", op["name"], c))
            elif op["name"][0] == "v":
                node = nodes.get(("in", op["name"], c))
            else:
                node = regs[(op["name"], c)]
        if op["abs"]:
            node = nodes.get(("abs", node))
        if op["neg"]:
            node = nodes.get(("neg", node))
        return node

    def phi(cond, nonzero, zero):
        if nonzero == zero:
            return nonzero
        undef = nodes.get(("undef",))
        nonzero = undef if nonzero is None else nonzero
        zero = undef if zero is None else zero
        key = nodes.keys[nonzero]
        if key[0] == "phi" and key[1] == cond:
            nonzero = key[2]
        key = nodes.keys[zero]
        if key[0] == "phi" and key[1] == cond:
            zero = key[3]
        return nodes.get(("phi", cond, nonzero, zero))

    # Each open branch: its condition, whether the body runs on nonzero, the registers before it,
    # and the first body's registers once an else has started.
    stack = []
    returned = False
    for s in lines:
        if returned:
            raise ValueError(f"instruction after ret: {s}")
        head = s.split(" ")[0]
        opcode = head.split("(")[0]
        rest = s[len(head):].strip()
        rest = re.sub(r"^\[precise[^\]]*\]\s*", "", rest)
        if opcode in ("if_nz", "if_z"):
            stack.append({"cond": read(parse_operand(rest), 0), "on_nonzero": opcode == "if_nz", "before": dict(regs), "first": None})
            continue
        if opcode == "else":
            stack[-1]["first"] = regs
            regs = dict(stack[-1]["before"])
            continue
        if opcode == "endif":
            frame = stack.pop()
            first, second = (regs, frame["before"]) if frame["first"] is None else (frame["first"], regs)
            nonzero, zero = (first, second) if frame["on_nonzero"] else (second, first)
            regs = {k: phi(frame["cond"], nonzero.get(k), zero.get(k)) for k in sorted(set(nonzero) | set(zero))}
            continue
        if opcode == "ret":
            if stack:
                raise ValueError("ret inside a branch")
            returned = True
            continue
        rest = re.sub(r"^\([^)]*\)\([^)]*\)\s*", "", rest)
        sat = opcode.endswith("_sat")
        base = opcode[:-4] if sat else opcode
        ops = split_operands(rest)
        dst = parse_operand(ops[0])
        srcs = [parse_operand(o) for o in ops[1:]]
        mask = dst["swz"]
        results = {}
        if base in SCALAR_OUT:
            prods = []
            for i in range(SCALAR_OUT[base]):
                prods.append(tuple(sorted((read(srcs[0], i), read(srcs[1], i)))))
            val = nodes.get((base, tuple(sorted(prods))))
            for c in mask:
                results[c] = val
        elif base in SAMPLES:
            if len(srcs) != 3 + SAMPLES[base] or "(texture2d)" not in s:
                raise ValueError(s)
            coords = tuple(read(srcs[0], i) for i in range(2))
            extra = tuple(read(x, 0) for x in srcs[3:])
            for c in mask:
                channel = widen(srcs[1]["swz"])[COMP.index(c)]
                results[c] = nodes.get((base, srcs[1]["name"], srcs[2]["name"], coords, extra, channel))
        elif base == "resinfo_indexable":
            for c in mask:
                results[c] = nodes.get((base, srcs[1]["name"], read(srcs[0], 0), widen(srcs[1]["swz"])[COMP.index(c)]))
        elif base in COMPONENTWISE:
            for c in mask:
                i = COMP.index(c)
                args = [read(src, i) for src in srcs]
                if base == "mov":
                    val = args[0]
                elif base == "div" and nodes.keys[args[1]] == ("lit", ONE):
                    val = args[0]
                elif base == "movc":
                    # Under the condition a branch tested, movc takes that branch's value.
                    for side, pick in ((1, 2), (2, 3)):
                        key = nodes.keys[args[side]]
                        if key[0] == "phi" and key[1] == args[0]:
                            args[side] = key[pick]
                    val = nodes.get(("movc", tuple(args)))
                elif base == "mad":
                    val = nodes.get(("mad", tuple(sorted(args[:2])), args[2]))
                elif base in COMMUTATIVE:
                    val = nodes.get((base, tuple(sorted(args))))
                else:
                    val = nodes.get((base, tuple(args)))
                results[c] = val
        else:
            raise ValueError(f"unhandled opcode: {s}")
        for c, val in results.items():
            if sat:
                val = nodes.get(("sat", val))
            regs[(dst["name"], c)] = val
    if not returned or stack:
        raise ValueError("listing does not end in ret at the top level")
    return {k: v for k, v in regs.items() if k[0].startswith("o")}


def reachable(nodes, roots):
    seen = set()
    todo = list(roots)
    while todo:
        n = todo.pop()
        if n in seen:
            continue
        seen.add(n)
        todo.extend(children(nodes.keys[n]))
    return seen


def compare(path_a, path_b, out=print, limit=6):
    nodes = Nodes()
    a = evaluate(path_a, nodes)
    b = evaluate(path_b, nodes)
    keys = sorted(set(a) | set(b))
    differing = [k for k in keys if a.get(k) != b.get(k)]
    if not differing:
        out(f"outputs equal ({len(keys)} components, {len(nodes.keys)} nodes)")
        return True
    out("outputs differ: " + ", ".join(f"{k[0]}.{k[1]}" for k in differing))
    # The first differing nodes: those one side's outputs reach and the other's do not, whose
    # operands both sides reach.
    reach_a = reachable(nodes, [a[k] for k in differing if k in a])
    reach_b = reachable(nodes, [b[k] for k in differing if k in b])
    for label, mine, other in (("a", reach_a, reach_b), ("b", reach_b, reach_a)):
        first = sorted(n for n in mine - other if all(c in other for c in children(nodes.keys[n])))
        out(f"  first differing nodes on side {label} ({len(first)}):")
        for n in first[:limit]:
            out(f"    {nodes.show(n)}")
    return False


if __name__ == "__main__":
    sys.exit(0 if compare(sys.argv[1], sys.argv[2]) else 1)
