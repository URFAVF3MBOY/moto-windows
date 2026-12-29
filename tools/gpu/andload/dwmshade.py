import struct, sys, os

RELAXED = 0
class Spv:
    def __init__(s): s.n = 1; s.dec = []; s.glob = []; s.body = []; s.cache = {}; s.ty = {}
    def id(s): s.n += 1; return s.n - 1
    def op(s, dst, o, *a): dst.append([((len(a) + 1) << 16) | o, *a])
    def t(s, key, o, *a):
        if key not in s.cache: i = s.id(); s.op(s.glob, o, i, *a); s.cache[key] = i
        return s.cache[key]
    def f(s, n=1):
        b = s.t('f', 22, 32)
        return b if n == 1 else s.t('f%d' % n, 23, b, n)
    def u(s): return s.t('u', 21, 32, 0)
    def ptr(s, cls, ty): return s.t(('p', cls, ty), 32, cls, ty)
    def c(s, v):
        k = ('c', v)
        if k not in s.cache: i = s.id(); s.op(s.glob, 43, s.f(), i, struct.unpack('<I', struct.pack('<f', v))[0]); s.cache[k] = i; s.ty[i] = 1
        return s.cache[k]
    def ci(s, v):
        k = ('i', v)
        if k not in s.cache: i = s.id(); s.op(s.glob, 43, s.u(), i, v); s.cache[k] = i
        return s.cache[k]
    def vecc(s, *v):
        k = ('v', v); e = [s.c(x) for x in v]
        if k not in s.cache: i = s.id(); s.op(s.glob, 44, s.f(len(v)), i, *e); s.cache[k] = i; s.ty[i] = len(v)
        return s.cache[k]
    def r(s, o, n, *a, hi=False):
        i = s.id(); s.op(s.body, o, s.f(n), i, *a); s.ty[i] = n
        if not hi: s.op(s.dec, 71, i, RELAXED)
        return i
    def bin(s, o, a, b, hi):
        n = max(s.ty[a], s.ty[b])
        return s.r(o, n, s.up(a, n, hi), s.up(b, n, hi), hi=hi)
    def up(s, a, n, hi=False): return a if s.ty[a] == n else s.r(80, n, *[a] * n, hi=hi)
    def add(s, a, b, hi=False): return s.bin(129, a, b, hi)
    def sub(s, a, b, hi=False): return s.bin(131, a, b, hi)
    def mul(s, a, b, hi=False): return s.bin(133, a, b, hi)
    def div(s, a, b, hi=False): return s.bin(136, a, b, hi)
    def dot(s, a, b): return s.r(148, 1, a, b)
    def ext(s, f, n, *a, hi=False): return s.r(12, n, s.glsl, f, *a, hi=hi)
    def max(s, a, b, hi=False): n = max(s.ty[a], s.ty[b]); return s.ext(40, n, s.up(a, n, hi), s.up(b, n, hi), hi=hi)
    def min(s, a, b, hi=False): n = max(s.ty[a], s.ty[b]); return s.ext(37, n, s.up(a, n, hi), s.up(b, n, hi), hi=hi)
    def sw(s, a, *k, hi=False):
        return s.r(81, 1, a, k[0], hi=hi) if len(k) == 1 else s.r(79, len(k), a, a, *k, hi=hi)
    def load(s, p, n, hi=False): return s.r(61, n, p, hi=hi)

def acrylic(mask):
    s = Spv(); s.glsl = s.id(); main = s.id(); name = struct.unpack('<2I', b'main\0\0\0\0')
    void = s.t('void', 19); fn = s.t('fn', 33, void); v4 = s.f(4)
    def var(cls, ty, *decs):
        i = s.id(); s.op(s.glob, 59, s.ptr(cls, ty), i, cls)
        for d in decs: s.op(s.dec, 71, i, *d)
        return i
    inp = [var(1, v4, (30, k)) for k in range(4 if mask else 3)]
    out = var(3, v4, (30, 0))
    img = s.t('img', 25, s.f(), 1, 0, 0, 0, 1, 0); simg = s.t('simg', 27, img)
    tex = [var(0, simg, (34, 2), (33, 128 + k)) for k in range(3 if mask else 2)]
    arr = s.t('arr', 28, v4, s.ci(6)); s.op(s.dec, 71, arr, 6, 16)
    blk = s.t('blk', 30, arr); s.op(s.dec, 71, blk, 2); s.op(s.dec, 72, blk, 0, 35, 0)
    ubo = var(2, blk, (34, 0), (33, 4))
    def const(k, hi=False):
        p = s.id(); s.op(s.body, 65, s.ptr(2, v4), p, ubo, s.ci(0), s.ci(k)); return s.load(p, 4, hi)
    def sample(k, uv):
        i = s.id(); s.op(s.body, 61, simg, i, tex[k]); return s.r(87, 4, i, uv)
    def where(k):
        p = s.load(inp[k], 4, True)
        return s.div(s.sw(p, 0, 1, hi=True), s.sw(p, 2, 2, hi=True), True)
    one, zero, tiny = s.c(1.0), s.c(0.0), s.c(1 / 1024)
    lum = s.vecc(0.3, 0.59, 0.11)
    def straight(rgb, a): return s.div(rgb, s.max(a, tiny))
    def bright(c, l):
        c = s.add(c, s.sub(l, s.dot(c, lum)))
        r, g, b = (s.sw(c, k) for k in range(3))
        hi, lo = s.max(s.max(r, g), b), s.min(s.min(r, g), b)
        k = s.max(s.div(s.sub(hi, one), s.max(s.sub(hi, l), tiny)), s.div(s.sub(zero, lo), s.max(s.sub(l, lo), tiny)))
        return s.add(c, s.mul(s.sub(l, c), s.max(k, zero)))
    def clamp(c): return s.min(s.max(c, zero), one)
    s.op(s.body, 54, void, main, 0, fn); s.op(s.body, 248, s.id())
    box = const(2, True)
    back = sample(0, s.min(s.max(where(1), s.sw(box, 0, 1, hi=True), True), s.sw(box, 2, 3, hi=True), True))
    lim, size = const(4, True), const(5, True)
    org, span = s.sw(lim, 0, 1, hi=True), s.sub(s.sw(lim, 2, 3, hi=True), s.sw(lim, 0, 1, hi=True), True)
    at = s.add(s.ext(8, 2, s.mul(where(2), s.sw(size, 0, 1, hi=True), True), hi=True), s.vecc(0.5, 0.5), True)
    at = s.div(s.sub(s.mul(at, s.sw(size, 2, 3, hi=True), True), org, True), span, True)
    noise = sample(1, s.add(s.mul(s.ext(10, 2, at, hi=True), span, True), org, True))
    c0, c1 = const(0), const(1)
    rgb, a = s.sw(back, 0, 1, 2), s.sw(back, 3)
    t0, a0 = s.sw(c0, 0, 1, 2), s.sw(c0, 3)
    t1, a1 = s.sw(c1, 0, 1, 2), s.sw(c1, 3)
    x = bright(straight(rgb, a), s.dot(straight(t0, a0), lum))
    x = clamp(s.add(s.add(s.mul(x, s.mul(a0, a)), s.mul(t0, s.sub(one, a))), s.mul(rgb, s.sub(one, a0))))
    a = s.sub(s.add(a, a0), s.mul(a, a0))
    y = bright(straight(t1, a1), s.dot(straight(x, a), lum))
    y = clamp(s.add(s.add(s.mul(y, s.mul(a, a1)), s.mul(x, s.sub(one, a1))), s.mul(t1, s.sub(one, a))))
    a = s.sub(s.add(a, a1), s.mul(a, a1))
    noise = s.mul(noise, s.c(0.02))
    o = s.r(80, 4, y, a)
    o = s.add(s.mul(o, s.sub(one, s.sw(noise, 3))), noise)
    k = s.sw(s.load(inp[0], 4), 3)
    if mask: k = s.mul(k, s.sw(sample(2, where(3)), 3))
    s.op(s.body, 62, out, s.mul(o, k)); s.op(s.body, 253); s.op(s.body, 56)
    head = []
    s.op(head, 17, 1); s.op(head, 11, s.glsl, *struct.unpack('<4I', b'GLSL.std.450\0\0\0\0')); s.op(head, 14, 0, 1)
    s.op(head, 15, 4, main, *name, *inp, out); s.op(head, 16, main, 7)
    return [0x07230203, 0x10300, 0, s.n, 0] + [w for part in (head, s.dec, s.glob, s.body) for i in part for w in i]

TABLE = [(0xa4fe4ec7, acrylic(True)), (0x1dcfee13, acrylic(False))]

with open(sys.argv[1], 'w', newline='\n') as f:
    f.write('/* made by dwmshade.py */\n')
    for k, (h, w) in enumerate(TABLE):
        f.write('static const uint32_t dwm_ps%d[] = {\n' % k + ''.join('    ' + ', '.join('0x%x' % x for x in w[i:i + 14]) + ',\n' for i in range(0, len(w), 14)) + '};\n')
    f.write('static const struct { uint32_t hash; const uint32_t *code; size_t size; } dwm_ps[] = {\n' + ''.join('    { 0x%08x, dwm_ps%d, sizeof(dwm_ps%d) },\n' % (h, k, k) for k, (h, w) in enumerate(TABLE)) + '};\n')
if len(sys.argv) > 2:
    for h, w in TABLE: open(os.path.join(sys.argv[2], '%08x.spv' % h), 'wb').write(struct.pack('<%dI' % len(w), *w))
