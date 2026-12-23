#!/usr/bin/env python3
import struct
import sys

ADDRESS = (0x34, 0x37)
REGS, PROGRAM, SETTINGS = 96, 2048, 1024
RE, RA = 0x9D00, 0x9D02

def files(d, dev):
    count, first = struct.unpack_from("<2I", d, 0x38)
    for i in range(count):
        e = struct.unpack_from("<10I", d, first + 64 * i)
        if e[5] & 0xFFFF != dev or e[6] >> 16 != 0 or e[7] != 7:
            continue
        b = d[e[9]:e[9] + e[8]]
        out = {}
        for k in range(struct.unpack_from("<I", b, 60)[0]):
            off = 60 + struct.unpack_from("<I", b, 64 + 8 * k)[0]
            kind, size = struct.unpack_from("<I", b, off + 8)[0], struct.unpack_from("<I", b, off + 16)[0]
            out[kind] = b[off + 60:off + 60 + size]
        return out
    raise SystemExit(f"nothing for amplifier {dev}")

def words(b, size):
    base = struct.unpack_from("<I", b)[0] & 0xFFFF if b[2:4] == b"\0\0" else struct.unpack_from("<I", b, 4)[0]
    w = list(struct.unpack_from(f"<{(len(b) - 12) // 2}H", b, 12))
    if len(w) > size:
        raise SystemExit("too long")
    return base, w

def main():
    d = open(sys.argv[1], "rb").read()
    mohm = [int(x) for x in sys.argv[3:5]]
    out = b"MWAMP002" + struct.pack("<2I", 2, 0)
    for dev, address in enumerate(ADDRESS):
        f = files(d, dev)
        n = struct.unpack_from("<I", f[0])[0]
        regs = [struct.unpack_from("<2H", f[0], 4 + 4 * j) for j in range(n)] + [(0, 0)] * (REGS - n)
        pa, program = words(f[33], PROGRAM)
        sa, settings = words(f[16], SETTINGS)
        if mohm:
            ra = settings[RA - sa] | settings[RA - sa + 1] << 16
            re = (mohm[dev] + ra * 1000 // 4096) * 4096 // 1000
            settings[RE - sa:RE - sa + 2] = re & 0xFFFF, re >> 16
        out += struct.pack("<6I", address, n, pa, len(program), sa, len(settings))
        out += b"".join(struct.pack("<2H", *p) for p in regs)
        out += struct.pack(f"<{PROGRAM}H", *program, *[0] * (PROGRAM - len(program)))
        out += struct.pack(f"<{SETTINGS}H", *settings, *[0] * (SETTINGS - len(settings)))
        print(f"amplifier {address:x}: {n} registers, program {pa:x} + {len(program):x}, settings {sa:x} + {len(settings):x},"
              f" resistance {settings[RE - sa]:x}")
    open(sys.argv[2], "wb").write(out)
    print(f"{sys.argv[2]}: {len(out)} bytes")

if __name__ == "__main__":
    main()
