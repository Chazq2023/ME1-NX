#!/usr/bin/env python3
"""The game's own PowerPC code against the native versions (app/me1_src/me1_native_cpu.cpp), on random data.

  python3 tools/tests/native_cpu/native_test.py [--image out/default_image.bin] [--seconds 25]

The game's code comes from the user's own copy (out/default_image.bin, made by the codegen) and runs in ppcrun.py; the
native cores are compiled for this computer. Compared: for the garbage collection every byte of the object heap after
the pass; for the glyph packer the place of every rectangle, and that both find no room at the same time.
"""
import argparse, ctypes, os, random, struct, subprocess, sys, tempfile, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..', '..')]
from ppc_mini import Image
from ppcrun import run

ap = argparse.ArgumentParser()
ap.add_argument('--image', default=os.path.join(HERE, '../../../out/default_image.bin'))
ap.add_argument('--seconds', type=float, default=25)
ap.add_argument('--only', default='', help='packer or garbage')
A = ap.parse_args()
IMG = Image(A.image, 0x82000000)
HEAP, SIZE = 0x40000000, 4 << 20
OWN = 0x90000000   # the address of the test's AddReferencedObjects


class Mem:
    def __init__(s): s.heap = bytearray(SIZE); s.other = {}
    def load(s, a, n):
        if HEAP <= a < HEAP + SIZE: return int.from_bytes(s.heap[a - HEAP:a - HEAP + n], 'big')
        v = 0
        for i in range(n):
            x = a + i
            b = s.other.get(x)
            if b is None: b = IMG.byte(x) if 0x82000000 <= x < 0x82000000 + len(IMG.data) else 0
            v = v << 8 | b
        return v
    def store(s, a, n, v):
        b = (v & ((1 << 8 * n) - 1)).to_bytes(n, 'big')
        if HEAP <= a < HEAP + SIZE: s.heap[a - HEAP:a - HEAP + n] = b
        else:
            for i, x in enumerate(b): s.other[a + i] = x


def gc_case(rnd, lib):
    m = Mem(); top = [HEAP + 0x100]
    def alloc(n, align=16):
        top[0] = (top[0] + align - 1) & ~(align - 1); a = top[0]; top[0] += n; return a
    w = lambda a, v: m.store(a, 4, v)
    base_vt, own_vt = alloc(256), alloc(256)
    for vt, t in ((base_vt, 0x823621D0), (own_vt, OWN)): w(vt + 56, 0x822419B8); w(vt + 216, t)
    n_cls, n_obj = rnd.randint(2, 8), rnd.randint(20, 160)
    classes = [alloc(400) for _ in range(n_cls)]
    objs = [alloc(rnd.choice((700, 704, 720))) for _ in range(n_obj)]
    every = classes + objs; rnd.shuffle(every)
    pick = lambda: rnd.choice(every) if rnd.random() < 0.7 else 0
    def fill_array(at, n):
        d = alloc(4 * n + 4, 4); w(at, d); w(at + 4, n)
        for i in range(n): w(d + 4 * i, pick())
    # A class's token stream: (type, offset, return count), as Unreal builds it. Layout of an object: 64..640.
    layouts = []
    for c in classes:
        toks, fields, off = [], [], 64
        for _ in range(rnd.randint(0, 9)):
            k = rnd.choice((1, 1, 1, 2, 3, 3, 4, 4, 5, 7))
            if k in (1, 2): toks.append((k, off, 0)); fields.append((k, off)); off += rnd.choice((4, 8, 60))
            elif k == 7: toks.append((k, off, 0)); fields.append((k, off)); off += 12
            elif k == 3: toks.append((k, off, 0)); fields.append((k, off)); off += 12
            elif k == 5:
                stride, cnt = 8, rnd.randint(1, 4)
                toks += [(5, 0, 0), stride, cnt, (1, off, 1)]
                fields.append((5, off, stride, cnt)); off += stride * cnt
            else:
                stride = 24; inner = rnd.choice(('one', 'nested'))
                if inner == 'one':   # {object, array of objects}
                    toks += [(4, off, 0), stride, ('skip', 3, 0), (1, 0, 0), (3, 4, 1)]
                else:                # {object, array of {object}}
                    toks += [(4, off, 0), stride, ('skip', 6, 1), (1, 0, 0), (4, 4, 0), 8, ('skip', 2, 0), (1, 4, 2)]
                fields.append((4, off, stride, inner)); off += 12
            if off > 560: break
        toks.append((6, 0, 0))
        t = alloc(4 * len(toks) + 4, 4)
        for i, k in enumerate(toks):
            if isinstance(k, int): v = k
            elif k[0] == 'skip': v = k[2] << 24 | k[1]   # from this word to after the array; levels its last token leaves besides this one
            else: v = k[2] << 24 | k[0] << 16 | k[1]
            w(t + 4 * i, v)
        w(c + 352, t); w(c + 356, len(toks)); layouts.append(fields)
    none = alloc(8); w(none, 6 << 16)
    for c in classes:   # classes are objects of the class of classes, which has no references of its own
        w(c, base_vt); w(c + 52, classes[0])
    layouts[0] = []; w(classes[0] + 352, none)
    for o in objs:
        ci = rnd.randrange(n_cls); own = rnd.random() < 0.2
        w(o, own_vt if own else base_vt); w(o + 52, classes[ci])
        for fl in layouts[ci]:
            k, at = fl[0], o + fl[1]
            if k in (1, 2): w(at, pick())
            elif k == 7: w(at, pick()); w(at + 4, 0x1234); w(at + 8, 0x77)
            elif k == 3: fill_array(at, rnd.choice((0, 0, 1, 5, 40)))
            elif k == 5:
                for i in range(fl[3]): w(at + i * fl[2], pick())
            else:
                n = rnd.choice((0, 1, 3)); d = alloc(fl[2] * n + 4, 4); w(at, d); w(at + 4, n)
                for i in range(n):
                    e = d + i * fl[2]; w(e, pick())
                    if fl[3] == 'one': fill_array(e + 4, rnd.choice((0, 2)))
                    else:
                        q = rnd.choice((0, 0, 2)); dd = alloc(8 * q + 4, 4); w(e + 4, dd); w(e + 8, q)
                        for j in range(q): w(dd + 8 * j + 4, pick())
        if own:
            n = rnd.randint(0, 6); w(o + 640, n)
            for i in range(n): w(o + 644 + 4 * i, rnd.choice(every))
    keep = rnd.choice((0, 1 << 5, 0xFFFFFFFFFFFFFFFF))
    for o in every:
        f = rnd.getrandbits(8) & ~(1 << 5)
        if rnd.random() < 0.06: f |= 1 << 14
        if rnd.random() < 0.06: f |= 1 << 5
        if rnd.random() < 0.15: f |= 1 << 61
        if rnd.random() < 0.5: f |= 1 << 12
        m.store(o + 8, 8, f)
    holes = [0] * rnd.randint(0, 5); ls = every + holes; rnd.shuffle(ls)
    glist = alloc(4 * len(ls), 4)
    for i, o in enumerate(ls): w(glist + 4 * i, o)
    first = rnd.randint(0, 3)
    low, high = (min(objs), min(objs) + 2000) if rnd.random() < 0.5 else (0, 0)
    # those before the first and in the permanent pool are never marked, so they stay as they are
    G = lambda a, v: m.store(a, 4, v)
    G(0x82EC12E0, glist); G(0x82EC12E4, len(ls)); G(0x82EAE9E8, first); G(0x82EAE9F0, low); G(0x82EAE9F4, high)
    before = bytes(m.heap)
    array = 0x70030000
    scratch = [0x70100000]
    def realloc(g, f, mem):  # sub_822100F8(pointer, bytes, align)
        new = scratch[0]; scratch[0] += (g[4] & 0xFFFFFFFF) + 64
        if g[3]:
            for i in range(0, min(g[4] & 0xFFFFFFFF, 8192), 4): mem.store(new + i, 4, mem.load((g[3] & 0xFFFFFFFF) + i, 4))
        g[3] = new
    def own_code(g, f, mem):
        o, arr = g[3] & 0xFFFFFFFF, g[4] & 0xFFFFFFFF
        for i in range(mem.load(o + 640, 4)):
            t = mem.load(o + 644 + 4 * i, 4); h = mem.load(t + 8, 4)
            if h & 2:
                mem.store(t + 8, 4, h & ~2); mem.store(0x70040000, 4, t); g[3], g[4] = arr, 0x70040000
                sub = list(g); run(IMG, 0x824BF0C0, (), mem, 4000, (), calls, sub)
    def build(g, f, mem): a = (g[3] & 0xFFFFFFFF) + 12; mem.store(a, 4, mem.load(a, 4) | 0x1000)
    calls = {0x822100F8: realloc, 0x82210A50: lambda g, f, mem: g.__setitem__(3, classes[0]), 0x82303830: build,
             OWN: own_code, 0x82210150: lambda g, f, mem: None}
    for a in range(array, array + 16, 4): m.store(a, 4, 0)
    run(IMG, 0x82302410, (array, keep), m, 600_000, (), calls)
    mine = (ctypes.c_uint8 * SIZE).from_buffer_copy(before)
    seen = lib.gc_run(mine, glist, len(ls), first, low, high, classes[0], keep, OWN)
    mine = bytes(mine)
    if mine != bytes(m.heap):
        d = [i for i in range(SIZE) if mine[i] != m.heap[i]]
        raise SystemExit(f'garbage collection: {len(d)} bytes differ, the first at {HEAP + d[0]:08X}')
    assert seen == m.load(0x82EAE950, 4), ('objects seen', seen, m.load(0x82EAE950, 4))
    marked = sum(1 for o in every if m.load(o + 8, 8) >> 33 & 1)
    return len(every), marked, before != mine


def pack_case(rnd, lib):
    m = Mem(); P, RECTS, ANCH, VT, TEX = HEAP + 0x100, HEAP + 0x10000, HEAP + 0x80000, HEAP + 0x200, HEAP + 0x300
    tw, th = rnd.choice(((64, 64), (128, 64), (200, 130), (256, 256)))
    w = lambda a, v: m.store(a, 4, v)
    w(P, TEX); w(TEX, VT); w(VT + 20, 0x90000010); w(VT + 28, 0x90000020)
    w(P + 20, RECTS); w(P + 24, 0); w(P + 28, 9999); w(P + 36, ANCH); w(P + 40, 1); w(P + 44, 9999)
    w(ANCH, 0); w(ANCH + 4, 0)
    # The two lists are given their room beforehand, so growing one is only its new count.
    grow = lambda g, f, mem: mem.store((g[3] & 0xFFFFFFFF) + 8, 4, g[4])
    def move(g, f, mem):   # memmove
        d, s, n = (g[i] & 0xFFFFFFFF for i in (3, 4, 5)); b = bytes(mem.heap[s - HEAP:s - HEAP + n]); mem.heap[d - HEAP:d - HEAP + n] = b
    calls = {0x90000010: lambda g, f, mem: g.__setitem__(3, tw), 0x90000020: lambda g, f, mem: g.__setitem__(3, th),
             0x82B5F1C0: grow, 0x82B5F288: grow, 0x82AC5400: move}
    big = rnd.choice((12, 24, 60)); placed = full = 0; out = (ctypes.c_int32 * 4)()
    for _ in range(rnd.randint(10, 90)):
        gw, gh = rnd.randint(0 if rnd.random() < 0.1 else 1, big), rnd.randint(0 if rnd.random() < 0.1 else 1, big)
        nr, na = m.load(P + 24, 4), m.load(P + 40, 4)
        rects, anch = bytes(m.heap[0x10000:0x10000 + 16 * nr]), bytes(m.heap[0x80000:0x80000 + 8 * na])
        mine = lib.pack_find(rects, nr, anch, na, tw, th, gw, gh, out)
        r3, _ = run(IMG, 0x82B5FE38, (P, HEAP + 0x400, HEAP + 0x404, gw, gh), m, 50_000_000, (), calls)
        assert (r3 & 0xFF) == mine, ('found', r3, mine)
        if mine:
            x, y = m.load(HEAP + 0x400, 4), m.load(HEAP + 0x404, 4)
            assert (x, y) == (out[0], out[2]), ('place', (x, y), tuple(out))
            q = tuple(m.load(RECTS + 16 * nr + 4 * i, 4) for i in range(4))
            assert q == tuple(out), ('rectangle', q, tuple(out))
            placed += 1
        else: full += 1
        if not mine and rnd.random() < 0.3:   # the next texture: both lists begin again
            w(P + 24, 0); w(P + 40, 1); w(ANCH, 0); w(ANCH + 4, 0)
    return placed, full


def main():
    with tempfile.TemporaryDirectory() as t:
        so = os.path.join(t, 'native.dylib')
        sdk = subprocess.run(['xcrun', '--show-sdk-path'], capture_output=True, text=True).stdout.strip() if sys.platform == 'darwin' else ''
        inc = ['-isysroot', sdk, '-isystem', sdk + '/usr/include/c++/v1'] if sdk else []
        subprocess.run(['c++', *inc, '-std=c++20', '-O2', '-Wall', '-shared', '-fPIC', '-o', so, os.path.join(HERE, 'native_test.cpp')], check=True)
        lib = ctypes.CDLL(so); lib.gc_run.argtypes = [ctypes.c_void_p] + [ctypes.c_uint32] * 6 + [ctypes.c_uint64, ctypes.c_uint32]
        lib.gc_run.restype = ctypes.c_uint32
        for name, case in (('packer', pack_case), ('garbage collection', gc_case)):
            if not name.startswith(A.only): continue
            end, seed, tot = time.time() + A.seconds, 0, [0, 0]
            while time.time() < end:
                r = case(random.Random(seed), lib); tot = [a + b for a, b in zip(tot, r)]; seed += 1
            print(f'{name}: {seed} cases, all the same; '
                  + ('{} rectangles placed, {} times no room'.format(*tot) if case is pack_case
                     else '{} objects, {} left unreachable'.format(*tot)))


if __name__ == '__main__':
    main()
