import os, re, sys

HDR = os.path.join(os.path.dirname(__file__), "..", "..", "drivers", "gpu-probe", "ddk", "include", "rgx_fwif_sf.h")

def load():
    src = open(HDR, encoding="utf-8", errors="replace").read()
    groups = re.findall(r"X\((RGXFW_GROUP_\w+)\s*,\s*(\w+)\s*\)", src)
    gnum = {g: i for i, (g, _) in enumerate(groups)}
    gname = {i: n for i, (_, n) in enumerate(groups)}
    table = {}
    for m in re.finditer(r'X\(\s*(\d+)\s*,\s*(RGXFW_GROUP_\w+)\s*,\s*(\w+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*(\d+)\s*\)', src):
        i, g, name, fmt, n = int(m[1]), gnum[m[2]], m[3], m[4], int(m[5])
        table[0x70000000 | i | g << 12 | n << 16] = (name, fmt, n)
    return table, gname

def fmt_c(fmt, args):
    out, k = [], 0
    def sub(m):
        nonlocal k
        spec = m.group(0)
        if spec == "%%":
            return "%"
        v = args[k] if k < len(args) else 0
        k += 1
        conv = spec[-1]
        spec = re.sub(r"l+", "", spec).replace("%0", "%0", 1)
        if conv in "di" and v & 0x80000000:
            v -= 1 << 32
        try:
            return (spec[:-1] + ("x" if conv in "xX" else "d" if conv in "diu" else "s")) % (v,)
        except (TypeError, ValueError):
            return str(v)
    return re.sub(r"%[-+ #0]*\d*(?:\.\d+)?(?:ll|l|h)?[diuxXcs%]", sub, fmt)

def main():
    table, gname = load()
    src = open(sys.argv[1]) if len(sys.argv) > 1 else sys.stdin
    t0 = None
    for line in src:
        m = re.search(r"fwtrace (\d+) ([0-9a-f]{8}) ([0-9a-f]{16})((?: [0-9a-f]+)*)", line)
        if not m:
            continue
        tid, sid, ts = int(m[1]), int(m[2], 16), int(m[3], 16)
        args = [int(x, 16) for x in m[4].split()]
        ts &= (1 << 48) - 1
        t0 = ts if t0 is None else t0
        name, f, n = table.get(sid, (None, None, 0))
        g = gname.get((sid >> 12) & 0xF, "?")
        text = fmt_c(f, args[:n]) if f else f"unknown id {sid:08x} args {args}"
        print(f"{ts - t0:>10} T{tid} {g:>5}> {text}")

if __name__ == "__main__":
    main()
