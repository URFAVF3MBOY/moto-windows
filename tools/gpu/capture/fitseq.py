import sys, struct
import glob
def code_words(path):
    for f in sorted(glob.glob(path + '/kick0_in_e0000*.bin')):
        if f.endswith('e0000ab000.bin'): continue
        b = open(f, 'rb').read()
        w = struct.unpack('<%dI' % (len(b) // 4), b[:len(b) // 4 * 4])
        if 0xa006108a in w: return w[w.index(0xa006108a):]
    raise SystemExit('no program in ' + path)
def instrs(path):
    w = code_words(path)
    e = next(i for i, x in enumerate(w) if (x & 0xFFFFF0FF) == 0x8000001C)
    out, cur = [], []
    for x in w[:e + 1]:
        cur.append(x)
        if x >> 31: out.append(cur); cur = []
    return out
for p in sys.argv[1:]:
    ins = instrs(p)
    pairs = [(ins[i], ins[i + 1]) for i in range(len(ins) - 1)
             if ins[i][0] & 0xF == 0 and len(ins[i]) == 3 and ins[i + 1][0] & 0x3F == 0xE and ins[i + 1] is not ins[-2]]
    print('==', p, len(pairs), 'loads')
    for kind, sel in (('addr add', 0), ('load', 1)):
        rows = [pr[sel] + [0x80000000] * (4 - len(pr[sel])) for pr in pairs]
        n = len(rows)
        print(' ', kind, ' '.join('%-27s' % ' '.join('%08x' % x for x in r[:3]) for r in rows[:2]), '...')
        for wi in range(4):
            for b in range(31):
                col = [(r[wi] >> b) & 1 for r in rows]
                if len(set(col)) < 2: continue
                follows = [kb for kb in range(5) if all(c == ((k >> kb) & 1) for k, c in enumerate(col))]
                follows_from2 = [kb for kb in range(5) if all(c == ((k >> kb) & 1) for k, c in enumerate(col) if k >= 2)]
                print('    w%d.b%-2d %s  %s' % (wi, b, ''.join(map(str, col)),
                      ('= k bit %d' % follows[0]) if follows else ('= k bit %d (from k=2)' % follows_from2[0]) if follows_from2 else ''))
