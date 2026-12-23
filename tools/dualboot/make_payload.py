#!/usr/bin/env python3
import argparse, struct, sys

FD_BASE = 0x40000000
MARKERS = {
    "sel_off":  0x53454C5F4F464600,
    "kentry":   0x4B454E5452590000,
    "fd_off":   0x46445F4F46460000,
    "fd_base":  0x46445F4241534500,
    "fd_size":  0x46445F53495A4500,
}

def align(x, a): return (x + a - 1) & ~(a - 1)

def decode_b(word, pc):
    if (word & 0xFC000000) != 0x14000000:
        sys.exit(f"code1 0x{word:08x} is not a B instruction - unexpected kernel header")
    imm = word & 0x03FFFFFF
    if imm & 0x02000000: imm -= 1 << 26
    return pc + imm * 4

def encode_b(pc, target):
    off = (target - pc) // 4
    assert -(1 << 25) <= off < (1 << 25)
    return 0x14000000 | (off & 0x03FFFFFF)

ap = argparse.ArgumentParser()
ap.add_argument("--image", required=True)
ap.add_argument("--fd", required=True)
ap.add_argument("--selector", required=True)
ap.add_argument("-o", "--out", required=True)
a = ap.parse_args()

img = bytearray(open(a.image, "rb").read())
fd = open(a.fd, "rb").read()
sel = bytearray(open(a.selector, "rb").read())

if img[56:60] != b"ARM\x64":
    sys.exit("not an uncompressed arm64 Image (decompress Image.gz first)")
code1 = struct.unpack_from("<I", img, 4)[0]
if code1 & 0xFC000000 != 0x14000000:
    sys.exit("Image already patched? code1 is not a plain B")
kentry = decode_b(code1, 4)
if len(fd) % 16 or len(fd) > 0x200000:
    sys.exit(f"FD size 0x{len(fd):x} must be 16-aligned and fit in 0x200000")

sel_off = align(len(img), 0x1000)
fd_off = align(sel_off + len(sel), 0x1000)

vals = {"sel_off": sel_off, "kentry": kentry, "fd_off": fd_off,
        "fd_base": FD_BASE, "fd_size": len(fd)}
for k, m in MARKERS.items():
    pat = struct.pack("<Q", m)
    i = sel.find(pat)
    if i < 0 or sel.find(pat, i + 1) >= 0:
        sys.exit(f"marker {k} not found exactly once in selector")
    struct.pack_into("<Q", sel, i, vals[k])

struct.pack_into("<I", img, 4, encode_b(4, sel_off))
out = bytearray(img)
out += b"\0" * (sel_off - len(out)) + sel
out += b"\0" * (fd_off - len(out)) + fd
open(a.out, "wb").write(out)
print(f"kernel entry  +0x{kentry:x}\nselector      +0x{sel_off:x}\nUEFI FD       +0x{fd_off:x} (0x{len(fd):x} bytes) -> 0x{FD_BASE:x}\n"
      f"payload size  0x{len(out):x} ({len(out)/1048576:.1f} MiB, Android-only was {len(img)/1048576:.1f} MiB)")
