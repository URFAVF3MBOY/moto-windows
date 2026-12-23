#!/usr/bin/env python3
import re
import struct
import sys

pat = re.compile(r'^\s*(.+-\d+)\s+\[(\d+)\].*?\s([\d.]+): q([0-8]): \([^)]*\)\s*(.*)$')
pend, cmds = {}, []

def done(e):
    n, parts = e
    b = b''.join(parts.get(i, b'') for i in range(9) if all(j in parts for j in range(i + 1)))
    if len(b) >= n >= 64:
        cmds.append(b[:n])
    else:
        print(f'incomplete: {n} bytes, probes {sorted(parts)}')

for line in open(sys.argv[1], errors='replace'):
    m = pat.match(line)
    if not m:
        continue
    task, i, rest = m.group(1), int(m.group(4)), m.group(5)
    b = bytes(int(x, 16) for k in 'abcd' for a in re.findall(r'\b' + k + r'=\{([^}]*)\}', rest) for x in a.split(','))
    if '(fault)' in rest and i * 256 < int(re.search(r'len=(\d+)', rest).group(1)) and not b:
        print('fault in probe', i)
    if task in pend and i in pend[task][1]:
        done(pend.pop(task))
    pend.setdefault(task, (int(re.search(r'len=(\d+)', rest).group(1)), {}))[1][i] = b
for e in pend.values():
    done(e)
cmds.sort(key=lambda c: 0)
open(sys.argv[2], 'wb').write(b''.join(struct.pack('<I', len(c)) + c for c in cmds))
print(len(cmds), 'commands')
