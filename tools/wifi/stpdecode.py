#!/usr/bin/env python3
import re
import sys

TYPES = {0: 'BT', 1: 'FM', 2: 'GPS', 3: 'WIFI', 4: 'WMT', 5: 'LTE', 6: 'CTRL', 7: 'GPS2'}
pat = re.compile(r'^\s*(\S+)-\d+\s+\[\d+\].*?\s([\d.]+): (\w+): .*?(?:len=(\d+) d=\{([^}]*)\}(?: e=\{([^}]*)\})?)?\s*$')
show_acks = '-a' in sys.argv
buf = {'TX': [], 'RX': []}

def drain(d, ts):
    b = buf[d]
    while len(b) >= 4:
        if b[0] & 0xC0 != 0x80 or ((b[0] + b[1] + b[2]) & 0xFF != b[3] and b[3] != 0):
            print(f'{ts:>12} {d} skip {b[0]:02x}')
            del b[0]
            continue
        seq, ack = (b[0] >> 3) & 7, b[0] & 7
        typ, plen = b[1] >> 4, ((b[1] & 0xF) << 8) | b[2]
        if plen == 0:
            if show_acks:
                print(f'{ts:>12} {d} ack={ack}')
            del b[:4]
            continue
        if len(b) < 4 + plen + 2:
            return
        p = b[4:4 + plen]
        print(f'{ts:>12} {d} seq={seq} ack={ack} {TYPES.get(typ, typ):4} ' + ' '.join(f'{x:02x}' for x in p))
        del b[:4 + plen + 2]

for line in open(sys.argv[1], errors='replace'):
    m = pat.match(line)
    if not m:
        continue
    task, ts, ev, ln, data, data2 = m.groups()
    if ev in ('hwon', 'swinit'):
        print(f'{ts:>12} ---- {ev}')
        continue
    if ev not in ('stptx', 'stprx') or ln is None:
        continue
    n = int(ln)
    b = [int(x, 16) for x in (data + (',' + data2 if data2 else '')).split(',')]
    if n > len(b):
        print(f'{ts:>12} {ev[3:].upper()} (frame of {n} bytes, only {len(b)} traced)')
        buf[ev[3:].upper()].clear()
        continue
    d = ev[3:].upper()
    buf[d].extend(b[:n])
    drain(d, ts)
