#!/usr/bin/env python3
import re
import struct
import sys

opt = lambda k, d: sys.argv[sys.argv.index(k) + 1] if k in sys.argv else d
n = int(opt('-n', 24))
raw = int(opt('-raw', '-1'), 0)
dump = opt('-dump', None)
pat = re.compile(r'^\s*\S+-\d+\s+\[(\d+)\].*?\s([\d.]+): (c[0-4]|ev): \([^)]*\)\s*(.*)$')
hx = lambda b: ' '.join(f'{x:02x}' for x in b)
cmds = []

def arrs(s):
    out = []
    for k in 'abcdefgh':
        m = re.search(r'\b' + k + r'=\{([^}]*)\}', s)
        if m:
            out += [int(x, 16) for x in m.group(1).split(',')]
    return out

def emit(ts, ln, b):
    p = b[:ln]
    if len(p) < 64:
        print(f'{ts:>12} TX  short {ln}')
        return
    cid, sq, seq, ecid = p[36], p[38], p[39], p[41]
    full = len(p) == ln
    print(f'{ts:>12} TX  cid {cid:02x} ext {ecid:02x} {"set" if sq & 1 else "qry"} seq {seq:3d} len {ln:4d}  ' +
          hx(p[64:64 + n]) + (' ...' if ln > 64 + n else '') + ('' if full else f' (only {len(p)} captured)'))
    if seq == raw:
        print(hx(p))
    if full:
        cmds.append(bytes(p))

pending = {}
for line in open(sys.argv[1], errors='replace'):
    m = pat.match(line)
    if not m:
        continue
    cpu, ts, ev, rest = m.groups()
    b = arrs(rest)
    if ev == 'c0':
        if cpu in pending:
            emit(*pending.pop(cpu))
        pending[cpu] = [ts, int(re.search(r'len=(\d+)', rest).group(1)), b]
    elif ev in ('c1', 'c2', 'c3', 'c4'):
        if cpu in pending:
            pending[cpu][2].extend(b)
    else:
        ln = (b[0] | (b[1] << 8)) if len(b) > 2 else 0
        p = b[:ln] if ln else b
        if len(p) < 32:
            continue
        eid, seq, eeid = p[24], p[25], p[26]
        extra = f' ext {eeid:02x}' if eid == 0xED else ''
        print(f'{ts:>12} RX  eid {eid:02x}{extra} seq {seq:3d} len {ln:4d}  ' + hx(p[32:32 + n]) +
              (' ...' if ln > 32 + n else ''))
for cpu in list(pending):
    emit(*pending.pop(cpu))
if dump:
    with open(dump, 'wb') as f:
        for c in cmds:
            f.write(struct.pack('<I', len(c)) + c)
    print(f'{len(cmds)} complete commands -> {dump}', file=sys.stderr)
