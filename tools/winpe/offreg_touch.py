import ctypes, sys

REG_DWORD = 4
off = ctypes.WinDLL("offreg.dll")
H = ctypes.c_void_p

def ck(rc, what):
    if rc != 0:
        raise OSError(rc, what)

def main(src, dst, mode):
    if mode not in ("on", "off"):
        raise SystemExit("mode must be on or off")
    hive = H()
    ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
    svc = H()
    ck(off.OROpenKey(hive, ctypes.c_wchar_p(r"ControlSet001\Services\MwTouch"), ctypes.byref(svc)), "open MwTouch")
    start = ctypes.c_uint32(4 if mode == "off" else 0)
    ck(off.ORSetValue(svc, ctypes.c_wchar_p("Start"), REG_DWORD, ctypes.byref(start), 4), "set Start")
    ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
    print("MwTouch Start =", start.value, "(touch %s)" % mode)

if __name__ == "__main__":
    main(*sys.argv[1:4])
