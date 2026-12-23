#!/usr/bin/env python3
import struct
import sys

d = open(sys.argv[1], 'rb').read()
arg = lambda k, v: (type(v)(int(sys.argv[sys.argv.index(k) + 1], 0)) if k in sys.argv else v)
nshow, ring, cnt = arg('-n', 16), arg('-ring', 0x4000), arg('-cnt', 512)
raw = arg('-raw', -1)
BASE = 0xBE000000
rows = []
for i in range(cnt):
    p0, ctl, p1, ext = struct.unpack_from('<IIII', d, ring + 16 * i)
    ln = (ctl >> 16) & 0x3FFF
    if not p0 or not ln or not (BASE <= p0 < BASE + len(d)):
        continue
    o = p0 - BASE
    pkt = d[o:o + ln]
    if len(pkt) < 64:
        continue
    plen, pq, cid, ptype, sq, seq, d2b, ecid, s2d, eopt = struct.unpack_from('<HHBBBBBBBB', pkt, 32)
    rows.append((i, cid, ecid, sq, seq, ln, pkt[64:], ctl >> 31))
    if i == raw:
        print(' '.join(f'{x:02x}' for x in pkt))
for i, cid, ecid, sq, seq, ln, pl, done in rows:
    print(f'{i:3d} seq {seq:3d} cid {cid:02x} ext {ecid:02x} {"set" if sq & 1 else "qry"} len {ln:4d} '
          f'{"" if done else "(not done) "}' + ' '.join(f'{x:02x}' for x in pl[:nshow]))
