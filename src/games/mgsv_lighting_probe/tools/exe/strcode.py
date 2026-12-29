# Fox engine string hash (stringid_hash_n): CityHash64 v1.0.3 with seeds, 48-bit. StrCode32 = low 32 bits.
M = (1 << 64) - 1
k0, k1, k2, k3 = 0xc3a5c85c97cb3127, 0xb492b66fbe98f273, 0x9ae16a3b2f90404f, 0xc949d7c7509e6557


def f64(s, i): return int.from_bytes(s[i:i + 8], "little")
def f32(s, i): return int.from_bytes(s[i:i + 4], "little")
def rot(v, n): return v if n == 0 else ((v >> n) | (v << (64 - n))) & M
def smix(v): return v ^ (v >> 47)


def h16(u, v):
    m = 0x9ddfea08eb382d69
    a = ((u ^ v) * m) & M
    a ^= a >> 47
    b = ((v ^ a) * m) & M
    b ^= b >> 47
    return (b * m) & M


def h0to16(s, n):
    if n > 8:
        a, b = f64(s, 0), f64(s, n - 8)
        return h16(a, rot((b + n) & M, n)) ^ b
    if n >= 4:
        return h16((n + (f32(s, 0) << 3)) & M, f32(s, n - 4))
    if n > 0:
        y = s[0] + (s[n >> 1] << 8)
        z = n + (s[n - 1] << 2)
        return (smix(((y * k2) ^ (z * k3)) & M) * k2) & M
    return k2


def h17to32(s, n):
    a = (f64(s, 0) * k1) & M
    b = f64(s, 8)
    c = (f64(s, n - 8) * k2) & M
    d = (f64(s, n - 16) * k0) & M
    return h16((rot((a - b) & M, 43) + rot(c, 30) + d) & M, (a + rot(b ^ k3, 20) - c + n) & M)


def weak(s, i, a, b):
    w, x, y, z = f64(s, i), f64(s, i + 8), f64(s, i + 16), f64(s, i + 24)
    a = (a + w) & M
    b = rot((b + a + z) & M, 21)
    c = a
    a = (a + x + y) & M
    b = (b + rot(a, 44)) & M
    return (a + z) & M, (b + c) & M


def h33to64(s, n):
    z = f64(s, 24)
    a = (f64(s, 0) + (n + f64(s, n - 16)) * k0) & M
    b = rot((a + z) & M, 52)
    c = rot(a, 37)
    a = (a + f64(s, 8)) & M
    c = (c + rot(a, 7)) & M
    a = (a + f64(s, 16)) & M
    vf = (a + z) & M
    vs = (b + rot(a, 31) + c) & M
    a = (f64(s, 16) + f64(s, n - 32)) & M
    z = f64(s, n - 8)
    b = rot((a + z) & M, 52)
    c = rot(a, 37)
    a = (a + f64(s, n - 24)) & M
    c = (c + rot(a, 7)) & M
    a = (a + f64(s, n - 16)) & M
    wf = (a + z) & M
    ws = (b + rot(a, 31) + c) & M
    r = smix(((vf + ws) * k2 + (wf + vs) * k0) & M)
    return (smix((r * k0 + vs) & M) * k2) & M


def city64(s):
    n = len(s)
    if n <= 32:
        return h0to16(s, n) if n <= 16 else h17to32(s, n)
    if n <= 64:
        return h33to64(s, n)
    x = f64(s, n - 40)
    y = (f64(s, n - 16) + f64(s, n - 56)) & M
    z = h16((f64(s, n - 48) + n) & M, f64(s, n - 24))
    v = weak(s, n - 64, n, z)
    w = weak(s, n - 32, (y + k1) & M, x)
    x = (x * k1 + f64(s, 0)) & M
    left, i = (n - 1) & ~63, 0
    while True:
        x = (rot((x + y + v[0] + f64(s, i + 8)) & M, 37) * k1) & M
        y = (rot((y + v[1] + f64(s, i + 48)) & M, 42) * k1) & M
        x ^= w[1]
        y = (y + v[0] + f64(s, i + 40)) & M
        z = (rot((z + w[0]) & M, 33) * k1) & M
        v = weak(s, i, (v[1] * k1) & M, (x + w[0]) & M)
        w = weak(s, i + 32, (z + w[1]) & M, (y + f64(s, i + 16)) & M)
        z, x = x, z
        i += 64
        left -= 64
        if left == 0:
            break
    return h16((h16(v[0], w[0]) + smix(y) * k1 + z) & M, (h16(v[1], w[1]) + x) & M)


def strcode64(text):
    """stringid_hash_n 0x141A09AC0 / stringid_raw_hash 0x141A09770: hashes the text including its NUL,
    seed = first char * 0x10000 + length (first char sign-extended, as the exe does)."""
    b = text.encode("utf-8")
    first = (b[0] - 256 if b[0] > 127 else b[0]) if b else 0
    seed1 = (first * 0x10000 + len(b)) & M
    return h16((city64(b + b"\0") - k2) & M, seed1) & 0xFFFFFFFFFFFF


if __name__ == "__main__":
    # values from emulating fox::FoxStrHash (0x1400234F0) in Ghidra on the retail exe
    for t, want in (("", 0xb8a0bf169f98), ("userId", 0x741e71ab13f7), ("GameObject", 0x4847c6b72750),
                    ("weatherType", 0xdc2ac89254b6), ("lg_prof_interval", 0x7f3631bcc814),
                    ("iostream stream error", 0x1df1503c8a19), ("stats.arenas.0.bins.0.allocated", 0x8eaaebb7efc7),
                    ("Min active:dirty page ratio per arena: %u:1\n", 0x956b39b3a803),
                    ("Function=[%s], DepthFailOp=[%s], StencilFailOp=[%s], PassOp=[%s]", 0x5c80199ce7db),
                    ("bins:     bin  size regs pgs    allocated      nmalloc      ndalloc      newruns       reruns      curruns\n", 0xd1380e418d1a),
                    ("VideoPlayer.AllocateMemoryPool() could not allocate memory. function must be called in block environment. size=%d, alignment=%d", 0x1f73f9c8af62)):
        assert strcode64(t) == want, (t, hex(strcode64(t)), hex(want))
    print("strcode64 matches the exe on all test strings")
