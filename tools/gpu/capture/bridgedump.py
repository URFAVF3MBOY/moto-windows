import sys, struct
GROUPS = {1: 'SRVCORE', 2: 'SYNC', 6: 'MM', 11: 'DMABUF', 13: 'CACHE', 19: 'DEVMEMHIST', 23: 'SYNCTRACK',
          128: 'RGXTQ', 129: 'RGXCMP', 130: 'RGXTA3D', 136: 'KICKSYNC', 138: 'RGXTQ2'}
d = open(sys.argv[1], 'rb').read()
mx = int(sys.argv[2]) if len(sys.argv) > 2 else 64
o = n = 0
while o + 24 <= len(d):
    magic, b, f, isz, osz, r = struct.unpack_from('<6I', d, o)
    if magic == 0x31504d4d:
        o += 24
        print('     mmap pmr %x len %x: %s ..' % (b, f, d[o:o + min(isz, 32)].hex(' ', 4))); o += isz
        continue
    if magic == 0x314d4e48:
        o += 24
        print('     heap %d.%d name "%s"' % (b, f, d[o:o + isz - 1].decode())); o += isz
        continue
    if magic != 0x31475242: print('bad record at', o); break
    o += 24
    i = d[o:o + isz]; o += isz
    ou = d[o:o + osz]; o += osz
    print('%4d %s.%d in %d out %d r %d' % (n, GROUPS.get(b, b), f, isz, osz, r))
    print('     in : ' + i[:mx].hex(' ', 4) + (' ..' if isz > mx else ''))
    print('     out: ' + ou[:mx].hex(' ', 4) + (' ..' if osz > mx else ''))
    n += 1
