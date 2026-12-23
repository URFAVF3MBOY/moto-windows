import struct, sys

SECT = ["META_CODE", "META_PRIVATE_DATA", "META_COREMEM_CODE", "META_COREMEM_DATA", "MIPS_CODE", "MIPS_EXC",
        "MIPS_BOOT_CODE", "MIPS_PRIVATE_DATA", "MIPS_BOOT_DATA", "MIPS_STACK", "RISCV_UNCACHED_CODE",
        "RISCV_CACHED_CODE", "RISCV_PRIVATE_DATA", "RISCV_COREMEM_CODE", "RISCV_COREMEM_DATA"]
TYPE = ["NONE", "FW_CODE", "FW_DATA", "FW_COREMEM_CODE", "FW_COREMEM_DATA"]

fw = open(sys.argv[1], "rb").read()
off = len(fw) - 4096
ver, hlen, n, esz = struct.unpack_from("<4I", fw, off)
bvnc, = struct.unpack_from("<Q", fw, off + 16)
page, flags = struct.unpack_from("<2I", fw, off + 24)
b, v, nn, c = bvnc >> 48, (bvnc >> 32) & 0xFFFF, (bvnc >> 16) & 0xFFFF, bvnc & 0xFFFF
print(f"file {len(fw)} bytes, info at {off:#x}: version {ver}, header {hlen}, {n} entries x {esz}, "
      f"BVNC {b}.{v}.{nn}.{c}, FW page {page:#x}, flags {flags:#x}")
for i in range(n):
    e = struct.unpack_from("<6I", fw, off + hlen + i * esz)
    print(f"  {SECT[e[0]] if e[0] < len(SECT) else e[0]:20} {TYPE[e[1]] if e[1] < len(TYPE) else e[1]:16} "
          f"base {e[2]:#010x} max {e[3]:#8x} alloc {e[4]:#8x} at {e[5]:#8x}")

CMDS = {0: "LOADMEM", 1: "LOADCORE", 2: "LOADMMREG", 3: "START_THREADS", 4: "ZEROMEM", 5: "CONFIG"}
slcode, sldata = struct.unpack_from("<2I", fw, 4)
p = sldata
print(f"LDR: SLCode {slcode:#x} SLData {sldata:#x}")
while True:
    cmd, ln, nxt = struct.unpack_from("<HHI", fw, p)
    d = struct.unpack_from("<4I", fw, p + 8)
    c = cmd & 0xF
    if cmd & 0x10:
        print(f"  {p:#07x} comment")
    elif c == 0:
        l2tag, l2len = struct.unpack_from("<HH", fw, d[1])
        print(f"  {p:#07x} LOADMEM  addr {d[0]:#010x} len {l2len - 6:#x} (L2 at {d[1]:#x})")
    elif c == 4:
        print(f"  {p:#07x} ZEROMEM  addr {d[0]:#010x} len {d[1]:#x}")
    elif c == 5:
        l2tag, l2len = struct.unpack_from("<HH", fw, d[0])
        q, end = d[0] + 4, d[0] + l2len - 2
        while q < end:
            t = struct.unpack_from("<I", fw, q)[0]
            if t == 2:
                r, v = struct.unpack_from("<2I", fw, q + 4)
                print(f"  {p:#07x} CONFIG   write {r:#010x} = {v:#010x}")
                q += 12
            else:
                print(f"  {p:#07x} CONFIG   type {t} (not handled)")
                break
    else:
        print(f"  {p:#07x} {CMDS.get(c, c)} {[hex(x) for x in d]}")
    if nxt == 0xFFFFFFFF:
        break
    p = nxt
