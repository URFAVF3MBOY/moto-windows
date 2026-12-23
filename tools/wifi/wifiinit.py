#!/usr/bin/env python3
import struct
import sys

SKIP = {0x03, 0x07, 0x09, 0x13, 0x16, 0x1c, 0x61, 0x62}
data = open(sys.argv[1], 'rb').read()
cmds, o = [], 0
while o + 4 <= len(data):
    n = struct.unpack_from('<I', data, o)[0]
    cmds.append(data[o + 4:o + 4 + n])
    o += 4 + n
out = []
for c in cmds:
    cid, p = c[36], c[64:]
    if cid in SKIP:
        continue
    out.append(c)
    if cid == 0x11 and len(p) >= 2 and p[0] == 0 and p[1] == 1:
        break
else:
    sys.exit('no BSS 0 activation found')
body = b''.join(struct.pack('<I', len(c)) + c for c in out)
blob = b'MWWFINIT' + struct.pack('<II', len(out), 16 + len(body)) + body
open(sys.argv[2], 'wb').write(blob)
print(f'{len(out)} commands, {len(blob)} bytes -> {sys.argv[2]}')
for c in out:
    print(f'  cid {c[36]:02x} len {len(c)}')
