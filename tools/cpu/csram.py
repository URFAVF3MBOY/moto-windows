#!/usr/bin/env python3
import struct, sys
d = open(sys.argv[1], 'rb').read()
base = 0x11B000
def u32(pa): return struct.unpack_from('<I', d, pa - base)[0]
for name, dom in (('L (cpu0-5)', 0x11BC10), ('B (cpu6-7)', 0x11BD30)):
    lut, prev = [], None
    for i in range(32):
        v = u32(dom + 4 * i)
        f = v & 0xFFF
        if f == prev: break
        lut.append((i, f, v)); prev = f
    print(f'{name} @ {dom:#x}: enable {u32(dom+0x84):#x} perf_state {u32(dom+0x88)} hw_state {u32(dom+0x8C):#x} latency {u32(dom+0x114)} us')
    print('   ' + ' '.join(f'[{i}]{f}' for i, f, v in lut))
    print('   raw ' + ' '.join(f'{v:08x}' for i, f, v in lut[:6]))
for off in (0x1208, 0x120C, 0x1210):
    print(f'thermal limit @ {0x11BC00+off:#x}: {u32(0x11BC00+off):#x}')
