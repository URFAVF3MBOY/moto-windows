import ctypes, sys

off = ctypes.WinDLL("offreg.dll")
H = ctypes.c_void_p
TYPES = {1: "SZ", 2: "EXPAND_SZ", 3: "BINARY", 4: "DWORD", 7: "MULTI_SZ", 11: "QWORD"}

def show(hive, path):
    k = H()
    if off.OROpenKey(hive, ctypes.c_wchar_p(path), ctypes.byref(k)) != 0:
        print(f"[{path}] (missing)")
        return
    print(f"[{path}]")
    i = 0
    while True:
        name = ctypes.create_unicode_buffer(512); nlen = ctypes.c_uint32(512)
        typ = ctypes.c_uint32(); data = ctypes.create_string_buffer(8192); dlen = ctypes.c_uint32(8192)
        if off.OREnumValue(k, i, name, ctypes.byref(nlen), ctypes.byref(typ), data, ctypes.byref(dlen)) != 0:
            break
        raw = data.raw[:dlen.value]
        t = typ.value
        if t in (1, 2, 7):
            v = raw.decode("utf-16-le", "replace").rstrip("\0").replace("\0", " | ")
        elif t == 4:
            v = hex(int.from_bytes(raw[:4], "little"))
        else:
            v = raw[:32].hex()
        print(f"  {name.value or '(default)'} {TYPES.get(t, t)} = {v}")
        i += 1
    i = 0
    while True:
        name = ctypes.create_unicode_buffer(512); nlen = ctypes.c_uint32(512)
        if off.OREnumKey(k, i, name, ctypes.byref(nlen), None, None, None) != 0:
            break
        print(f"  subkey: {name.value}")
        i += 1

hive = H()
if off.OROpenHive(ctypes.c_wchar_p(sys.argv[1]), ctypes.byref(hive)) != 0:
    sys.exit("cannot open hive")
for p in sys.argv[2:]:
    show(hive, p)
off.ORCloseHive(hive)
