import hashlib, struct, sys
import pefile

BASE = 0x1C0000000
NOP = 0xD503201F
def B(src, dst):
    return 0x14000000 | (((dst - src) >> 2) & 0x3FFFFFF)

PATCHES = [
    (0x1C0004A04, None, NOP),
    (0x1C0004AA4, None, B(0x1C0004AA4, 0x1C0004AF4)),
    (0x1C0004D78, None, NOP),
    (0x1C0007CA0, None, B(0x1C0007CA0, 0x1C0007CB0)),
    (0x1C00096CC, None, B(0x1C00096CC, 0x1C00096D8)),
    (0x1C0009A8C, None, B(0x1C0009A8C, 0x1C0009AC0)),
    (0x1C0009564, None, B(0x1C0009564, 0x1C0009558)),
]
ORIG = {
    0x1C0004A04: "bl", 0x1C0004AA4: "tbz", 0x1C0004D78: "tbnz",
    0x1C0007CA0: "tbz", 0x1C00096CC: "tbz", 0x1C0009A8C: "tbz", 0x1C0009564: "b.cond",
}

src, dst = sys.argv[1], sys.argv[2]
pe = pefile.PE(src)
assert pe.OPTIONAL_HEADER.ImageBase == BASE
data = bytearray(open(src, "rb").read())
for va, _, new in PATCHES:
    off = pe.get_offset_from_rva(va - BASE)
    old = struct.unpack_from("<I", data, off)[0]
    kind = ORIG[va]
    ok = (kind == "bl" and (old >> 26) == 0x25) or (kind == "tbz" and (old >> 24) == 0x36) or (kind == "tbnz" and (old >> 24) == 0x37) or (kind == "b.cond" and (old >> 24) == 0x54)
    if not ok:
        sys.exit(f"unexpected instruction {old:08x} at {va:x} (expected {kind}): different storufs build?")
    struct.pack_into("<I", data, off, new)
    print(f"{va:x}: {old:08x} -> {new:08x}")
open(dst, "wb").write(data)
pe2 = pefile.PE(dst)
pe2.OPTIONAL_HEADER.CheckSum = pe2.generate_checksum()
pe2.write(dst)
print("written", dst, hashlib.sha256(open(dst, "rb").read()).hexdigest()[:16])
