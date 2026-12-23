import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_EXPAND_SZ, REG_DWORD

src, dst = sys.argv[1:3]
mode = sys.argv[3] if len(sys.argv) > 3 else "on"
parts = mode.split(",")
mode = parts[0]
flags = next((int(x[5:]) for x in parts[1:] if x.startswith("flags")), 0)
stage = int(mode[5:]) if mode.startswith("stage") else None
if stage:
    mode = "late"
SVC = r"ControlSet001\Services\MwPep"
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")

def dump(path):
    k = H()
    if off.OROpenKey(hive, ctypes.c_wchar_p(path), ctypes.byref(k)) != 0:
        print(f"[{path}] (missing)")
        return
    print(f"[{path}]")
    i = 0
    while True:
        n = ctypes.create_unicode_buffer(256); nl = ctypes.c_uint32(256)
        t = ctypes.c_uint32(); d = ctypes.create_string_buffer(1024); dl = ctypes.c_uint32(1024)
        if off.OREnumValue(k, i, n, ctypes.byref(nl), ctypes.byref(t), d, ctypes.byref(dl)) != 0:
            break
        if t.value == 3:
            c = [int.from_bytes(d.raw[j:j + 4], "little") for j in range(0, dl.value, 4)]
            v = " ".join(f"{j:#x}:{x}" for j, x in enumerate(c) if x) or "none"
        elif t.value == 4:
            v = int.from_bytes(d.raw[:4], "little")
        else:
            v = d.raw[:dl.value].decode("utf-16-le", "replace").rstrip("\0")
        if n.value.endswith("Range") and t.value == 4:
            v = f"{v >> 16}..{v & 0xFFFF} MHz"
        elif n.value.startswith("Table") and t.value == 4:
            v = f"{v >> 16} entries, top {v & 0xFFFF} MHz"
        elif n.value in ("LastStatus", "Plugin") and t.value == 4:
            v = f"0x{v:08X}"
        print(f"  {n.value} = {v}")
        i += 1

if mode == "status":
    dump(SVC)
    dump(SVC + r"\Parameters")
    dump(SVC + r"\Status")
    sys.exit(0)

s = key(hive, SVC)
if mode == "off":
    setv(s, "Start", REG_DWORD, 4)
    print("MwPep: Start = 4 (off)")
else:
    setv(s, "Type", REG_DWORD, 1)
    setv(s, "Start", REG_DWORD, 0)
    setv(s, "ErrorControl", REG_DWORD, 0)
    setv(s, "Group", REG_SZ, "Boot Bus Extender")
    setv(s, "ImagePath", REG_EXPAND_SZ, r"System32\drivers\MwPep.sys")
    setv(s, "DisplayName", REG_SZ, "MediaTek CPU Performance Control")
    setv(s, "Description", REG_SZ, "Sets the CPU cluster speeds (MediaTek cpufreq-hw) for Windows processor power management")
    p = key(hive, SVC + r"\Parameters")
    setv(p, "Stage", REG_DWORD, stage or 5)
    setv(p, "Flags", REG_DWORD, flags)
    setv(p, "Governor", REG_DWORD, 0 if stage else 1)
    print("MwPep: boot start, Boot Bus Extender", "stage", stage or 5, "flags", flags, "governor", 0 if stage else 1)
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
