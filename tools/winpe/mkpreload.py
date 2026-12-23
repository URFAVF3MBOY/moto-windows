#!/usr/bin/env python3
import argparse, os, struct, sys

FILES = [
    ("EFI/BOOT/BOOTAA64.EFI",         "efi/boot/bootaa64.efi"),
    ("EFI/MICROSOFT/BOOT/BCD",        "efi/microsoft/boot/bcd"),
    ("BOOT/BCD",                      "boot/bcd?"),
    ("BOOT/BOOT.SDI",                 "boot/boot.sdi"),
    ("SOURCES/BOOT.WIM",              "sources/boot.wim"),
]
REGION_MAX = 0x3D000000
HDR_SIZE   = 0x1000
SECTOR     = 512
PART_LBA   = 2048

def find_ci(root, rel):
    cur = root
    for part in rel.split("/"):
        names = {n.lower(): n for n in os.listdir(cur)}
        if part.lower() not in names:
            return None
        cur = os.path.join(cur, names[part.lower()])
    return cur

def fits83(n):
    base, _, ext = n.partition(".")
    return len(base) <= 8 and len(ext) <= 3 and n == n.upper()

def name83(n):
    if fits83(n):
        base, _, ext = n.partition(".")
    else:
        base, _, ext = n.upper().partition(".")
        base = base[:6] + "~1"
        ext = ext[:3]
    return (base.ljust(8) + ext.ljust(3)).encode("ascii")

def lfn_entries(long_name, short11):
    csum = 0
    for b in short11:
        csum = (((csum & 1) << 7) + (csum >> 1) + b) & 0xFF
    u = [ord(c) for c in long_name] + [0]
    u += [0xFFFF] * ((-len(u)) % 13)
    parts = [u[i:i + 13] for i in range(0, len(u), 13)]
    out = b""
    for i in range(len(parts), 0, -1):
        p = parts[i - 1]
        seq = i | (0x40 if i == len(parts) else 0)
        e = bytearray(32)
        e[0] = seq
        struct.pack_into("<5H", e, 1, *p[0:5])
        e[11], e[12], e[13] = 0x0F, 0, csum
        struct.pack_into("<6H", e, 14, *p[5:11])
        struct.pack_into("<2H", e, 28, *p[11:13])
        out += bytes(e)
    return out

def named_entry(name, attr, cluster, size):
    short = name83(name)
    pre = b"" if fits83(name) else lfn_entries(name, short)
    return pre + dirent(short, attr, cluster, size)

def dirent(name11, attr, cluster, size):
    return struct.pack("<11sBBBHHHHHHHI", name11, attr, 0, 0, 0, 0x5821, 0x5821,
                       cluster >> 16, 0, 0x5821, cluster & 0xFFFF, size)

def build_fat32(entries, extra):
    total_data = sum(s for _, _, s in entries)
    spc = 8
    csize = spc * SECTOR
    dirs = {"": []}
    for dest, src, size in entries:
        parts = dest.split("/")
        for i in range(1, len(parts)):
            d = "/".join(parts[:i])
            if d not in dirs:
                dirs[d] = []
                dirs["/".join(parts[:i - 1])].append(("dir", parts[i - 1], d))
        dirs["/".join(parts[:-1])].append(("file", parts[-1], (src, size)))

    n_clusters = len(dirs) + sum((s + csize - 1) // csize for _, _, s in entries) + extra // csize
    n_clusters = max(n_clusters, 65525 + 16)
    reserved = 32
    fat_sectors = (n_clusters + 2) * 4 // SECTOR + 1
    fat_sectors = (fat_sectors + spc - 1) // spc * spc
    total_sectors = reserved + 2 * fat_sectors + n_clusters * spc
    img_size = total_sectors * SECTOR

    fat = [0] * (n_clusters + 2)
    fat[0], fat[1] = 0x0FFFFFF8, 0x0FFFFFFF
    nxt = [2]

    def alloc(nc):
        start = nxt[0]
        for i in range(nc):
            fat[start + i] = start + i + 1 if i < nc - 1 else 0x0FFFFFFF
        nxt[0] += nc
        return start

    dclus = {d: alloc(1) for d in sorted(dirs, key=lambda x: (x.count("/"), x))}
    fclus = {}
    for dest, src, size in entries:
        nc = max(1, (size + csize - 1) // csize)
        fclus[dest] = alloc(nc)

    data_start = (reserved + 2 * fat_sectors) * SECTOR

    def coff(c):
        return data_start + (c - 2) * csize

    out = bytearray()
    bs = bytearray(SECTOR)
    bs[0:3] = b"\xEB\x58\x90"
    bs[3:11] = b"MSWIN4.1"
    struct.pack_into("<HBHBHHBHHHII", bs, 11, SECTOR, spc, reserved, 2, 0, 0, 0xF8, 0, 63, 255, PART_LBA, total_sectors)
    struct.pack_into("<IHHIHH", bs, 36, fat_sectors, 0, 0, dclus[""], 1, 6)
    struct.pack_into("<BBBI11s8s", bs, 64, 0x80, 0, 0x29, 0x4D574D57, b"WINPE      ", b"FAT32   ")
    bs[510:512] = b"\x55\xAA"
    fsinfo = bytearray(SECTOR)
    struct.pack_into("<I", fsinfo, 0, 0x41615252)
    struct.pack_into("<III", fsinfo, 484, 0x61417272, n_clusters - (nxt[0] - 2), nxt[0])
    fsinfo[510:512] = b"\x55\xAA"

    return {
        "img_size": img_size, "bs": bs, "fsinfo": fsinfo, "reserved": reserved,
        "fat": fat, "fat_sectors": fat_sectors, "dirs": dirs, "dclus": dclus,
        "fclus": fclus, "coff": coff, "csize": csize,
    }

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso_root")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--extra-mb", type=int, default=16)
    ap.add_argument("--bcd", help="use this BCD instead of the ISO's efi/microsoft/boot/bcd "
                                  "(e.g. one with testsigning on: bcdedit /store BCD /set {default} testsigning on)")
    ap.add_argument("--wim", help="use this boot.wim instead of the ISO's sources/boot.wim (e.g. with drivers injected)")
    a = ap.parse_args()

    entries = []
    for dest, rel in FILES:
        optional = rel.endswith("?")
        rel = rel.rstrip("?")
        p = a.bcd if (a.bcd and dest == "EFI/MICROSOFT/BOOT/BCD") else             a.wim if (a.wim and dest == "SOURCES/BOOT.WIM") else find_ci(a.iso_root, rel)
        if p is None:
            if optional:
                continue
            sys.exit(f"missing in ISO: {rel}")
        entries.append((dest, p, os.path.getsize(p)))
        print(f"  {dest:28s} {os.path.getsize(p)/1048576:8.1f} MiB")

    L = build_fat32(entries, a.extra_mb << 20)
    disk_size = PART_LBA * SECTOR + L["img_size"]
    if HDR_SIZE + disk_size > REGION_MAX:
        sys.exit(f"image {L['img_size']/1048576:.0f} MiB does not fit the {REGION_MAX/1048576:.0f} MiB RAM region")

    with open(a.out, "wb") as f:
        f.truncate(HDR_SIZE + disk_size)
        f.seek(0)
        f.write(struct.pack("<8sQQQ", b"MWRAMDSK", HDR_SIZE, disk_size, 0))
        mbr = bytearray(SECTOR)
        struct.pack_into("<I", mbr, 440, 0x4D57434E)
        sectors = L["img_size"] // SECTOR
        struct.pack_into("<B3sB3sII", mbr, 446, 0x80, bytes([0xFE, 0xFF, 0xFF]), 0x0C, bytes([0xFE, 0xFF, 0xFF]), PART_LBA, sectors)
        mbr[510:512] = bytes([0x55, 0xAA])
        f.seek(HDR_SIZE)
        f.write(mbr)
        base = HDR_SIZE + PART_LBA * SECTOR

        def w(off, data):
            f.seek(base + off)
            f.write(data)

        w(0, L["bs"]); w(SECTOR, L["fsinfo"]); w(6 * SECTOR, L["bs"]); w(7 * SECTOR, L["fsinfo"])
        fatb = struct.pack(f"<{len(L['fat'])}I", *L["fat"])
        for i in range(2):
            w((L["reserved"] + i * L["fat_sectors"]) * SECTOR, fatb)

        for d, items in L["dirs"].items():
            buf = bytearray()
            if d:
                parent = "/".join(d.split("/")[:-1])
                pc = L["dclus"][parent] if parent else 0
                buf += dirent(b".          ", 0x10, L["dclus"][d], 0)
                buf += dirent(b"..         ", 0x10, pc, 0)
            else:
                buf += dirent(b"WINPE      ", 0x08, 0, 0)
            for kind, name, ref in items:
                if kind == "dir":
                    buf += named_entry(name, 0x10, L["dclus"][ref], 0)
                else:
                    src, size = ref
                    dest = (d + "/" if d else "") + name
                    buf += named_entry(name, 0x20, L["fclus"][dest], size)
            assert len(buf) <= L["csize"]
            w(L["coff"](L["dclus"][d]), bytes(buf))

        for dest, src, size in entries:
            f.seek(base + L["coff"](L["fclus"][dest]))
            with open(src, "rb") as s:
                while True:
                    chunk = s.read(8 << 20)
                    if not chunk:
                        break
                    f.write(chunk)

    print(f"preload blob: {(HDR_SIZE + disk_size)/1048576:.1f} MiB (MBR disk, FAT32 at LBA {PART_LBA}) -> {a.out}")

if __name__ == "__main__":
    main()
