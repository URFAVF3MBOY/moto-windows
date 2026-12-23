import sys, os, struct
a, b = sys.argv[1], sys.argv[2]
skip = ('kick0_end_e0000ac000.bin',)
for f in sorted(os.listdir(a)):
    if not (f.startswith('kick0_end_') and f.endswith('000.bin')) or f in skip or not os.path.exists(os.path.join(b, f)): continue
    if f.startswith('kick0_end_da'): continue
    va = int(f[len('kick0_end_'):-4], 16)
    x, y = open(os.path.join(a, f), 'rb').read(), open(os.path.join(b, f), 'rb').read()
    n = min(len(x), len(y)) // 4
    wx, wy = struct.unpack('<%dI' % n, x[:n*4]), struct.unpack('<%dI' % n, y[:n*4])
    d = [i for i in range(n) if wx[i] != wy[i]]
    if not d: continue
    print('  %x: %d words differ' % (va, len(d)))
    for i in d[:12]: print('    %x: %08x -> %08x' % (va + i*4, wx[i], wy[i]))
