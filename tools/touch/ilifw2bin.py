#!/usr/bin/env python3
import argparse, struct, sys

MAX_HEX = 256 * 1024
DLM_START_ADDRESS = 0x20610
AP, DATA, TUNING, PEN = 1, 2, 3, 10
NAMES = {AP: "AP", DATA: "DATA", TUNING: "TUNING", PEN: "PEN"}

def crc32_ili(buf):
    crc = 0xFFFFFFFF
    for b in buf:
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) if crc & 0x80000000 else (crc << 1)
            crc &= 0xFFFFFFFF
    return crc

def parse_hex(text):
    img = bytearray(b"\xff" * MAX_HEX)
    blocks = {}
    ex = 0
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith(":"):
            continue
        n = int(line[1:3], 16); addr = int(line[3:7], 16); typ = int(line[7:9], 16)
        data = line[9:9 + 2 * n]
        if typ == 0x04:
            ex = int(data[0:4], 16)
        elif typ == 0x02:
            ex = int(data[0:4], 16) >> 12
        elif typ == 0xAF:
            num = int(data[12:14], 16)
            blocks.setdefault(num, {})
            blocks[num]["start"] = int(data[0:6], 16)
            blocks[num]["end"] = int(data[6:12], 16)
        elif typ == 0xB0:
            num = int(data[6:8], 16)
            blocks.setdefault(num, {})["fix"] = int(data[0:6], 16)
        full = addr + (ex << 16)
        if typ == 0x00:
            for k in range(n):
                img[full + k] = int(data[2 * k:2 * k + 2], 16)
    return img, blocks

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("hex")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()

    img, blocks = parse_hex(open(a.hex, "r", errors="replace").read())
    def mem_start(num, default):
        return blocks.get(num, {}).get("fix", default)

    out = []
    data_len = lambda n: blocks[n]["end"] - blocks[n]["start"] + 1
    if AP not in blocks or DATA not in blocks or TUNING not in blocks:
        sys.exit(f"missing AP/DATA/TUNING blocks: have {sorted(blocks)}")
    ms = {AP: mem_start(AP, 0), DATA: mem_start(DATA, DLM_START_ADDRESS)}
    ms[TUNING] = mem_start(TUNING, ms[DATA] + data_len(DATA))
    order = [AP, DATA, TUNING] + ([PEN] if PEN in blocks and data_len(PEN) > 0 else [])
    if PEN in order:
        ms[PEN] = mem_start(PEN, 0)

    for num in order:
        st, ln = blocks[num]["start"], data_len(num)
        raw = bytes(img[st:st + ln])
        crc = crc32_ili(raw[:ln - 4])
        tail = int.from_bytes(raw[ln - 4:], "big")
        out.append((num, ms[num], ln, crc, raw))
        print(f"{NAMES[num]:7} hex 0x{st:06x}-0x{st+ln-1:06x} -> IRAM 0x{ms[num]:06x} len 0x{ln:x}  "
              f"crc {crc:08x} (calc len 0x{ln-4:x}) tail {tail:08x} {'OK' if tail == crc else 'MISMATCH'}")

    hdr = bytearray(b"MWTPFW01" + struct.pack("<II", len(out), 0))
    off = len(hdr) + 16 * len(out)
    off = (off + 15) & ~15
    table, blob = bytearray(), bytearray()
    for num, m, ln, crc, raw in out:
        table += struct.pack("<IIII", m, ln, crc, off + len(blob))
        blob += raw + b"\xff" * ((-len(raw)) % 16)
    res = hdr + table
    res += b"\x00" * (off - len(res)) + blob
    open(a.out, "wb").write(res)
    print(f"-> {a.out}: {len(res)} bytes")

if __name__ == "__main__":
    main()
