#!/usr/bin/env python3
import re
import sys

pat = re.compile(r'^\s*(\S+)-\d+\s+\[\d+\].*?\s([\d.]+): (\w+): \([^)]*\)\s*(.*)$')
last = None
count = 0

def flush():
    global last, count
    if last:
        print(f'{last[0]:>12} rd   {last[1]}' + (f'  x{count}' if count > 1 else ''))
    last, count = None, 0

def arr(s, key):
    m = re.search(key + r'=\{([^}]*)\}', s)
    return [int(x, 16) for x in m.group(1).split(',')] if m else []

for line in open(sys.argv[1], errors='replace'):
    m = pat.match(line)
    if not m:
        continue
    task, ts, ev, rest = m.groups()
    if ev == 'rr':
        a = re.search(r'a=(\S+)', rest).group(1)
        if last and last[1] == a:
            count += 1
            continue
        flush()
        last, count = (ts, a), 1
        continue
    flush()
    if ev == 'rw':
        a, v = re.search(r'a=(\S+) v=(\S+)', rest).groups()
        print(f'{ts:>12} wr   {a} = {v}')
    elif ev == 'pw':
        port, ln = re.search(r'port=(\S+) len=(\d+)', rest).groups()
        b = (arr(rest, 'd') + arr(rest, 'e'))[:int(ln)]
        print(f'{ts:>12} port {port} len {ln}: ' + ' '.join(f'{x:02x}' for x in b[:96]))
    elif ev in ('stptx', 'stprx'):
        ln = int(re.search(r'len=(\d+)', rest).group(1))
        b = (arr(rest, 'd') + arr(rest, 'e'))[:ln]
        print(f'{ts:>12} {ev[3:]:4} ' + ' '.join(f'{x:02x}' for x in b[:40]))
    else:
        print(f'{ts:>12} ---- {ev} {rest}')
flush()
